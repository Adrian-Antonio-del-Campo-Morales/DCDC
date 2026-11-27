#pragma once
#include "world.hpp"
#include "equipment.hpp"

namespace dcdc {
// Active run owns floor-local state and the player build carried between floors.
struct Run { Id id, floor_id, player_id, next_entity_id; std::uint64_t seed; World world; Loadout loadout; };
// Start the chosen character at the entry and instantiate the floor's spawn list.
Run start_run(Id id, std::uint64_t seed, const ActorDefinition& character,
              const Catalogue& catalogue, Floor floor);
// Install the next validated floor and retain player health, build, and ID allocation.
void advance_floor(Run& run, const Catalogue& catalogue, Floor next);
// Copy the committed run into a browser-visible view for the specified tick.
GameView describe_run(const Run& run, Id tick, const std::vector<std::string>& characters);
} // namespace dcdc
