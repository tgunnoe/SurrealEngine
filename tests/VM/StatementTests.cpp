#include "Precomp.h"
#include "TestRunner.h"
#include "Utils/Logger.h"
#include "VM/Frame.h"
#include "VM/Bytecode.h"
#include "VM/Expression.h"
#include "VM/NativeFunc.h"
#include "VM/NativeFunctionFixture.h"
#include "Packages/Core/UClass.h"
#include "Packages/Core/UFunction.h"
#include "Packages/Core/UState.h"
#include "VM/ScriptCall.h"
#include "Packages/Engine/Actors/UActor.h"
#include "Packages/Engine/Actors/Info/ULevelInfo.h"
#include "PropertyOffsets.h"
#include "Utils/AlignedAlloc.h"
#include <cstring>
#include "Packages/Core/Properties/UIntProperty.h"
#include "Packages/Core/Properties/UStructProperty.h"
#include "Packages/Core/UStruct.h"

// Statements whose meaning the VM decides: a call to a function no class has, a state name no class
// declares, a singular function entered again, a None context. Each function body is built by hand
// from expressions, with a native that counts how often a statement ran, so a test can tell whether
// the statement after a failing one was reached.

namespace
{
	// Bytecode keeps raw pointers to its expressions, so a hand-built statement lives for the
	// process lifetime.
	template<typename T>
	T* NewExpr()
	{
		static std::vector<std::unique_ptr<T>> pool;
		pool.push_back(std::make_unique<T>());
		return pool.back().get();
	}

	struct RunOutcome
	{
		Array<LogMessageLine> Added;
		std::string Thrown; // what escaped the call, empty when nothing did
	};

	struct StatementFixture
	{
		UClass* Class = nullptr;
		UObject* Instance = nullptr;
		UObject* Other = nullptr;
		UFunction* Caller = nullptr;
		UFunction* CountFunc = nullptr;
		int Count = 0;
		int Entries = 0;

		StatementFixture()
		{
			Class = GC::Alloc<UClass>("StatementClass", nullptr, ObjectFlags::NoFlags);
			Instance = GC::Alloc<UObject>("StatementInstance", Class, ObjectFlags::NoFlags);
			Other = GC::Alloc<UObject>("StatementOther", Class, ObjectFlags::NoFlags);
			Caller = GC::Alloc<UFunction>("StatementCaller", Class, ObjectFlags::NoFlags);

			CountFunc = MakeNativeFunction("StatementCount", Class, {});
			NativeFunctions::NativeByName[{ CountFunc->Name, Class->Name }] = [this](UObject*, ExpressionValue*) { Count++; };
		}

		~StatementFixture()
		{
			NativeFunctions::NativeByName.erase({ CountFunc->Name, Class->Name });
			Frame::Traces.clear();
			Frame::TraceEntries.clear();
		}

		StatementFixture(const StatementFixture&) = delete;
		StatementFixture& operator=(const StatementFixture&) = delete;

		UFunction* MakeFunction(const char* name, FunctionFlags flags = {})
		{
			UFunction* func = GC::Alloc<UFunction>(name, Class, ObjectFlags::NoFlags);
			func->Code = std::make_shared<Bytecode>(Array<uint8_t>(), nullptr);
			func->FuncFlags = flags;
			return func;
		}

		// The parser reads a Return token through the package version, which a test has no package
		// for, so statements are appended by hand.
		static void Append(UFunction* func, Expression* statement)
		{
			statement->StatementIndex = static_cast<int>(func->Code->Statements.size());
			func->Code->Statements.push_back(statement);
		}

		static void AppendReturn(UFunction* func)
		{
			Append(func, NewExpr<ReturnExpression>());
		}

		FinalFunctionExpression* CallOf(UFunction* func)
		{
			FinalFunctionExpression* call = NewExpr<FinalFunctionExpression>();
			call->Func = func;
			return call;
		}

		FinalFunctionExpression* Counting() { return CallOf(CountFunc); }

		// A native with no handler: calling it throws, outside the native call's own handler
		UFunction* MakeThrowingNative(const char* name)
		{
			return MakeNativeFunction(name, Class, {});
		}

		static VirtualFunctionExpression* VirtualCall(const char* name)
		{
			VirtualFunctionExpression* call = NewExpr<VirtualFunctionExpression>();
			call->Name = name;
			return call;
		}

		static GlobalFunctionExpression* GlobalCall(const char* name)
		{
			GlobalFunctionExpression* call = NewExpr<GlobalFunctionExpression>();
			call->Name = name;
			return call;
		}

		static ContextExpression* OnObject(UObject* object, Expression* inner)
		{
			ObjectConstExpression* constant = NewExpr<ObjectConstExpression>();
			constant->Object = object;
			ContextExpression* context = NewExpr<ContextExpression>();
			context->ObjectExpr = constant;
			context->ContextExpr = inner;
			return context;
		}

		// A script function that enters itself again would never end if the VM let it, so a call
		// of `func` beyond the allowed entries throws from the trace hook, before its body.
		void LimitEntries(UFunction* func, int allowed)
		{
			Frame::AddTrace(func->Name, [this, allowed](UFunction*, UObject*, const ArrayView<ExpressionValue>&)
			{
				if (++Entries > allowed)
					throw std::runtime_error("entered more than " + std::to_string(allowed) + " times");
			});
		}

