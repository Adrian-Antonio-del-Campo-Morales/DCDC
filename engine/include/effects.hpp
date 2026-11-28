#pragma once
#include "combat.hpp"

namespace dcdc {
// Apply a resolved hit to live health. Flat adjustments are applied first; multipliers and
// triggered follow-ups belong to the follow-up effects feature.
void resolve_effects(World& world, const Hit& root, int flat_bonus);
} // namespace dcdc
