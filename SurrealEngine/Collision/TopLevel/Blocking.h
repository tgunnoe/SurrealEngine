#pragma once

// What a moving actor ran into. A mover's brush is the one kind of actor that a trace reports
// for the world's geometry, so the rule below tells it apart from every other actor.
enum class HitKind
{
	Level,
	MoverBrush,
	Actor
};

// The moving actor, as the blocking rule reads it.
struct MovingActor
{
	bool isPlayerOrProjectile = false; // these are stopped by bBlockPlayers, everything else by bBlockActors
	bool collidesWorld = false;
	bool blocksPlayers = false;
	bool blocksActors = false;
};

// What the moving actor ran into. The level has no flags of its own, so a hit on it leaves them false.
struct HitTarget
{
	HitKind kind = HitKind::Level;
	bool isPlayerOrProjectile = false;
	bool blocksPlayers = false;
	bool blocksActors = false;
	bool isBaseOfMoving = false; // the moving actor is based on the hit actor
	bool isBasedOnMoving = false; // the hit actor is based on the moving actor
};

// Whether an actor's own flags stop the moving one: both flags of the pair that the kind of the
// moving actor, or of the hit actor, selects have to be set.
inline bool ActorBlocks(const MovingActor& moving, const HitTarget& hit)
{
	if (moving.isPlayerOrProjectile || hit.isPlayerOrProjectile)
		return hit.blocksPlayers && moving.blocksPlayers;
	return hit.blocksActors && moving.blocksActors;
}

// Whether a hit stops the moving actor. Nothing that rides the moving actor stops it, and what it
// rides does not either unless the caller asks for its own base to block (it does when it checks
// whether it can stand). The level stops an actor that collides with the world, whatever the base
// flags say: a world hit carries the level's LevelInfo, which can lie on the moving actor's base
// chain.
//
// A mover's brush is world geometry to whatever collides with the world, so the mover's own flag
// decides, whatever flags the moving actor carries.
inline bool HitBlocks(const MovingActor& moving, const HitTarget& hit, bool isOwnBaseBlocking)
{
	if (hit.kind != HitKind::Level && (hit.isBasedOnMoving || (hit.isBaseOfMoving && !isOwnBaseBlocking)))
		return false;

	switch (hit.kind)
	{
	case HitKind::Level:
		return moving.collidesWorld;
	case HitKind::MoverBrush:
		return moving.collidesWorld && (moving.isPlayerOrProjectile ? hit.blocksPlayers : hit.blocksActors);
	case HitKind::Actor:
		return ActorBlocks(moving, hit);
	}
	return false;
}

// What kind of actor a moving brush has run into. The rule below tells a player pawn from any
// other pawn and from a projectile, which MovingActor and HitTarget cannot.
enum class EncroachedKind
{
	PlayerPawn,
	OtherPawn,
	Projectile,
	OtherActor
};

// The actor a moving brush has run into.
struct EncroachedActor
{
	EncroachedKind kind = EncroachedKind::OtherActor;
	bool collidesWorld = false;
	bool blocksPlayers = false;
	bool blocksActors = false;
	bool isStatic = false;
};

// The moving brush's own flags.
struct EncroachingBrush
{
	bool blocksPlayers = false;
	bool blocksActors = false;
};

// Whether a moving brush encroaches on an actor it overlaps. All of these have to hold:
// - the actor is not static, since a static actor is part of the level;
// - the actor collides with the world;
// - the brush's own flag stops the actor's kind: bBlockPlayers for a player pawn, bBlockActors for
//   anything else, a projectile included, as a trace against the brush reads it;
// - the actor's own flag blocks: bBlockPlayers for a player pawn or a projectile, bBlockActors
//   for anything else. A trace against the brush does not ask this; the encroach check does, so
//   that a mover passes by what blocks nothing (an item on a lift, a pickup in a wall's way).
//
// How the original game decides this is not known. This rule is chosen because the stock maps
// need it: a lift that carries a placed item, a wall that opens past a pickup, a lock that turns
// past static blockers. Against the rule before this branch it only removes cases, and only for
// a mover that slides.
inline bool BrushEncroaches(const EncroachingBrush& brush, const EncroachedActor& actor)
{
	bool brushStops = actor.kind == EncroachedKind::PlayerPawn ? brush.blocksPlayers : brush.blocksActors;
	bool actorBlocks = (actor.kind == EncroachedKind::PlayerPawn || actor.kind == EncroachedKind::Projectile) ? actor.blocksPlayers : actor.blocksActors;
	return !actor.isStatic && actor.collidesWorld && brushStops && actorBlocks;
}
