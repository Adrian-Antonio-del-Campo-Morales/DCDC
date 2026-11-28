#include "enemies.hpp"

#include <cstdlib>

namespace dcdc {
namespace {

int sign_of(int value) { return (value > 0) - (value < 0); }

} // namespace

EnemyIntent decide_enemy(const World& tick_start, Id actor, Id player, Id tick) {
    EnemyIntent intent;
    intent.actor = actor;

    const auto enemy = tick_start.entities.find(actor);
    if (enemy == tick_start.entities.end() || enemy->second.hp <= 0) return intent;
    const auto target = tick_start.entities.find(player);
    if (target == tick_start.entities.end()) return intent;

    if (tile_distance(target->second.position, enemy->second.position) <= enemy->second.attack_range &&
        enemy->second.cooldown_remaining == 0) {
        intent.attack = true;
        return intent;
    }
    if (tick % kEnemyMovementCadence != 0) return intent;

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
