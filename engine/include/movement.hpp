#pragma once
#include "simulation.hpp"

namespace dcdc {
// True for exactly one cardinal tile step; a stationary request is not cardinal.
bool is_cardinal_step(int dx, int dy);
// Query a single move on the authoritative floor. The caller commits the position
// only after this check succeeds. Positions and directions use integer tile units.
bool can_enter(const FloorView& floor, const std::vector<ActorView>& actors,
               const ActorView& mover, SetMovement direction);
} // namespace dcdc
