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

std::vector<Id> ability_targets(const World& world, Id source, int radius) {
    std::vector<Id> targets;
    const auto caster = world.entities.find(source);
    if (caster == world.entities.end() || caster->second.hp <= 0) return targets;
    // std::map iteration is ascending entity ID, so the target order is deterministic.
    for (const auto& entry : world.entities) {
        if (entry.second.kind != ActorKind::enemy || entry.second.hp <= 0) continue;
        if (tile_distance(caster->second.position, entry.second.position) <= radius) {
            targets.push_back(entry.first);
        }
    }
    return targets;
}

std::vector<Id> chain_targets(const World& world, Id source, Id primary_target, int radius) {
    std::vector<Id> targets;
    const auto primary = world.entities.find(primary_target);
    if (primary == world.entities.end() || primary->second.hp <= 0) return targets;
    // The ordered pair starts with the primary even though a lower-ID arc may follow it: this
    // deliberately differs from the single global ascending pass of an ability.
    targets.push_back(primary_target);
    Id arc = 0;
    int arc_distance = 0;
    // std::map iteration is ascending entity ID, and only a strictly nearer enemy replaces the
    // incumbent, so an equal distance keeps the lower ID.
    for (const auto& entry : world.entities) {
        if (entry.first == source || entry.first == primary_target) continue;
        if (entry.second.kind != ActorKind::enemy || entry.second.hp <= 0) continue;
        const int distance = tile_distance(primary->second.position, entry.second.position);
        if (distance > radius) continue;
        if (arc == 0 || distance < arc_distance) {
            arc = entry.first;
            arc_distance = distance;
        }
    }
    if (arc != 0) targets.push_back(arc);
    return targets;
}

} // namespace dcdc
