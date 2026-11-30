#pragma once
#include "world.hpp"

namespace dcdc {
// The outcome of advancing one travelling shot by one simulation tick.
struct ProjectileStep {
    // True when the shot leaves the world after this step: it hit a wall, spent its lifetime or
    // reached a live target.
    bool remove = false;
    // True when the shot entered the target's tile. The caller applies the hit through the
    // shared effects resolver; this helper never changes actor health.
    bool hit = false;
    Id target = 0;
};

// Advance one projectile one fixed tick. A telegraphed shot first counts its telegraph down
// without moving. Afterwards it moves exactly one cardinal tile, spends one lifetime tick and
// stops on the first solid tile. The shot never homes and never searches another target, so a
// target that steps off the line is missed. `target` is the only actor this shot can hit.
ProjectileStep advance_projectile(const World& world, Projectile& projectile, Id target);
} // namespace dcdc
