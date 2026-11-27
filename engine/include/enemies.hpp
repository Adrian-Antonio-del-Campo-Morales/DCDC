#pragma once
#include "combat.hpp"

namespace dcdc {
// A worker produces intentions without mutating the world it reads.
struct EnemyIntent { Id actor; SetMovement movement; std::optional<Attack> attack; };
// Decide one enemy's action from the tick-start world; the simulation merges by actor ID.
EnemyIntent decide_enemy(const World& tick_start, Id actor, Id player, Id tick);
} // namespace dcdc
