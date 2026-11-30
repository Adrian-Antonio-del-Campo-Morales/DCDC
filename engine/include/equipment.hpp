#pragma once
#include "content.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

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
// Install a body item even when the slot is occupied, discarding the previous piece. The floor's
// loot pickup uses this; the shop keeps its one-purchase rule through equip_armor.
bool equip_or_replace_armor(Loadout& loadout, Item item);
// Deterministic index into a fixed candidate list: splitmix64(seed ^ tag) % count. One purpose
// tag keeps independent draws (a purchase roll and the floor's drop) reproducible and separate.
std::size_t roll_index(std::uint64_t seed, Id tag, std::size_t count);
// Select an occupied weapon slot. Return false and preserve the loadout on invalid input.
bool switch_weapon(Loadout& loadout, unsigned slot);
// Replace the item in an occupied weapon slot, keeping the selected slot unchanged. The
// discarded item leaves with its installed modifier instances. Return false and preserve the
// loadout when the slot is empty or out of range.
bool replace_weapon(Loadout& loadout, unsigned slot, Item item);
// True when any weapon slot holds this catalogue definition. The shop does not use it as an
// offer authority: a run-scoped purchase ledger decides that, because it must also refuse a
// rebuy after the bought item was replaced.
bool loadout_has_weapon(const Loadout& loadout, const std::string& definition);
// The deterministic purchase roll: splitmix64(seed ^ 0x4C4F4F54 ^ item_id) % pool_size.
// The same run seed and item ID always select the same pool entry. Requires pool_size > 0.
std::size_t roll_modifier_index(std::uint64_t seed, Id item_id, std::size_t pool_size);
// Return the weapon in a slot, or nullptr when the slot is empty or out of range.
const Item* weapon_at(const Loadout& loadout, unsigned slot);
// Return the currently equipped weapon or nullptr for an empty slot.
const Item* active_weapon(const Loadout& loadout);
// Resolve a weapon slot against the catalogue: the item's definition, or nullptr when the
// slot is empty or the definition is unknown.
const WeaponDefinition* weapon_definition_at(const Loadout& loadout, const Catalogue& catalogue,
                                             unsigned slot);
} // namespace dcdc
