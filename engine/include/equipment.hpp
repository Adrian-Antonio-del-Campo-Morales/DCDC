#pragma once
#include "content.hpp"
#include <array>

namespace dcdc {
// A rolled item keeps a stable identity and refers back to its catalogue definition.
struct Item {
    Id id;
    std::string definition;
    // Catalogue modifier IDs and the instances installed from them once, when the item entered
    // the run. A weapon's instances apply only while that weapon is the active one.
    std::vector<std::string> modifiers;
    std::vector<ModifierInstance> modifier_instances;
};
// Build retained across floors; weapon slots use zero-based indices.
struct Loadout {
    std::array<std::optional<Item>, 2> weapons;
    unsigned active_slot;
    std::vector<Item> armor, passives;
};
// Select an occupied weapon slot. Return false and preserve the loadout on invalid input.
bool switch_weapon(Loadout& loadout, unsigned slot);
// Return the weapon in a slot, or nullptr when the slot is empty or out of range.
const Item* weapon_at(const Loadout& loadout, unsigned slot);
// Return the currently equipped weapon or nullptr for an empty slot.
const Item* active_weapon(const Loadout& loadout);
// Resolve a weapon slot against the catalogue: the item's definition, or nullptr when the
// slot is empty or the definition is unknown.
const WeaponDefinition* weapon_definition_at(const Loadout& loadout, const Catalogue& catalogue,
                                             unsigned slot);
} // namespace dcdc
