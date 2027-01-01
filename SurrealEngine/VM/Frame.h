#pragma once

#include "ExpressionValue.h"
#include "Iterator.h"

class DebuggerWindow;
class Bytecode;
class UObject;
class UFunction;
class Expression;
struct ExpressionEvalResult;

enum class FrameRunState
{
	Running,
	DebugBreak,
	StepInto,
	StepOver,
	StepOut
};

enum class LatentRunState
{
	Continue,
	Stop,
	Sleep,
	FinishAnim,
	FinishInterpolation,
	MoveTo,
	MoveToward,
	StrafeTo,
	StrafeFacing,
	TurnTo,
	TurnToward,
	WaitForLanding
};

struct Breakpoint
{
	NameString Class;
	NameString Function;
	NameString State;
	Expression* Expr = nullptr;
	UProperty* Property = nullptr; // For watchpoints. Not implemented yet.
	bool Enabled = true;
};

// An entry of the script-call trace: calls on objects of this class or a subclass are traced,
// only those of Function when it is not None.
struct TraceFilter
{
	NameString Class;
	NameString Function;
};

// How a log line names an object: "None" for null, its name, or "<unnamed ClassName>" for an
// object with no name, which is what `new` makes when the script gives none.
std::string ObjectLabel(UObject* obj);

struct Trace
{
	NameString Function;
	std::function<void(UFunction* func, UObject* instance, const ArrayView<ExpressionValue>& args)> Callback;
	bool Enabled = true;
};

class Frame
{
public:
	static ExpressionValue Call(UFunction* func, UObject* instance, const ArrayView<ExpressionValue>& args);
	static std::string GetCallstack();
	static std::string GetDisassembly(Expression* statement);
	static std::string FormatTraceArgs(const ArrayView<ExpressionValue>& args);

	static bool AddBreakpoint(const NameString& cls, const NameString& func, const NameString& state = {}, int statementIndex = 0);
	static void AddTrace(const NameString& func, std::function<void(UFunction* func, UObject* instance, const ArrayView<ExpressionValue>& args)> callback);

	static Array<TraceFilter> TraceEntries;

	static std::function<void()> RunDebugger;
	static Array<Breakpoint> Breakpoints;
	static Array<Trace> Traces;
	static Array<Frame*> Callstack;
	static FrameRunState RunState;
	static Frame* StepFrame;
	static Expression* StepExpression;
	static std::string ExceptionText;
	static bool BreakOnError;

	static void Break();
	static void Resume();
	static void StepInto();
	static void StepOver();
	static void StepOut();
	static void ThrowException(const std::string& text);

	// A level change starts the out of range index reports over, so each level says its own once.
	static void ForgetOutOfRangeSites();

	static std::unique_ptr<Iterator> CreatedIterator;

	Frame(UObject* instance, UStruct* func, size_t statementIndex, bool isStateFrame);
	~Frame();

	void SetState(UStruct* func);

	// Destructs and frees the local variables now, leaving none. The destructor and SetState find
	// nothing left to do. A collection calls this before it frees anything, because the variables are
	// destructed through the properties of a function or state that the same collection may free.
	void ReleaseVariables() { DeinitVariables(); }
	void SetLatentState(LatentRunState state) { LatentState = state; }
	void GotoLabel(const NameString& label);
	void Tick();

	UStruct* GetFunc() const { return Func; }
	void* GetVariables() const { return Variables; }
	std::string GetName();
	size_t GetStatementIndex() const { return StatementIndex; }
	UObject* GetUObject() const { return Object; }
	LatentRunState GetLatentState() const { return LatentState; }

private:
	void InitVariables();
	void DeinitVariables();

	bool IsStateFrame = false;
	void* Variables = nullptr;
	UObject* Object = nullptr;
	UStruct* Func = nullptr;
	size_t StatementIndex = 0;
	LatentRunState LatentState = LatentRunState::Continue;
	Array<std::unique_ptr<Iterator>> Iterators;

	ExpressionEvalResult Run();
	void ProcessSwitch(const ExpressionValue& condition);

	static ExpressionEvalResult RunExpr(Expression* expr, UObject* self, UObject* context, void* variables);
	static ExpressionValue CallNative(UFunction* func, UObject* instance, const ArrayView<ExpressionValue>& args);
	static void TraceCall(UFunction* func, UObject* instance, const ArrayView<ExpressionValue>& args);
	static void TraceScriptCall(UFunction* func, UObject* instance, const ArrayView<ExpressionValue>& args);

	struct ActiveCallStackFrame
	{
		ActiveCallStackFrame(Frame* frame) { Frame::Callstack.push_back(frame); }
		~ActiveCallStackFrame() { Frame::Callstack.pop_back(); }
	};

	Frame(const Frame&) = delete;
	Frame& operator=(const Frame&) = delete;
};
