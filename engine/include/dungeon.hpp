#pragma once
#include "simulation.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace dcdc {
// Tile coordinates use the floor grid's top-left corner as their origin.
struct Tile { int x; int y; };
// True when both coordinates match.
constexpr bool same_tile(Tile a, Tile b) { return a.x == b.x && a.y == b.y; }
// Manhattan distance in tiles.
constexpr int tile_distance(Tile a, Tile b) {
    const int dx = a.x - b.x;
    const int dy = a.y - b.y;
    return (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
}
// True for walls and for tiles outside the grid, including ragged row ends.
bool is_solid(const FloorView& grid, Tile tile);
// A spawn point for one actor. The boss flag marks the single floor boss.
struct Spawn { std::string definition; Tile tile; bool boss = false; };
// Accepted geometry and spawn points, including rooms that must remain reachable.
struct Floor { FloorView grid; Tile entry; Tile boss; std::vector<Tile> mandatory; std::vector<Spawn> spawns; };
// Attempt policy for generate_floor: up to 16 layouts, then the connected fallback.
constexpr unsigned kFloorAttempts = 16;
// Where an accepted floor came from.
enum class FloorSource { generated, fallback };
// A floor plus the attempt outcome the architecture asks the generation suite to record.
// Floor carries no such field, so the result is reported alongside it.
struct FloorGeneration { Floor floor; unsigned attempts; FloorSource source; };
// Construct the exact floor from the first-slice integration contract. It has no boss: the
// fixture scenario stays a movement sandbox.
Floor make_fixture_floor();
// Generate a connected floor using deterministic attempts and a bounded fallback.
Floor generate_floor(std::uint64_t seed, unsigned difficulty);
// Same generation with the attempt outcome exposed. Production uses kFloorAttempts; a smaller
// budget exists so tests can exercise the fallback path.
FloorGeneration generate_floor_with_report(std::uint64_t seed, unsigned difficulty,
                                           unsigned max_attempts = kFloorAttempts);
// Check every spawn stands on its own free tile: inside the grid, walkable, unique, and off
// the entry, the boss and every mandatory tile.
bool spawns_are_valid(const Floor& floor);
// Check the player can reach the boss and every mandatory tile from the entry while every
// spawn blocks its tile simultaneously. Geometry alone is not enough: a stationary enemy on
// the only approach would otherwise publish an unreachable destination.
bool is_playable(const Floor& floor);
} // namespace dcdc
