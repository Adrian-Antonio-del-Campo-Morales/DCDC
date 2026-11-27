#pragma once
#include "world.hpp"
#include "equipment.hpp"

namespace dcdc {
// An expedition spans this many floors; clearing the last boss wins the run.
inline constexpr Id kExpeditionFloors = 2;
// Active run owns floor-local state and the player build carried between floors.
struct Run {
    Id id, floor_id, player_id, next_entity_id;
    std::uint64_t seed;
    World world;
    Loadout loadout;
    // Ticks until the player may attack again. Owned by the run so it survives publication.
    unsigned player_attack_cooldown = 0;
    // Set when this floor's boss is defeated; the player decides when to use the exit.
    bool floor_cleared = false;
};
// True once this floor's boss is defeated and a further floor exists.
inline bool exit_unlocked(const Run& run) {
    return run.floor_cleared && run.floor_id < kExpeditionFloors;
}
// Start the chosen character at the entry and instantiate the floor's spawn list.
Run start_run(Id id, std::uint64_t seed, const ActorDefinition& character,
              const Catalogue& catalogue, Floor floor);
// Install the next validated floor and retain player health, build, and ID allocation.
void advance_floor(Run& run, const Catalogue& catalogue, Floor next);
// Copy the committed run into a browser-visible view for the specified tick.
GameView describe_run(const Run& run, const Catalogue& catalogue, Id tick,
                      const std::vector<std::string>& characters, Phase phase);
} // namespace dcdc
