#pragma once
#include "simulation.hpp"

#include <map>
#include <string>
#include <vector>

namespace dcdc {
// Immutable definitions shared by every run. Keys are stable JSON content IDs.
struct ActorDefinition {
    std::string id;
    ActorKind kind;
    int initial_hp;
    // Enemies act with a direct attack; players carry a starting loadout instead.
    int attack_damage = 0;
    int attack_range = 0;
    unsigned attack_cooldown_ticks = 0;
    // Player starting loadout (at most two slots) and permanent passive effects.
    std::vector<std::string> weapons;
    std::vector<std::string> passives;
};
struct WeaponDefinition {
    std::string id;
    WeaponKind kind = WeaponKind::melee;
    int damage = 0;
    int range = 0;
    unsigned cooldown_ticks = 0;
};
// A passive modifies combat outcomes while it is held. The first slice supports a flat
// damage bonus on the holder's attacks.
struct PassiveDefinition { std::string id; int damage_bonus = 0; };
// A permanent upgrade is earned in a profile and raises the player's attacks per level.
struct UpgradeDefinition { std::string id; int damage_bonus_per_level = 0; };
struct Catalogue {
    std::map<std::string, ActorDefinition> actors;
    std::map<std::string, WeaponDefinition> weapons;
    std::map<std::string, PassiveDefinition> passives;
    std::map<std::string, UpgradeDefinition> upgrades;
};
// Resolve a weapon definition; nullptr when the catalogue does not define it.
const WeaponDefinition* find_weapon(const Catalogue& catalogue, const std::string& id);
// Read JSON, resolve references, and report the path and field of an invalid definition.
Catalogue load_catalogue(const std::string& directory);
} // namespace dcdc