		// Runs the function beneath a caller frame, as a script call does, and returns what it
		// added to the log and what escaped it. The log cannot be cleared, so the run is delimited
		// by its size beforehand.
		RunOutcome Run(UFunction* func, UObject* instance = nullptr)
		{
			if (!instance)
				instance = Instance;

			const std::list<LogMessageLine>& log = Logger::Get()->GetLog();
			const size_t mark = log.size();

			RunOutcome outcome;
			{
				// Two frames: a log line written before the called function has its own frame, as
				// a trace line is, takes its source from the class's package when only one is
				// on the call stack, and a hand-built class has none.
				Frame outer(instance, Caller, 0, false);
				Frame inner(instance, Caller, 0, false);
				Frame::Callstack.push_back(&outer);
				Frame::Callstack.push_back(&inner);
				struct PopCallers { ~PopCallers() { Frame::Callstack.pop_back(); Frame::Callstack.pop_back(); } } popCallers;

				try
				{
					Frame::Call(func, instance, ArrayView<ExpressionValue>());
				}
				catch (const std::exception& e)
				{
					outcome.Thrown = e.what();
				}
			}

			auto it = log.begin();
			std::advance(it, mark);
			for (; it != log.end(); ++it)
				outcome.Added.push_back(*it);
			return outcome;
		}

		std::string ClassName() const { return Class->Name.ToString(); }
	};

	// The log lines a call added that do not come from tracing
	size_t CountLinesStarting(const Array<LogMessageLine>& lines, const std::string& prefix)
	{
		size_t count = 0;
		for (const LogMessageLine& line : lines)
		{
			if (line.Text.rfind(prefix, 0) == 0)
				count++;
		}
		return count;
	}

	std::string Describe(const RunOutcome& outcome)
	{
		std::string text = "thrown: '" + outcome.Thrown + "', log:";
		for (const LogMessageLine& line : outcome.Added)
			text += " [" + line.Text + "]";
		return text;
	}
}

TEST(MissingVirtualFunctionLogsAScriptErrorAndGoesOn)
{
	StatementFixture f;
	UFunction* func = f.MakeFunction("MissingVirtualBody");
	StatementFixture::Append(func, StatementFixture::VirtualCall("NoSuchVirtualFunction"));
	StatementFixture::Append(func, f.Counting());
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);

	CHECK_MSG(outcome.Thrown.empty(), "a missing virtual function threw: " + outcome.Thrown);
	CHECK_MSG(outcome.Added.size() == 1, "expected one log line, got " + Describe(outcome));
	CHECK_EQ(outcome.Added[0].Text, "Script error: script function NoSuchVirtualFunction not found in " + f.ClassName());
	CHECK_EQ(f.Count, 1);
}

TEST(MissingGlobalFunctionLogsAScriptErrorAndGoesOn)
{
	StatementFixture f;
	UFunction* func = f.MakeFunction("MissingGlobalBody");
	StatementFixture::Append(func, StatementFixture::GlobalCall("NoSuchGlobalFunction"));
	StatementFixture::Append(func, f.Counting());
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);

	CHECK_MSG(outcome.Thrown.empty(), "a missing global function threw: " + outcome.Thrown);
	CHECK_MSG(outcome.Added.size() == 1, "expected one log line, got " + Describe(outcome));
	CHECK_EQ(outcome.Added[0].Text, "Script error: script function NoSuchGlobalFunction not found in " + f.ClassName());
	CHECK_EQ(f.Count, 1);
}

TEST(GotoStateUnknownNameLogsTheClassAndTheName)
{
	StatementFixture f;
	const std::list<LogMessageLine>& log = Logger::Get()->GetLog();
	const size_t mark = log.size();

	f.Instance->GotoState("NoSuchState", NameString());

	Array<LogMessageLine> added;
	auto it = log.begin();
	std::advance(it, mark);
	for (; it != log.end(); ++it)
		added.push_back(*it);

	CHECK_EQ(added.size(), static_cast<size_t>(1));
	CHECK_EQ(added[0].Text, "GotoState: no state named NoSuchState in " + f.ClassName());
	CHECK(f.Instance->GetStateName().IsNone());
}

// The names that stay silent: no name, the empty name and a request for the auto state of a class
// that has none.
TEST(GotoStateToNoneEmptyAndAutoLogNothing)
{
	StatementFixture f;
	const std::list<LogMessageLine>& log = Logger::Get()->GetLog();
	const size_t mark = log.size();

	f.Instance->GotoState(NameString(), NameString());
	f.Instance->GotoState("", NameString());
	f.Instance->GotoState("Auto", NameString());

	CHECK_EQ(log.size(), mark);
	CHECK(f.Instance->GetStateName().IsNone());
}

TEST(SingularFunctionEnteredAgainRunsItsBodyOnce)
{
	StatementFixture f;
	UFunction* func = f.MakeFunction("SingularBody", FunctionFlags::Singular);
	StatementFixture::Append(func, f.Counting());
	StatementFixture::Append(func, f.CallOf(func));
	StatementFixture::AppendReturn(func);
	f.LimitEntries(func, 2);

	RunOutcome outcome = f.Run(func);

	CHECK_EQ(f.Count, 1);
	CHECK_MSG(outcome.Thrown.empty(), "the function was entered a third time: " + outcome.Thrown);
}

// The second entry is still a call, so it is still traced: the check that stops its body comes
// after the trace.
TEST(SingularReentrySecondCallIsStillTraced)
{
	StatementFixture f;
	UFunction* func = f.MakeFunction("SingularTracedBody", FunctionFlags::Singular);
	StatementFixture::Append(func, f.Counting());
	StatementFixture::Append(func, f.CallOf(func));
	StatementFixture::AppendReturn(func);
	f.LimitEntries(func, 2);
	Frame::TraceEntries.push_back({ f.Class->Name, func->Name });

	RunOutcome outcome = f.Run(func);

	CHECK_MSG(CountLinesStarting(outcome.Added, "trace: ") == 2, "expected two trace lines for the function: " + Describe(outcome));
}

