#include "equipment.hpp"

namespace dcdc {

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

const Item* active_weapon(const Loadout& loadout) { return weapon_at(loadout, loadout.active_slot); }

const WeaponDefinition* weapon_definition_at(const Loadout& loadout, const Catalogue& catalogue,
                                             unsigned slot) {
    const Item* item = weapon_at(loadout, slot);
    if (item == nullptr) return nullptr;
    return find_weapon(catalogue, item->definition);
}

} // namespace dcdc
