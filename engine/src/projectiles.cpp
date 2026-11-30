#include "projectiles.hpp"

namespace dcdc {

ProjectileStep advance_projectile(const World& world, Projectile& projectile, Id target) {
    ProjectileStep step;
    // Telegraph first: the shot is already visible on the shooter's tile but has not moved.
    if (projectile.telegraph_ticks > 0) {
        --projectile.telegraph_ticks;
        return step;
    }
    if (projectile.lifetime_ticks == 0) {
        step.remove = true;
        return step;
    }

    projectile.position.x += projectile.dx;
    projectile.position.y += projectile.dy;
    if (projectile.lifetime_ticks > 0) --projectile.lifetime_ticks;

    // A wall (or the floor edge) consumes the shot before any target behind it.
    if (is_solid(world.floor.grid, projectile.position)) {
        step.remove = true;
        return step;
    }

    const auto victim = world.entities.find(target);
    if (victim != world.entities.end() && victim->second.hp > 0 &&
        same_tile(victim->second.position, projectile.position)) {
        step.remove = true;
        step.hit = true;
        step.target = target;
        return step;
    }

    // The last allowed move leaves the world without a hit.
    if (projectile.lifetime_ticks == 0) step.remove = true;
    return step;
}

} // namespace dcdc
