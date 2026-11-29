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
// Build retained across floors; weapon slots use zero-based indices. The body has exactly
// one armor slot: once equipped it stays for the run and cannot be replaced or duplicated.
struct Loadout {
    std::array<std::optional<Item>, 2> weapons;
    unsigned active_slot;
    std::optional<Item> armor;
    std::vector<Item> passives;
};
// Equip a body item. Return false and preserve the loadout when the slot is already occupied.
bool equip_armor(Loadout& loadout, Item item);
// Return the equipped body item, or nullptr when the run is unarmored.
const Item* equipped_armor(const Loadout& loadout);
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
