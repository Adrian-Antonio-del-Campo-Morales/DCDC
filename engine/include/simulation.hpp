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
// Attack along one cardinal direction. The engine resolves the target from the active weapon:
// melee hits the adjacent tile, ranged hits the first enemy on the ray up to the weapon range.
// A stationary, diagonal or non-matching attack is ignored and does not consume the cooldown.
struct AttackAt { int dx; int dy; };
// Choose one of the player's weapon slots (zero-based). Empty or out-of-range slots are ignored.
struct SelectWeapon { unsigned slot; };
// Leave the floor through its exit. Ignored until that floor's boss has been defeated.
struct AdvanceFloor {};
// Explicitly leave a completed expedition and return to character selection.
struct ReturnToSelection {};

using Command = std::variant<SelectCharacter, SetMovement, AttackAt, SelectWeapon, AdvanceFloor, ReturnToSelection>;

struct FloorView { std::vector<std::string> rows; };
enum class ActorKind { player, enemy };
struct ActorView {
    Id id;
    ActorKind kind;
    std::string definition;
    int x;
    int y;
    int hp;
    // True for the floor boss. The engine owns this, never the client.
    bool boss = false;
};
enum class WeaponKind { melee, ranged };
struct WeaponView {
    unsigned slot = 0;
    std::string definition;
    WeaponKind kind = WeaponKind::melee;
    int damage = 0;
    int range = 0;
    unsigned cooldown_ticks = 0;
};
// selection, running, and the two terminal phases of an expedition.
enum class Phase { selection, running, victory, defeat };

struct GameView {
    Phase phase = Phase::selection;
    Id tick = 0;
    std::optional<Id> run_id, floor_id;
    std::optional<FloorView> floor;
    std::optional<Id> player_id;
    std::vector<std::string> characters;
    std::vector<ActorView> entities;
    // Player loadout and combat availability. Slots follow the player's weapon order.
    std::vector<WeaponView> weapons;
    int active_weapon_slot = -1;
    int player_health = 0;
    unsigned ticks_until_attack = 0;
    // True once the current floor's boss is defeated; the player then chooses when to leave.
    bool exit_available = false;
};

enum class Scenario { fixture, expedition };

struct SimulationConfig {
    std::string content_directory;
    std::uint64_t seed = 1;
    // fixture keeps the first-delivery movement sandbox; expedition runs the two-floor game.
    Scenario scenario = Scenario::fixture;
    // Enemy intent partitions: 1 evaluates inline, 2 and 4 use worker threads.
    unsigned participants = 1;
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
