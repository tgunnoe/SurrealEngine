#include "Precomp.h"
#include "TestRunner.h"
#include "Collision/TopLevel/Blocking.h"

// A moving brush encroaches on an actor it overlaps when the actor is not static, collides with
// the world, is stopped by the brush's own flag (bBlockPlayers for a player pawn, bBlockActors
// for anything else, a projectile included, as a trace against the brush reads it) and blocks
// by its own flag (bBlockPlayers for a player pawn or a projectile, bBlockActors otherwise).
// The last clause is what a trace against the brush does not ask: the encroach check passes by
// what blocks nothing. How the original game decides is not known; the rule is chosen because
// the stock maps need it.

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

				bool brushSide = kind == EncroachedKind::PlayerPawn ? brush.blocksPlayers : brush.blocksActors;
				bool actorSide = (kind == EncroachedKind::PlayerPawn || kind == EncroachedKind::Projectile) ? actor.blocksPlayers : actor.blocksActors;
				bool expected = !actor.isStatic && actor.collidesWorld && brushSide && actorSide;

				cases++;
				if (BrushEncroaches(brush, actor) != expected)
					wrong++;
			}
		}
	}

	CHECK_EQ(cases, 256);
	CHECK_MSG(wrong == 0, std::to_string(wrong) + " of " + std::to_string(cases) + " cases disagree with the brush rule");
}
