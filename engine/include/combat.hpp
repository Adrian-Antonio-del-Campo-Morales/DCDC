#pragma once
#include "content.hpp"
#include "world.hpp"

#include <optional>

namespace dcdc {
// An attack intention is checked again after movement, against live authoritative state.
// The direction is one cardinal tile step; the caller resolves the weapon from the slot
// captured when the command was consumed.
struct Attack {
    Id source = 0;
    int dx = 0;
    int dy = 0;
};
// One eligible direct hit: the target and the weapon's catalogue base damage. `definition` is
// the content ID that produced the hit (a weapon for players, an actor for enemies) and is the
// root provenance the effects resolver reports on a content failure.
struct Hit {
    Id source = 0;
    Id target = 0;
    int base_damage = 0;
    std::string definition;
};
// Check reach and eligibility against the current world: the source is alive, the direction
// is cardinal, and the first live enemy on the ray is within the weapon's reach with no wall
// in between. Return the hit, or nothing when the attack is not eligible.
std::optional<Hit> resolve_direct_attack(const World& world, const Attack& attack,
                                         const WeaponDefinition& weapon);
// Every live enemy within `radius` Manhattan tiles of `source`, in ascending entity ID order.
// Walls and line of sight are ignored: the ability is an area effect around the caster, and the
// caller re-checks each target's liveness at its own resolution time.
std::vector<Id> ability_targets(const World& world, Id source, int radius);
// The ordered targets of one magic cast: exactly [primary], or [primary, arc]. The arc is the
// nearest other live enemy within `radius` Manhattan tiles of the primary, ignoring walls and
// excluding the caster; an equal distance keeps the lower entity ID. The caller resolves the
// primary first and re-checks the arc target's liveness at its own resolution.
std::vector<Id> chain_targets(const World& world, Id source, Id primary_target, int radius);
} // namespace dcdc
