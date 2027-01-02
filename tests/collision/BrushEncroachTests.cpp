#include "Precomp.h"
#include "TestRunner.h"
#include "Collision/TopLevel/Blocking.h"

// A moving brush encroaches on an actor it overlaps when the actor is not static and collides
// with the world, and the brush's own bBlockPlayers decides for a player pawn while its
// bBlockActors decides for everything else, a projectile included. The actor's own block flags
// do not enter.

TEST(BrushEncroachesByTheMovingBrushRule)
{
	const EncroachedKind kinds[] = {
		EncroachedKind::PlayerPawn, EncroachedKind::OtherPawn, EncroachedKind::Projectile, EncroachedKind::OtherActor };

	int cases = 0;
	int wrong = 0;
	for (EncroachedKind kind : kinds)
	{
		for (int actorFlags = 0; actorFlags < 16; actorFlags++)
		{
			for (int brushFlags = 0; brushFlags < 4; brushFlags++)
			{
				EncroachedActor actor;
				actor.kind = kind;
				actor.collidesWorld = (actorFlags & 1) != 0;
				actor.blocksPlayers = (actorFlags & 2) != 0;
				actor.blocksActors = (actorFlags & 4) != 0;
				actor.isStatic = (actorFlags & 8) != 0;

				EncroachingBrush brush;
				brush.blocksPlayers = (brushFlags & 1) != 0;
				brush.blocksActors = (brushFlags & 2) != 0;

				bool expected = !actor.isStatic && actor.collidesWorld && (kind == EncroachedKind::PlayerPawn ? brush.blocksPlayers : brush.blocksActors);

				cases++;
				if (BrushEncroaches(brush, actor) != expected)
					wrong++;
			}
		}
	}

	CHECK_EQ(cases, 256);
	CHECK_MSG(wrong == 0, std::to_string(wrong) + " of " + std::to_string(cases) + " cases disagree with the brush rule");
}
