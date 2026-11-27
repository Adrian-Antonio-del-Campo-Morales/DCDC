#pragma once
#include "dungeon.hpp"
#include "simulation.hpp"

#include <memory>
#include <vector>

namespace dcdc {
// Internal test support: build an expedition simulation whose floors are supplied verbatim,
// so combat, exit and transition rules can be checked in a small controlled arena. This is
// not part of the host-facing boundary and must not be used by production code.
std::unique_ptr<Simulation> make_arena_simulation(const SimulationConfig& config, std::vector<Floor> floors);
} // namespace dcdc
