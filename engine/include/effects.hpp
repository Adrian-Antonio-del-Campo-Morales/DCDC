#pragma once
#include "combat.hpp"

namespace dcdc {
// Apply the root hit and its triggered effects to live health in deterministic order.
// Enforce the causal-path cycle check and work limit specified by the architecture.
void resolve_effects(World& world, const Hit& root, const Loadout& source_equipment);
} // namespace dcdc
