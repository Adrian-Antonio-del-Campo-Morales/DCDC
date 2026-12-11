#pragma once
#include "world.hpp"

namespace dcdc {
// Enemies evaluate a step on every sixth tick, matching the player's movement cadence.
inline constexpr Id kEnemyMovementCadence = 6;
// One enemy decision taken against the frozen tick-start world. Workers produce intentions
// without mutating the world they read; the simulation applies them in actor ID order.
struct EnemyIntent {
    Id actor = 0;
    // Direct strike for an ordinary enemy; `fire` spawns one travelling shot for an enemy whose
    // catalogue definition declares a projectile. At most one of the two is set.
    bool attack = false;
    bool fire = false;
    SetMovement movement{0, 0};
};
// True when `attacker` may strike `target` from where it stands: both are alive, the tiles
// are on one cardinal axis, the distance is within the attacker's range, and every tile
// strictly between them is open. A range-1 attacker has no between tile, so its rule is
// exactly the old distance test.
bool enemy_can_strike(const World& tick_start, Id attacker, Id target);
// Decide one enemy's action from the tick-start world. It attacks (or, for a projectile enemy,
// fires) when the player stands on a clear cardinal ray within reach and the cooldown is ready;
// while that ray holds it stays put, and otherwise it steps toward the player along the dominant
// axis on a movement tick.
EnemyIntent decide_enemy(const World& tick_start, Id actor, Id player, Id tick, Id movement_cadence = kEnemyMovementCadence);
} // namespace dcdc
