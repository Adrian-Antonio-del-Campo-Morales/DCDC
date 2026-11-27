#pragma once

// Native boundary between the authoritative game and the local host.
// The simulation owner calls all methods on one thread. Returned views own their data.
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace dcdc {

using Id = std::uint64_t;
struct SelectCharacter { std::string definition; };
struct SetMovement { int dx; int dy; };
using Command = std::variant<SelectCharacter, SetMovement>;

struct FloorView { std::vector<std::string> rows; };
enum class ActorKind { player, enemy };
struct ActorView {
    Id id;
    ActorKind kind;
    std::string definition;
    int x;
    int y;
    int hp;
};
enum class Phase { selection, running };

struct GameView {
    Phase phase = Phase::selection;
    Id tick = 0;
    std::optional<Id> run_id, floor_id;
    std::optional<FloorView> floor;
    std::optional<Id> player_id;
    std::vector<std::string> characters;
    std::vector<ActorView> entities;
};

struct SimulationConfig {
    std::string content_directory;
    std::uint64_t seed = 1;
};

class Simulation {
public:
    virtual ~Simulation() = default;
    // Consume this ordered batch and advance exactly one fixed tick.
    virtual void step(const std::vector<Command>& commands) = 0;
    // Drop held controls on disconnect without advancing the clock.
    virtual void clear_input() = 0;
    // Return a detached snapshot of the last committed tick.
    virtual GameView view() const = 0;
};

// Load and validate the catalogue here. Throw std::runtime_error with context on failure.
std::unique_ptr<Simulation> make_simulation(const SimulationConfig& config);

} // namespace dcdc