// A body that throws must not leave the object inside the function, or every later call of it
// would return at once.
TEST(SingularFlagIsClearedWhenTheBodyThrows)
{
	StatementFixture f;
	UFunction* func = f.MakeFunction("SingularThrowingBody", FunctionFlags::Singular);
	StatementFixture::Append(func, f.Counting());
	StatementFixture::Append(func, f.CallOf(f.MakeThrowingNative("StatementNoHandler")));
	StatementFixture::AppendReturn(func);

	RunOutcome first = f.Run(func);

	CHECK_MSG(!first.Thrown.empty(), "the body was meant to throw");
	CHECK(!AnyFlags(f.Instance->Flags, ObjectFlags::InSingularFunc));

	f.Run(func);

	CHECK_EQ(f.Count, 2);
}

TEST(NonSingularFunctionReentersFreely)
{
	StatementFixture f;
	UFunction* func = f.MakeFunction("PlainBody");
	StatementFixture::Append(func, f.Counting());
	StatementFixture::Append(func, f.CallOf(func));
	StatementFixture::AppendReturn(func);
	f.LimitEntries(func, 2);

	f.Run(func);

	CHECK_EQ(f.Count, 2);
}

// The flag belongs to the object: B is not inside the function because A is.
TEST(SingularFlagIsPerObject)
{
	StatementFixture f;
	UFunction* func = f.MakeFunction("SingularPerObjectBody", FunctionFlags::Singular);
	StatementFixture::Append(func, f.Counting());
	StatementFixture::Append(func, StatementFixture::OnObject(f.Other, f.CallOf(func)));
	StatementFixture::AppendReturn(func);
	f.LimitEntries(func, 2);

	f.Run(func);

	CHECK_EQ(f.Count, 2);
}

// A None context makes its expression Nothing, every conversion of which is zero, and the
// statement after it still runs: nothing is skipped.
TEST(ANoneContextStillYieldsZeroAndTheStatementGoesOn)
{
	StatementFixture f;

	UIntProperty* local = GC::Alloc<UIntProperty>("Slot", nullptr, ObjectFlags::NoFlags);
	local->DataOffset = { 0, 1 };

	UIntProperty* parm = GC::Alloc<UIntProperty>("Seen", nullptr, ObjectFlags::NoFlags);
	parm->DataOffset = { 0, 1 };
	parm->PropFlags = PropertyFlags::Parm;
	int seen = -1;
	UFunction* observe = MakeNativeFunction("StatementObserve", f.Class, { parm });
	NativeFunctions::NativeByName[{ observe->Name, f.Class->Name }] = [&seen](UObject*, ExpressionValue* args) { seen = args[0].ToInt(); };

	UFunction* func = f.MakeFunction("NoneContextBody");
	func->Properties.push_back(local);
	func->StructSize = sizeof(int32_t);
	func->StructAlignment = alignof(int32_t);

	auto localRef = [&]()
	{
		LocalVariableExpression* expr = NewExpr<LocalVariableExpression>();
		expr->Variable = local;
		return expr;
	};

	// Slot = 7; Slot = None.Slot; Observe(Slot); Count();
	IntConstExpression* seven = NewExpr<IntConstExpression>();
	seven->Value = 7;
	LetExpression* seed = NewExpr<LetExpression>();
	seed->LeftSide = localRef();
	seed->RightSide = seven;

	InstanceVariableExpression* member = NewExpr<InstanceVariableExpression>();
	member->Variable = local;
	ContextExpression* none = NewExpr<ContextExpression>();
	none->ObjectExpr = NewExpr<NoObjectExpression>();
	none->ContextExpr = member;
	LetExpression* assign = NewExpr<LetExpression>();
	assign->LeftSide = localRef();
	assign->RightSide = none;

	FinalFunctionExpression* observeCall = f.CallOf(observe);
	observeCall->Args.push_back(localRef());

	StatementFixture::Append(func, seed);
	StatementFixture::Append(func, assign);
	StatementFixture::Append(func, observeCall);
	StatementFixture::Append(func, f.Counting());
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);
	NativeFunctions::NativeByName.erase({ observe->Name, f.Class->Name });

	CHECK_MSG(outcome.Thrown.empty(), "the statement threw: " + outcome.Thrown);
	CHECK_EQ(seen, 0);
	CHECK_EQ(f.Count, 1);
}

