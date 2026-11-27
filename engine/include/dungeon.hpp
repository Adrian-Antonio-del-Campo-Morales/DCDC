#pragma once
#include "simulation.hpp"

namespace dcdc {
// Tile coordinates use the floor grid's top-left corner as their origin.
struct Tile { int x; int y; };
struct Spawn { std::string definition; Tile tile; };
// Accepted geometry and spawn points, including rooms that must remain reachable.
struct Floor { FloorView grid; Tile entry; Tile boss; std::vector<Tile> mandatory; std::vector<Spawn> spawns; };
// Construct the exact floor from the first-slice integration contract.
Floor make_fixture_floor();
// Generate a connected floor using deterministic attempts and a bounded fallback.
Floor generate_floor(std::uint64_t seed, unsigned difficulty);
// Check reachability on the final grid with player clearance rules.
bool is_playable(const Floor& floor);
} // namespace dcdc
