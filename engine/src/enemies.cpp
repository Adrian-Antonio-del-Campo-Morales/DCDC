#include "enemies.hpp"

#include <cstdlib>

namespace dcdc {
namespace {

int sign_of(int value) { return (value > 0) - (value < 0); }

} // namespace

bool enemy_can_strike(const World& tick_start, Id attacker, Id target) {
    const auto source = tick_start.entities.find(attacker);
    if (source == tick_start.entities.end() || source->second.hp <= 0) return false;
    const auto victim = tick_start.entities.find(target);
    if (victim == tick_start.entities.end() || victim->second.hp <= 0) return false;

    const Tile from = source->second.position;
    const Tile to = victim->second.position;
    const int dx = to.x - from.x;
    const int dy = to.y - from.y;
    // A strike follows one cardinal axis; a diagonal target is never on the ray.
    if (dx != 0 && dy != 0) return false;
    const int distance = tile_distance(from, to);
    if (distance > source->second.attack_range) return false;

    // Only the strictly-between tiles can block, so a range-1 strike keeps its old rule.
    const int step_x = sign_of(dx);
    const int step_y = sign_of(dy);
    for (int offset = 1; offset < distance; ++offset) {
        const Tile between{from.x + step_x * offset, from.y + step_y * offset};
        if (is_solid(tick_start.floor.grid, between)) return false;
    }
    return true;
}

EnemyIntent decide_enemy(const World& tick_start, Id actor, Id player, Id tick, Id movement_cadence) {
    EnemyIntent intent;
    intent.actor = actor;

    const auto enemy = tick_start.entities.find(actor);
    if (enemy == tick_start.entities.end() || enemy->second.hp <= 0) return intent;
    const auto target = tick_start.entities.find(player);
    if (target == tick_start.entities.end()) return intent;

    // Strike (or fire one travelling shot) when the ray is clear and the cadence is ready;
    // hold the ray while it is not.
    if (enemy_can_strike(tick_start, actor, player)) {
        if (enemy->second.projectile) {
            intent.fire = enemy->second.cooldown_remaining == 0;
        } else {
            intent.attack = enemy->second.cooldown_remaining == 0;
        }
        return intent;
    }
    if (tick % movement_cadence != 0) return intent;

    const int dx = target->second.position.x - enemy->second.position.x;
    const int dy = target->second.position.y - enemy->second.position.y;
    if (std::abs(dx) >= std::abs(dy)) {
        intent.movement.dx = sign_of(dx);
    } else {
        intent.movement.dy = sign_of(dy);
    }
    return intent;
}

} // namespace dcdc