// The event call UActor::Destroy makes for EndState and Destroyed: a throw from the script is
// logged with its text first and the caller goes on to the rest of the teardown. The hook that
// throws makes the exception text a single known line.
TEST(AnEventThatThrowsIsLoggedAndTheCallerGoesOn)
{
	StatementFixture f;
	UFunction* destroyed = f.MakeFunction("Destroyed");
	StatementFixture::AppendReturn(destroyed);
	f.Class->Functions[destroyed->Name] = destroyed;
	f.Class->ProbeMask |= 1ULL << static_cast<int>(EventName::Destroyed);
	Frame::AddTrace(destroyed->Name, [](UFunction*, UObject*, const ArrayView<ExpressionValue>&)
	{
		throw std::runtime_error("the event exploded");
	});

	const std::list<LogMessageLine>& log = Logger::Get()->GetLog();
	const size_t mark = log.size();
	std::string escaped;
	try
	{
		CallTeardownEvent(f.Instance, EventName::Destroyed);
	}
	catch (const std::exception& e)
	{
		escaped = e.what();
	}
	Array<LogMessageLine> added;
	auto it = log.begin();
	std::advance(it, mark);
	for (; it != log.end(); ++it)
		added.push_back(*it);

	CHECK_MSG(escaped.empty(), "the exception escaped the teardown event: " + escaped);
	CHECK_EQ(added.size(), static_cast<size_t>(1));
	CHECK_EQ(added[0].Text, "Script error: the event exploded (Destroyed of StatementInstance)");

	// The teardown goes on: a later event still runs
	Frame::Traces.clear();
	UFunction* endState = f.MakeFunction("EndState");
	StatementFixture::Append(endState, f.Counting());
	StatementFixture::AppendReturn(endState);
	f.Class->Functions[endState->Name] = endState;
	f.Class->ProbeMask |= 1ULL << static_cast<int>(EventName::EndState);

	CallTeardownEvent(f.Instance, EventName::EndState);

	CHECK_EQ(f.Count, 1);
}

// A package written while a call was running holds the flag in its export flags. An object read
// back with it set would refuse its singular functions for good, so it is never taken from a file.
TEST(AnObjectCreatedWithTheSingularFlagDoesNotKeepIt)
{
	StatementFixture f;
	UObject* loaded = GC::Alloc<UObject>("StatementLoaded", f.Class, ObjectFlags::InSingularFunc | ObjectFlags::Public);
	UFunction* func = f.MakeFunction("SingularLoadedBody", FunctionFlags::Singular);
	StatementFixture::Append(func, f.Counting());
	StatementFixture::AppendReturn(func);

	CHECK(!AnyFlags(loaded->Flags, ObjectFlags::InSingularFunc));

	f.Run(func, loaded);

	CHECK(AnyFlags(loaded->Flags, ObjectFlags::Public));
	CHECK(!AnyFlags(loaded->Flags, ObjectFlags::InSingularFunc));
	CHECK_EQ(f.Count, 1);
}

// A rotator that is the result of an expression is owned by its value, and a member read from it
// pointed into that value after the case that popped it had ended. A release build usually still
// reads the right number from the dead slot; the sanitizer build reports the read.
TEST(AMemberOfATemporaryStructIsReadFromACopy)
{
	StatementFixture f;

	UIntProperty* local = GC::Alloc<UIntProperty>("Slot", nullptr, ObjectFlags::NoFlags);
	local->DataOffset = { 0, 1 };
	UIntProperty* yaw = GC::Alloc<UIntProperty>("Yaw", nullptr, ObjectFlags::NoFlags);
	yaw->DataOffset = { sizeof(int32_t), 1 };
	yaw->ValueType = ExpressionValueType::ValueInt;

	UIntProperty* parm = GC::Alloc<UIntProperty>("Seen", nullptr, ObjectFlags::NoFlags);
	parm->DataOffset = { 0, 1 };
	parm->PropFlags = PropertyFlags::Parm;
	int seen = -1;
	UFunction* observe = MakeNativeFunction("StatementObserveYaw", f.Class, { parm });
	NativeFunctions::NativeByName[{ observe->Name, f.Class->Name }] = [&seen](UObject*, ExpressionValue* args) { seen = args[0].ToInt(); };

	UFunction* func = f.MakeFunction("TemporaryStructBody");
	func->Properties.push_back(local);
	func->StructSize = sizeof(int32_t);
	func->StructAlignment = alignof(int32_t);

	auto localRef = [&]()
	{
		LocalVariableExpression* expr = NewExpr<LocalVariableExpression>();
		expr->Variable = local;
		return expr;
	};

	// Slot = Rotator(10, 20, 30).Yaw; Observe(Slot);
	RotationConstExpression* rotation = NewExpr<RotationConstExpression>();
	rotation->Pitch = 10;
	rotation->Yaw = 20;
	rotation->Roll = 30;
	StructMemberExpression* member = NewExpr<StructMemberExpression>();
	member->Field = yaw;
	member->Value = rotation;
	LetExpression* assign = NewExpr<LetExpression>();
	assign->LeftSide = localRef();
	assign->RightSide = member;
	FinalFunctionExpression* observeCall = f.CallOf(observe);
	observeCall->Args.push_back(localRef());

	StatementFixture::Append(func, assign);
	StatementFixture::Append(func, observeCall);
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);
	NativeFunctions::NativeByName.erase({ observe->Name, f.Class->Name });

	CHECK_MSG(outcome.Thrown.empty(), "the statement threw: " + outcome.Thrown);
	CHECK_EQ(seen, 20);
}


