#pragma once
#include "simulation.hpp"

namespace dcdc {
// Query a single move on the authoritative floor. The caller commits the position
// only after this check succeeds. Positions and directions use integer tile units.
bool can_enter(const FloorView& floor, const std::vector<ActorView>& actors,
               const ActorView& mover, SetMovement direction);
} // namespace dcdc
