#pragma once
#include "world.hpp"

namespace dcdc {
// Enemies evaluate a step on every sixth tick, matching the player's movement cadence.
inline constexpr Id kEnemyMovementCadence = 6;
// One enemy decision taken against the frozen tick-start world. Workers produce intentions
// without mutating the world they read; the simulation applies them in actor ID order.
struct EnemyIntent {
    Id actor = 0;
    bool attack = false;
    SetMovement movement{0, 0};
};
// Decide one enemy's action from the tick-start world. It attacks when the player is within
// reach and its cooldown is ready; otherwise it steps toward the player along the dominant
// axis, and only on a movement tick.
EnemyIntent decide_enemy(const World& tick_start, Id actor, Id player, Id tick);
} // namespace dcdc