// A deleted fixture actor: its property block carries only Level and bDeleteMe, its level info only
// bBegunPlay, the offsets set by hand as ActorLevelsForAnActorInNoLevelIsNothingAndNeedsNoEngine does.
TEST(CallEventWithAllowDeletedReachesAStateFunction)
{
	StatementFixture f;
	PropOffsets_Actor.Level.DataOffset = 0;
	PropOffsets_Actor.bDeleteMe.DataOffset = sizeof(void*);
	PropOffsets_Actor.bDeleteMe.BitfieldMask = 1;
	PropOffsets_LevelInfo.bBegunPlay.DataOffset = 0;
	PropOffsets_LevelInfo.bBegunPlay.BitfieldMask = 1;

	ULevelInfo* info = GC::Alloc<ULevelInfo>("PinLevelInfo", f.Class, ObjectFlags::NoFlags);
	info->PropertyData.Data = AlignedAlloc(16, 16);
	info->PropertyData.Size = 16;
	std::memset(info->PropertyData.Data, 0, 16);
	info->bBegunPlay() = true;

	UActor* actor = GC::Alloc<UActor>("PinActor", f.Class, ObjectFlags::NoFlags);
	actor->PropertyData.Data = AlignedAlloc(16, 16);
	actor->PropertyData.Size = 16;
	std::memset(actor->PropertyData.Data, 0, 16);
	actor->Level() = info;

	UState* state = GC::Alloc<UState>("PinState", f.Class, ObjectFlags::NoFlags);
	state->Code = std::make_shared<Bytecode>(Array<uint8_t>(), nullptr);
	state->ProbeMask = 1ULL << static_cast<int>(EventName::EndState);
	state->IgnoreMask = ~0ULL;
	UFunction* endState = f.MakeFunction("EndState");
	StatementFixture::Append(endState, f.Counting());
	StatementFixture::AppendReturn(endState);
	state->Functions[endState->Name] = endState;
	f.Class->States[state->Name] = state;

	actor->GotoState(state->Name, NameString());
	CHECK_MSG(actor->GetStateName() == state->Name, "the actor did not enter the state");
	actor->bDeleteMe() = true;

	CallEvent(actor, EventName::EndState, {}, false);
	CHECK_EQ(f.Count, 0);
	CallEvent(actor, EventName::EndState, {}, true);
	CHECK_EQ(f.Count, 1);
}

// Rot.Yaw = 12345; Observe(Rot.Yaw); with Rot a local of a struct type: the member of a variable
// is the variable's own storage, so the write lands in it.
TEST(AssigningAMemberOfAStructVariableWritesTheVariable)
{
	StatementFixture f;
	UIntProperty* rot = GC::Alloc<UIntProperty>("Rot", nullptr, ObjectFlags::NoFlags);
	rot->DataOffset = { 0, 1 };
	rot->ValueType = ExpressionValueType::ValueRotator;
	UIntProperty* yaw = GC::Alloc<UIntProperty>("Yaw", nullptr, ObjectFlags::NoFlags);
	yaw->DataOffset = { sizeof(int32_t), 1 };
	yaw->ValueType = ExpressionValueType::ValueInt;

	UIntProperty* parm = GC::Alloc<UIntProperty>("Seen", nullptr, ObjectFlags::NoFlags);
	parm->DataOffset = { 0, 1 };
	parm->PropFlags = PropertyFlags::Parm;
	int seen = -1;
	UFunction* observe = MakeNativeFunction("PinObserveYaw", f.Class, { parm });
	NativeFunctions::NativeByName[{ observe->Name, f.Class->Name }] = [&seen](UObject*, ExpressionValue* args) { seen = args[0].ToInt(); };

	UFunction* func = f.MakeFunction("PinVariableStructBody");
	func->Properties.push_back(rot);
	func->StructSize = 3 * sizeof(int32_t);
	func->StructAlignment = alignof(int32_t);

	auto yawOfRot = [&]()
	{
		LocalVariableExpression* local = NewExpr<LocalVariableExpression>();
		local->Variable = rot;
		StructMemberExpression* member = NewExpr<StructMemberExpression>();
		member->Field = yaw;
		member->Value = local;
		return member;
	};

	IntConstExpression* value = NewExpr<IntConstExpression>();
	value->Value = 12345;
	LetExpression* assign = NewExpr<LetExpression>();
	assign->LeftSide = yawOfRot();
	assign->RightSide = value;
	FinalFunctionExpression* observeCall = f.CallOf(observe);
	observeCall->Args.push_back(yawOfRot());

	StatementFixture::Append(func, assign);
	StatementFixture::Append(func, observeCall);
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);
	NativeFunctions::NativeByName.erase({ observe->Name, f.Class->Name });

	CHECK_MSG(outcome.Thrown.empty(), "the statement threw: " + outcome.Thrown);
	CHECK_EQ(seen, 12345);
}

// A singular function that calls a different singular function on the same object: the object is
// already inside a singular function, so the second one does not run.
TEST(ASecondSingularFunctionOnTheSameObjectDoesNotRun)
{
	StatementFixture f;
	UFunction* inner = f.MakeFunction("PinSingularInner", FunctionFlags::Singular);
	StatementFixture::Append(inner, f.Counting());
	StatementFixture::AppendReturn(inner);
	UFunction* outer = f.MakeFunction("PinSingularOuter", FunctionFlags::Singular);
	StatementFixture::Append(outer, f.Counting());
	StatementFixture::Append(outer, f.CallOf(inner));
	StatementFixture::AppendReturn(outer);

	f.Run(outer);

	CHECK_EQ(f.Count, 1);
}

// An object in a declared state that is sent to a name no class declares leaves its state.
TEST(GotoStateUnknownNameLeavesTheCurrentState)
{
	StatementFixture f;
	UState* state = GC::Alloc<UState>("PinKnownState", f.Class, ObjectFlags::NoFlags);
	state->Code = std::make_shared<Bytecode>(Array<uint8_t>(), nullptr);
	f.Class->States[state->Name] = state;
	f.Instance->GotoState(state->Name, NameString());
	CHECK_MSG(f.Instance->GetStateName() == state->Name, "the object did not enter the state");

	f.Instance->GotoState("NoSuchState", NameString());

	CHECK(f.Instance->GetStateName().IsNone());
}

namespace
{
	LocalVariableExpression* LocalOf(UProperty* variable)
	{
		LocalVariableExpression* expr = NewExpr<LocalVariableExpression>();
		expr->Variable = variable;
		return expr;
	}

