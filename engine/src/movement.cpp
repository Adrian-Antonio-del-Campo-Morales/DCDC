#include "movement.hpp"

#include "dungeon.hpp"

namespace dcdc {

bool is_cardinal_step(int dx, int dy) {
    if ((dx == 0) == (dy == 0)) return false;
    return dx >= -1 && dx <= 1 && dy >= -1 && dy <= 1;
}

bool can_enter(const FloorView& floor, const std::vector<ActorView>& actors,
               const ActorView& mover, SetMovement direction) {
    // Stationary or exactly one cardinal tile; anything else is not a movement request.
    const bool stationary = direction.dx == 0 && direction.dy == 0;
    if (!stationary && !is_cardinal_step(direction.dx, direction.dy)) return false;

    const int target_x = mover.x + direction.dx;
    const int target_y = mover.y + direction.dy;
    if (is_solid(floor, Tile{target_x, target_y})) return false;

    for (const ActorView& actor : actors) {
        if (actor.id == mover.id) continue;
        if (actor.hp <= 0) continue;
        if (actor.x == target_x && actor.y == target_y) return false;
    }
    return true;
}

} // namespace dcdc
