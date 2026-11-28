#include "effects.hpp"

namespace dcdc {

void resolve_effects(World& world, const Hit& root, int flat_bonus) {
    const auto target = world.entities.find(root.target);
    if (target == world.entities.end()) return;
    target->second.hp -= root.base_damage + flat_bonus;
}

} // namespace dcdc