	IntConstExpression* IntOf(int value)
	{
		IntConstExpression* expr = NewExpr<IntConstExpression>();
		expr->Value = static_cast<uint32_t>(value);
		return expr;
	}

	ArrayElementExpression* ElementOf(Expression* array, int index)
	{
		ArrayElementExpression* expr = NewExpr<ArrayElementExpression>();
		expr->Array = array;
		expr->Index = IntOf(index);
		return expr;
	}

	LetExpression* Assign(Expression* left, Expression* right)
	{
		LetExpression* expr = NewExpr<LetExpression>();
		expr->LeftSide = left;
		expr->RightSide = right;
		return expr;
	}

	UIntProperty* MakeIntLocal(const char* name, size_t offset, int dimension = 1)
	{
		UIntProperty* prop = GC::Alloc<UIntProperty>(name, nullptr, ObjectFlags::NoFlags);
		prop->DataOffset = { offset, 1 };
		prop->ValueType = ExpressionValueType::ValueInt;
		prop->ArrayDimension = dimension;
		return prop;
	}

	// A native that records the int it is called with
	struct IntObserver
	{
		StatementFixture& Fixture;
		UFunction* Func = nullptr;
		std::vector<int> Seen;

		IntObserver(StatementFixture& fixture, const char* name) : Fixture(fixture)
		{
			UIntProperty* parm = MakeIntLocal("Seen", 0);
			parm->PropFlags = PropertyFlags::Parm;
			Func = MakeNativeFunction(name, fixture.Class, { parm });
			NativeFunctions::NativeByName[{ Func->Name, fixture.Class->Name }] = [this](UObject*, ExpressionValue* args) { Seen.push_back(args[0].ToInt()); };
		}

		~IntObserver() { NativeFunctions::NativeByName.erase({ Func->Name, Fixture.Class->Name }); }

		IntObserver(const IntObserver&) = delete;
		IntObserver& operator=(const IntObserver&) = delete;

		FinalFunctionExpression* Call(Expression* arg)
		{
			FinalFunctionExpression* call = Fixture.CallOf(Func);
			call->Args.push_back(arg);
			return call;
		}
	};

	// Two int arrays of three, Arr over {10, 20, 30} and Brr over {1, 2, 3}, and an int Out. The
	// body fills the arrays; a test appends what it reads.
	struct ArrayRig
	{
		UIntProperty* Arr = MakeIntLocal("Arr", 0, 3);
		UIntProperty* Brr = MakeIntLocal("Brr", 3 * sizeof(int32_t), 3);
		UIntProperty* Out = MakeIntLocal("Out", 6 * sizeof(int32_t));

		UFunction* MakeFunction(StatementFixture& f, const char* name)
		{
			UFunction* func = f.MakeFunction(name);
			func->StructParent = f.Class;
			func->Properties.push_back(Arr);
			func->Properties.push_back(Brr);
			func->Properties.push_back(Out);
			func->StructSize = 7 * sizeof(int32_t);
			func->StructAlignment = alignof(int32_t);
			for (int i = 0; i < 3; i++)
			{
				StatementFixture::Append(func, Assign(ElementOf(LocalOf(Arr), i), IntOf(10 * (i + 1))));
				StatementFixture::Append(func, Assign(ElementOf(LocalOf(Brr), i), IntOf(i + 1)));
			}
			return func;
		}

		// Out = <array>[index]; Observe(Out);
		void AppendRead(UFunction* func, IntObserver& observer, UIntProperty* array, int index)
		{
			StatementFixture::Append(func, Assign(LocalOf(Out), ElementOf(LocalOf(array), index)));
			StatementFixture::Append(func, observer.Call(LocalOf(Out)));
		}
	};

	const std::string OutOfRangePrefix = "Static array index out of range: ";
}

// The exception is thrown to the caller, and with no debugger attached nothing is left stopped: the
// input gate of the engine reads this state and returns at once while it is not Running.
TEST(ThrowExceptionWithNoDebuggerLeavesTheRunStateRunning)
{
	Frame::RunDebugger = nullptr;
	bool thrown = false;
	try
	{
		Frame::ThrowException("x");
	}
	catch (const std::exception&)
	{
		thrown = true;
	}

	CHECK_MSG(thrown, "ThrowException did not throw");
	CHECK_MSG(Frame::RunState == FrameRunState::Running, "the run state is not Running after a caught exception");
}

// A native's own handler catches what the script raises inside it, logs it and goes on.
TEST(ACaughtNativeExceptionLeavesTheRunStateRunning)
{
	StatementFixture f;
	UFunction* thrower = f.MakeThrowingNative("StatementThrower");
	NativeFunctions::NativeByName[{ thrower->Name, f.Class->Name }] = [](UObject*, ExpressionValue*) { Frame::ThrowException("x"); };

	UFunction* func = f.MakeFunction("CaughtNativeBody");
	StatementFixture::Append(func, f.CallOf(thrower));
	StatementFixture::Append(func, f.Counting());
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);
	NativeFunctions::NativeByName.erase({ thrower->Name, f.Class->Name });

	CHECK_MSG(outcome.Thrown.empty(), "the exception escaped the native call: " + outcome.Thrown);
	CHECK_MSG(CountLinesStarting(outcome.Added, "Script error: ") == 1, "expected one script error line, got " + Describe(outcome));
	CHECK_EQ(f.Count, 1);
	CHECK_MSG(Frame::RunState == FrameRunState::Running, "the run state is not Running after the native's exception was caught");
}

