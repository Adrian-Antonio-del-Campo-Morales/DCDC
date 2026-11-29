#pragma once
#include "dungeon.hpp"
#include "run.hpp"
#include "simulation.hpp"

#include <memory>
#include <vector>

namespace dcdc {
// Internal test support: build an expedition simulation whose floors are supplied verbatim,
// so combat, exit and transition rules can be checked in a small controlled arena. This is
// not part of the host-facing boundary and must not be used by production code.
std::unique_ptr<Simulation> make_arena_simulation(const SimulationConfig& config, std::vector<Floor> floors);

// Internal test support: read-only observation of one committed tick. The published GameView
// deliberately omits enemy cooldowns, installed effect instances, allocation counters, purchases
// and the private input state, so a full replay comparison needs this seam instead. It is not on
// the Simulation interface, is never virtual and never written; production and host code cannot
// reach it. The run pointer is valid only between steps, while the simulation owns that run.
struct TestPendingAttack {
    int dx = 0;
    int dy = 0;
    int slot = -1;
};
struct TestInputState {
    bool has_held = false;
    int held_dx = 0;
    int held_dy = 0;
    std::vector<TestPendingAttack> pending_attacks;
    bool request_exit = false;
    bool ability_requested = false;
};
struct TestLiveState {
    Phase phase = Phase::selection;
    Id tick = 0;
    const Run* run = nullptr; // null while selecting and after a run is left
    TestInputState input;
    // Size of the pending permanent-reward queue. Empty without a profile, still compared so a
    // queue that ever became non-empty would show up as a replay difference.
    std::size_t pending_rewards = 0;
    // Cheap simulation counters the public view does not publish: the next run identity, the
    // cached flat passive bonus applied to weapon hits, and the selectable character list.
    Id next_run_id = 0;
    int passive_damage_bonus = 0;
    std::vector<std::string> characters;
};
TestLiveState live_state(const Simulation& simulation);
} // namespace dcdc
