#include "combat.hpp"
#include "movement.hpp"

namespace dcdc {
namespace {

// The first live enemy on a tile, in stable entity ID order.
const Entity* enemy_at(const World& world, Tile tile) {
    for (const auto& entry : world.entities) {
        if (entry.second.kind != ActorKind::enemy) continue;
        if (entry.second.hp <= 0) continue;
        if (same_tile(entry.second.position, tile)) return &entry.second;
    }
    return nullptr;
}

} // namespace

std::optional<Hit> resolve_direct_attack(const World& world, const Attack& attack,
                                         const WeaponDefinition& weapon) {
    const auto source = world.entities.find(attack.source);
    if (source == world.entities.end() || source->second.hp <= 0) return std::nullopt;
    if (!is_cardinal_step(attack.dx, attack.dy)) return std::nullopt;

    // Content validates melee range to exactly 1, so one ray serves both weapon kinds.
    const int reach = weapon.kind == WeaponKind::melee ? 1 : weapon.range;
    for (int step = 1; step <= reach; ++step) {
        const Tile tile{source->second.position.x + attack.dx * step,
                        source->second.position.y + attack.dy * step};
        if (is_solid(world.floor.grid, tile)) return std::nullopt;
        if (const Entity* target = enemy_at(world, tile)) {
            return Hit{attack.source, target->id, weapon.damage, weapon.id};
        }
    }
    return std::nullopt;
}

} // namespace dcdc