namespace
{
	// A class object to call a function on, with the metaclass a loaded class object has
	UClass* MakeClassObject(const char* name)
	{
		static UClass* metaClass = GC::Alloc<UClass>("Class", nullptr, ObjectFlags::NoFlags);
		UClass* cls = GC::Alloc<UClass>(name, nullptr, ObjectFlags::NoFlags);
		cls->Class = metaClass;
		return cls;
	}
}

// The line names the class whose chain was searched. A class object is searched as itself: the
// class of a class object is only ever Class, which says nothing about what was looked in.
TEST(AMissingVirtualFunctionOnAClassObjectNamesTheSearchedClass)
{
	StatementFixture f;
	UClass* searched = MakeClassObject("SearchedClass");
	UFunction* func = f.MakeFunction("MissingOnClassBody");
	StatementFixture::Append(func, StatementFixture::OnObject(searched, StatementFixture::VirtualCall("NoSuchClassFunction")));
	StatementFixture::Append(func, f.Counting());
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);

	CHECK_MSG(outcome.Thrown.empty(), "a missing function threw: " + outcome.Thrown);
	CHECK_MSG(outcome.Added.size() == 1, "expected one log line, got " + Describe(outcome));
	CHECK_EQ(outcome.Added[0].Text, "Script error: script function NoSuchClassFunction not found in SearchedClass");
	CHECK_EQ(f.Count, 1);
}

TEST(AMissingGlobalFunctionOnAClassObjectNamesTheSearchedClass)
{
	StatementFixture f;
	UClass* searched = MakeClassObject("SearchedClass");
	UFunction* func = f.MakeFunction("MissingGlobalOnClassBody");
	StatementFixture::Append(func, StatementFixture::OnObject(searched, StatementFixture::GlobalCall("NoSuchClassFunction")));
	StatementFixture::Append(func, f.Counting());
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);

	CHECK_MSG(outcome.Thrown.empty(), "a missing function threw: " + outcome.Thrown);
	CHECK_MSG(outcome.Added.size() == 1, "expected one log line, got " + Describe(outcome));
	CHECK_EQ(outcome.Added[0].Text, "Script error: script function NoSuchClassFunction not found in SearchedClass");
	CHECK_EQ(f.Count, 1);
}

// An index past the array still reads the nearest element, and the script author is told where.
TEST(StaticArrayOutOfRangeIndexLogsTheSiteAndClamps)
{
	StatementFixture f;
	IntObserver observer(f, "StatementObserveClamped");
	ArrayRig rig;
	UFunction* fnA = rig.MakeFunction(f, "FnA");
	rig.AppendRead(fnA, observer, rig.Arr, 7);
	StatementFixture::AppendReturn(fnA);
	UFunction* fnB = rig.MakeFunction(f, "FnB");
	rig.AppendRead(fnB, observer, rig.Arr, -1);
	StatementFixture::AppendReturn(fnB);

	RunOutcome a = f.Run(fnA);
	RunOutcome b = f.Run(fnB);

	CHECK_MSG(a.Thrown.empty() && b.Thrown.empty(), "an out of range index threw: " + a.Thrown + b.Thrown);
	CHECK_MSG(observer.Seen == std::vector<int>({ 30, 10 }), "the clamped reads were not the last and the first element");
	CHECK_MSG(a.Added.size() == 1, "expected one log line for FnA, got " + Describe(a));
	CHECK_MSG(b.Added.size() == 1, "expected one log line for FnB, got " + Describe(b));
	if (a.Added.size() == 1)
		CHECK_EQ(a.Added[0].Text, OutOfRangePrefix + f.ClassName() + ".FnA Arr index 7 of 3");
	if (b.Added.size() == 1)
		CHECK_EQ(b.Added[0].Text, OutOfRangePrefix + f.ClassName() + ".FnB Arr index -1 of 3");
}

// One line per site and per level: a loop that reads past the end every tick must not fill the log.
TEST(StaticArrayOutOfRangeReadsLogOncePerSitePerLevel)
{
	StatementFixture f;
	IntObserver observer(f, "StatementObserveCapped");
	ArrayRig rig;
	UFunction* func = rig.MakeFunction(f, "CappedBody");
	rig.AppendRead(func, observer, rig.Arr, 7);
	rig.AppendRead(func, observer, rig.Arr, 7);
	rig.AppendRead(func, observer, rig.Brr, 9);
	StatementFixture::AppendReturn(func);

	RunOutcome first = f.Run(func);
	CHECK_MSG(CountLinesStarting(first.Added, OutOfRangePrefix) == 2, "expected one line for each of two sites, got " + Describe(first));

	RunOutcome again = f.Run(func);
	CHECK_MSG(CountLinesStarting(again.Added, OutOfRangePrefix) == 0, "a site logged twice in one level: " + Describe(again));

	// A level change releases the sites
	CallEvent(f.Instance, EventName::NotifyLevelChange);
	RunOutcome next = f.Run(func);
	CHECK_MSG(CountLinesStarting(next.Added, OutOfRangePrefix) == 2, "the sites were not released at a level change: " + Describe(next));
}

TEST(StaticArrayInRangeIndexLogsNothing)
{
	StatementFixture f;
	IntObserver observer(f, "StatementObserveInRange");
	ArrayRig rig;
	UFunction* func = rig.MakeFunction(f, "InRangeBody");
	rig.AppendRead(func, observer, rig.Arr, 0);
	rig.AppendRead(func, observer, rig.Arr, 2);
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);

	CHECK_MSG(outcome.Thrown.empty(), "an in range index threw: " + outcome.Thrown);
	CHECK_MSG(observer.Seen == std::vector<int>({ 10, 30 }), "the reads were not the first and the last element");
	CHECK_MSG(outcome.Added.empty(), "an in range index logged: " + Describe(outcome));
}

