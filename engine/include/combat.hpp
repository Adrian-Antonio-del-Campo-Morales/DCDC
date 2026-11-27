#pragma once
#include "world.hpp"
#include "equipment.hpp"

namespace dcdc {
// An attack intention is checked again after movement, against live authoritative state.
struct Attack { Id source, target; std::string behavior; };
struct Hit { Id source, target; int base_damage; };
// Check reach and eligibility. Return a hit for an eligible direct attack.
std::optional<Hit> resolve_direct_attack(const World& world, const Attack& attack,
                                         const Loadout& equipment);
} // namespace dcdc
