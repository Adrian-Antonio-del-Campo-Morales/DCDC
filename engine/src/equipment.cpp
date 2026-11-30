#include "equipment.hpp"

#include <utility>

namespace dcdc {
namespace {

// Fixed seed mixing so one roll depends only on the run seed and the allocated item ID.
std::uint64_t splitmix64(std::uint64_t value) {
    value += 0x9E3779B97F4A7C15ULL;
    std::uint64_t mixed = value;
    mixed = (mixed ^ (mixed >> 30)) * 0xBF58476D1CE4E5B9ULL;
    mixed = (mixed ^ (mixed >> 27)) * 0x94D049BB133111EBULL;
    return mixed ^ (mixed >> 31);
}

} // namespace

const Item* weapon_at(const Loadout& loadout, unsigned slot) {
    if (slot >= loadout.weapons.size()) return nullptr;
    if (!loadout.weapons[slot]) return nullptr;
    return &*loadout.weapons[slot];
}

bool switch_weapon(Loadout& loadout, unsigned slot) {
    if (weapon_at(loadout, slot) == nullptr) return false;
    loadout.active_slot = slot;
    return true;
}

bool replace_weapon(Loadout& loadout, unsigned slot, Item item) {
    if (weapon_at(loadout, slot) == nullptr) return false;
    loadout.weapons[slot] = std::move(item);
    return true;
}

bool loadout_has_weapon(const Loadout& loadout, const std::string& definition) {
    for (const std::optional<Item>& item : loadout.weapons) {
        if (item && item->definition == definition) return true;
    }
    return false;
}

std::size_t roll_modifier_index(std::uint64_t seed, Id item_id, std::size_t pool_size) {
    if (pool_size == 0) return 0;
    // 0x4C4F4F54 is the fixed "LOOT" purpose tag; the salt keeps this stream independent of
    // floor generation while staying reproducible for one run seed and item ID.
    return roll_index(seed, 0x4C4F4F54ULL ^ item_id, pool_size);
}

std::size_t roll_index(std::uint64_t seed, Id tag, std::size_t count) {
    if (count == 0) return 0;
    return static_cast<std::size_t>(splitmix64(seed ^ tag) % count);
}

const Item* active_weapon(const Loadout& loadout) { return weapon_at(loadout, loadout.active_slot); }

bool equip_armor(Loadout& loadout, Item item) {
    if (loadout.armor) return false;
    loadout.armor = std::move(item);
    return true;
}

bool equip_or_replace_armor(Loadout& loadout, Item item) {
    loadout.armor = std::move(item);
    return true;
}

const Item* equipped_armor(const Loadout& loadout) {
    return loadout.armor ? &*loadout.armor : nullptr;
}

const WeaponDefinition* weapon_definition_at(const Loadout& loadout, const Catalogue& catalogue,
                                             unsigned slot) {
    const Item* item = weapon_at(loadout, slot);
    if (item == nullptr) return nullptr;
    return find_weapon(catalogue, item->definition);
}

} // namespace dcdc
