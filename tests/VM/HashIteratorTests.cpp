#include "Precomp.h"
#include "TestRunner.h"
#include "VM/Iterator.h"
#include "Packages/Core/UClass.h"
#include "Packages/Engine/Actors/UActor.h"
#include "Packages/Engine/Actors/Info/ULevelInfo.h"
#include "Packages/Engine/Resources/Level/ULevel.h"
#include "Collision/TopLevel/CollisionTest.h"
#include "PropertyOffsets.h"
#include "Utils/AlignedAlloc.h"
#include <cstring>
#include <string>
#include <vector>

// The collision hash files an actor under every cell its box touches, so an actor wider than a cell
// is stored more than once. A query that walks the cells must still yield it once: a script that
// counts the actors around it, or damages each of them, would otherwise do it twice.
//
// RadiusActorsIterator never reads the collision hash, so its test stays green with all duplicate
// removal disabled and pins only the iterator's own list. The other two query the collision hash.

namespace
{
	constexpr size_t LocationAt = 0;
	constexpr size_t HeightAt = 12;
	constexpr size_t RadiusAt = 16;
	constexpr size_t BrushAt = 24;
	constexpr size_t LevelAt = 32;
	constexpr size_t FlagsAt = 40;
	constexpr size_t BlockSize = 48;

	struct HashWorld
	{
		UClass* ActorClass = GC::Alloc<UClass>("Actor", nullptr, ObjectFlags::NoFlags);
		ULevelInfo* Info = GC::Alloc<ULevelInfo>("HashLevelInfo", ActorClass, ObjectFlags::NoFlags);
		ULevel* Level = GC::Alloc<ULevel>("HashLevel", nullptr, ObjectFlags::NoFlags);
		int Made = 0;

		HashWorld()
		{
			PropOffsets_Actor.Location.DataOffset = LocationAt;
			PropOffsets_Actor.CollisionHeight.DataOffset = HeightAt;
			PropOffsets_Actor.CollisionRadius.DataOffset = RadiusAt;
			PropOffsets_Actor.Brush.DataOffset = BrushAt;
			PropOffsets_Actor.XLevel.DataOffset = LevelAt;
			PropOffsets_Actor.bCollideActors.DataOffset = FlagsAt;
			PropOffsets_Actor.bCollideActors.BitfieldMask = 1;
			PropOffsets_Actor.bHidden.DataOffset = FlagsAt;
			PropOffsets_Actor.bHidden.BitfieldMask = 2;
			Level->Collision.SetLevel(Info, Level);
		}

		UActor* Add(const vec3& location, float height, float radius, bool inCollision)
		{
			UActor* actor = GC::Alloc<UActor>("HashActor" + std::to_string(Made++), ActorClass, ObjectFlags::NoFlags);
			actor->PropertyData.Data = AlignedAlloc(16, BlockSize);
			actor->PropertyData.Size = BlockSize;
			std::memset(actor->PropertyData.Data, 0, BlockSize);
			actor->Location() = location;
			actor->CollisionHeight() = height;
			actor->CollisionRadius() = radius;
			actor->XLevel() = Level;
			actor->bCollideActors() = true;
			Level->Actors.push_back(actor);
			if (inCollision)
				Level->Collision.AddToCollision(actor);
			return actor;
		}

		// A box 80 wide centred on a cell border of 256 units, so it is filed under four cells
		UActor* AddAcrossTwoCells() { return Add(vec3(256.0f, 0.0f, 100.0f), 40.0f, 40.0f, true); }

		// The cells of the box's span that hold the actor
		size_t CellsOf(UActor* actor)
		{
			CollisionTester tester(&Level->Collision);
			size_t cells = 0;
			for (int y = -1; y <= 0; y++)
			{
				for (int x = 0; x <= 1; x++)
				{
					for (UActor* stored : tester.GetActors(x, y, 0))
					{
						if (stored == actor)
							cells++;
					}
				}
			}
			return cells;
		}
	};

	size_t CountYields(Iterator& iterator, UObject** slot, UActor* wanted)
	{
		size_t yields = 0;
		size_t guard = 0;
		while (guard++ < 64 && iterator.Next())
		{
			if (*slot == wanted)
				yields++;
		}
		return yields;
	}
}

TEST(ARadiusActorsIteratorVisitsAnActorInTwoCellsOnce)
{
	HashWorld world;
	UActor* actor = world.AddAcrossTwoCells();
	CHECK_MSG(world.CellsOf(actor) > 1, "the actor was meant to be held in more than one cell");

	UObject* slot = nullptr;
	RadiusActorsIterator iterator({ world.Level }, world.ActorClass, &slot, 1000.0f, vec3(256.0f, 0.0f, 100.0f));
	CHECK_EQ(CountYields(iterator, &slot, actor), static_cast<size_t>(1));
}

TEST(AVisibleCollidingActorsIteratorVisitsAnActorInTwoCellsOnce)
{
	HashWorld world;
	UActor* actor = world.AddAcrossTwoCells();
	CHECK_MSG(world.CellsOf(actor) > 1, "the actor was meant to be held in more than one cell");

	UObject* slot = nullptr;
	VisibleCollidingActorsIterator iterator({ world.Level }, world.ActorClass, &slot, 500.0f, vec3(256.0f, 0.0f, 100.0f), true);
	CHECK_EQ(CountYields(iterator, &slot, actor), static_cast<size_t>(1));
}

TEST(ATouchingActorsIteratorVisitsAnActorInTwoCellsOnce)
{
	HashWorld world;
	UActor* actor = world.AddAcrossTwoCells();
	CHECK_MSG(world.CellsOf(actor) > 1, "the actor was meant to be held in more than one cell");
	UActor* caller = world.Add(vec3(256.0f, 0.0f, 100.0f), 40.0f, 40.0f, false);

	UObject* slot = nullptr;
	TouchingActorsIterator iterator(caller, world.ActorClass, &slot);
	CHECK_EQ(CountYields(iterator, &slot, actor), static_cast<size_t>(1));
}