// Slot = MakeSlots().Slots[1]; Observe(Slot); with Slots a static array of a struct the call returns.
// The struct is owned by the value the call produced, and the member array is indexed where it is,
// so the element is read from storage that has to outlive the member expression. A release build
// that freed it failed this test every time it was tried; the sanitizer build also reports the read.
TEST(AStaticArrayMemberOfATemporaryStructIsReadFromACopy)
{
	StatementFixture f;
	IntObserver observer(f, "StatementObserveSlot");

	UIntProperty* slots = MakeIntLocal("Slots", 0, 3);
	UStruct* slotsStruct = GC::Alloc<UStruct>("SlotsStruct", nullptr, ObjectFlags::NoFlags);
	slotsStruct->Properties.push_back(slots);
	slotsStruct->StructSize = 3 * sizeof(int32_t);
	slotsStruct->StructAlignment = alignof(int32_t);

	UStructProperty* returned = GC::Alloc<UStructProperty>("ReturnValue", nullptr, ObjectFlags::NoFlags);
	returned->Struct = slotsStruct;
	returned->ValueType = ExpressionValueType::ValueStruct;
	returned->DataOffset = { 0, 1 };
	returned->PropFlags = PropertyFlags::Parm | PropertyFlags::ReturnParm;
	UFunction* makeSlots = MakeNativeFunction("StatementMakeSlots", f.Class, { returned });
	NativeFunctions::NativeByName[{ makeSlots->Name, f.Class->Name }] = [slots](UObject*, ExpressionValue* args)
	{
		ExpressionValue member = args[0].Member(slots);
		for (int i = 0; i < 3; i++)
			member.ItemAt(i).Store(ExpressionValue::IntValue(10 * (i + 1)));
	};

	UIntProperty* slot = MakeIntLocal("Slot", 0);
	UFunction* func = f.MakeFunction("TemporaryArrayMemberBody");
	func->Properties.push_back(slot);
	func->StructSize = sizeof(int32_t);
	func->StructAlignment = alignof(int32_t);

	StructMemberExpression* member = NewExpr<StructMemberExpression>();
	member->Field = slots;
	member->Value = f.CallOf(makeSlots);
	StatementFixture::Append(func, Assign(LocalOf(slot), ElementOf(member, 1)));
	StatementFixture::Append(func, observer.Call(LocalOf(slot)));
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);
	NativeFunctions::NativeByName.erase({ makeSlots->Name, f.Class->Name });

	CHECK_MSG(outcome.Thrown.empty(), "the statement threw: " + outcome.Thrown);
	CHECK_MSG(observer.Seen == std::vector<int>({ 20 }), "the element read was not the second slot of the returned struct");
}

// function int Inner() { return MakeSlots().Slots[1]; }  Observe(Inner());
// The element is the statement's result, so it still points into the returned struct when the
// statement ends. The caller must get the number, not a read of the struct after it was freed.
TEST(AStaticArrayElementOfATemporaryStructIsReturnedByValue)
{
	StatementFixture f;
	IntObserver observer(f, "StatementObserveReturned");

	UIntProperty* slots = MakeIntLocal("Slots", 0, 3);
	UStruct* slotsStruct = GC::Alloc<UStruct>("ReturnedSlotsStruct", nullptr, ObjectFlags::NoFlags);
	slotsStruct->Properties.push_back(slots);
	slotsStruct->StructSize = 3 * sizeof(int32_t);
	slotsStruct->StructAlignment = alignof(int32_t);

	UStructProperty* returned = GC::Alloc<UStructProperty>("ReturnValue", nullptr, ObjectFlags::NoFlags);
	returned->Struct = slotsStruct;
	returned->ValueType = ExpressionValueType::ValueStruct;
	returned->DataOffset = { 0, 1 };
	returned->PropFlags = PropertyFlags::Parm | PropertyFlags::ReturnParm;
	UFunction* makeSlots = MakeNativeFunction("StatementMakeReturnedSlots", f.Class, { returned });
	NativeFunctions::NativeByName[{ makeSlots->Name, f.Class->Name }] = [slots](UObject*, ExpressionValue* args)
	{
		ExpressionValue member = args[0].Member(slots);
		for (int i = 0; i < 3; i++)
			member.ItemAt(i).Store(ExpressionValue::IntValue(100 + i));
	};

	StructMemberExpression* member = NewExpr<StructMemberExpression>();
	member->Field = slots;
	member->Value = f.CallOf(makeSlots);
	ReturnExpression* returnElement = NewExpr<ReturnExpression>();
	returnElement->Value = ElementOf(member, 1);
	UFunction* inner = f.MakeFunction("ReturnElementBody");
	StatementFixture::Append(inner, returnElement);

	UFunction* func = f.MakeFunction("ObserveReturnedElementBody");
	StatementFixture::Append(func, observer.Call(f.CallOf(inner)));
	StatementFixture::AppendReturn(func);

	RunOutcome outcome = f.Run(func);
	NativeFunctions::NativeByName.erase({ makeSlots->Name, f.Class->Name });

	CHECK_MSG(outcome.Thrown.empty(), "the statement threw: " + outcome.Thrown);
	CHECK_MSG(observer.Seen == std::vector<int>({ 101 }), "the caller did not get the second slot of the returned struct");
}
