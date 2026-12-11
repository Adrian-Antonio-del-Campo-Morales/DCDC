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
// Buy one inter-floor shop offer by its stable content ID. Ignored when the shop is closed,
// the offer is not available or already bought, and when the player cannot afford it.
struct BuyOffer { std::string offer; };
// Collect the floor's one loot drop. Ignored unless the player stands on it, the item's
// catalogue character restriction allows this character, and the body slot does not already
// hold that definition. A refused pickup changes neither the drop nor the loadout.
struct PickUpLoot {};
// An inventory, reward or skill decision in the DCDC campaign.
struct CampaignAction { std::string action, id; };
// Use the player character's active ability. Ignored outside a running phase, by a character
// without an ability, and while the ability's independent cooldown is still running.
struct UseAbility {};

using Command = std::variant<SelectCharacter, SetMovement, AttackAt, SelectWeapon, AdvanceFloor,
                             ReturnToSelection, BuyOffer, UseAbility, PickUpLoot, CampaignAction>;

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
// melee is a one-tile cardinal strike, ranged is a cardinal ray stopped by walls, and magic is
// the ranged ray plus one arc link to a nearby second enemy. The wire keeps its closed v2 enum
// (see connection.cpp): a magic weapon publishes "ranged" plus an additive `magic` flag.
enum class WeaponKind { melee, ranged, magic };
struct WeaponView {
    unsigned slot = 0;
    // Run-local stable item identity. The starting weapons take 1 and 2; an item bought later
    // takes the next value. Published additively in v2, never in v1.
    Id item_id = 0;
    std::string definition;
    WeaponKind kind = WeaponKind::melee;
    int damage = 0;
    int range = 0;
    unsigned cooldown_ticks = 0;
    // Every modifier reference ID installed on this item instance, in instance order: the
    // definition's own references first, then the one rolled at purchase, and a repeated
    // reference stays a distinct instance. Empty for a plain weapon. The engine owns the
    // installed instances; no client derives the final damage.
    std::vector<std::string> modifiers;
};
// The single equipped body item. `item_id` is the run-local stable item identity and
// `definition` is its catalogue id. The engine owns its modifier instances.
struct ArmorView {
    Id item_id = 0;
    std::string definition;
    // Presentation tier from the catalogue (`common` or `rare`). Additive: an older payload may
    // omit it and the client then shows no tier; the real engine always publishes it.
    std::string rarity;
};
// The floor's one deterministic loot drop, published until it is collected. It has no run-local
// item identity yet: `armor` carries the identity once the player takes it. `characters` is the
// catalogue restriction (empty means every character), so the browser can state the reason
// without deciding it.
struct LootView {
    std::string definition;
    std::string rarity;
    std::vector<std::string> characters;
    int x = 0;
    int y = 0;
};
// One passive item the run acquired. `item_id` is the run-local stable item identity and
// `definition` is its catalogue id. Only acquired items are listed: a character's innate
// passives remain part of its definition and are not republished here.
struct AcquiredPassiveView {
    Id item_id = 0;
    std::string definition;
};
// One travelling enemy shot. Positions are authoritative tiles; `dx`/`dy` is the fixed cardinal
// direction chosen at fire time. `telegraph_ticks` is the visible wind-up before the first move,
// and `lifetime_ticks` is the finite number of moves left. Additive v2 publication: v1 never
// publishes it and an older v2 baseline treats a missing list as no shots.
struct ProjectileView {
    Id id = 0;
    Id owner = 0;
    int x = 0;
    int y = 0;
    int dx = 0;
    int dy = 0;
    unsigned telegraph_ticks = 0;
    unsigned lifetime_ticks = 0;
};
// The player character's active ability: catalogue values plus its own cadence. Empty for a
// character without one. The engine owns the cooldown; no client prices or ranges it.
struct AbilityView {
    std::string definition;
    int damage = 0;
    int radius = 0;
    unsigned cooldown_ticks = 0;
};
// One inter-floor shop offer: its stable content ID and its price in coins.
struct ShopOfferView {
    std::string id;
    unsigned price;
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
    // Active character ability and the ticks left before it may be used again. Additive: v1
    // never publishes them and an older v2 reader treats a missing field as no ability / 0.
    std::optional<AbilityView> ability;
    unsigned ticks_until_ability = 0;
    // True once the current floor's boss is defeated; the player then chooses when to leave.
    bool exit_available = false;
    // Equipped body item, empty while the run is unarmored. Additive: v1 never publishes it
    // and an older v2 reader treats a missing field as no armor.
    std::optional<ArmorView> armor;
    // Floor's uncollected loot drop, absent when there is none. A snapshot omits it while none
    // exists; a delta publishes an explicit null when the drop is collected.
    std::optional<LootView> loot;
    // Passive items acquired during the run, in acquisition order. Additive: v1 never publishes
    // it and an older v2 reader treats a missing field as an empty list.
    std::vector<AcquiredPassiveView> acquired_passives;
    // Live travelling shots in ascending ID order. A snapshot omits the field while none exist;
    // a delta publishes the complete list when it changed and an empty array when the last shot
    // left. The client draws only these authoritative positions.
    std::vector<ProjectileView> projectiles;
    // Profile-wide identity of this run's rewards, empty when no profile is configured.
    // It is not part of the wire contract; the host never sends it.
    std::string run_key;
    // Coins earned in this run: awarded on enemy defeat, carried between floors and spent in
    // the inter-floor shop. Zero in selection and at the start of every run.
    unsigned coins = 0;
    // Shop offers available right now, in a fixed order. Empty outside the shop window.
    std::vector<ShopOfferView> shop_offers;
    // Serialized optional campaign view, omitted from ordinary expedition publications.
    std::string campaign_view;
};

enum class Scenario { fixture, expedition };

struct SimulationConfig {
    std::string content_directory;
    std::uint64_t seed = 1;
    // fixture keeps the first-delivery movement sandbox; expedition runs the full game.
    Scenario scenario = Scenario::fixture;
    // Expedition length in floors, 2..5 inclusive and 2 by default, matching
    // run.hpp's kExpeditionFloors. The final floor's boss ends the run in victory.
    unsigned floors = 2;
    // Enemy intent partitions: 1 evaluates inline, 2 and 4 use worker threads.
    unsigned participants = 1;
    // Permanent progression database. Empty keeps runs free of permanent progression and
    // deterministic; the fixture scenario never opens it, and an expedition opens it only when
    // set. See metaprogression.hpp for the ledger itself.
    std::string profile_path;
    bool campaign_enabled = false;
    std::string campaign_arena;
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
