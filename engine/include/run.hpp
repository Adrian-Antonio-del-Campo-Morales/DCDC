#pragma once
#include "world.hpp"
#include "equipment.hpp"
#include "campaign.hpp"

namespace dcdc {
// An expedition spans this many floors by default; clearing the last boss wins the run.
inline constexpr Id kExpeditionFloors = 2;
// The floor count is a bounded run setting: a shorter run would have no transition and a
// longer one would need catalogue floors the game does not define.
inline constexpr Id kMinimumFloors = 2;
inline constexpr Id kMaximumFloors = 5;
// Reject a floor count outside the supported range, naming the field and the value.
void validate_floor_count(Id floors);
// The five-floor expedition carries one extra final encounter: when its last floor's boss
// falls, a distinct final boss enters that same floor. Shorter expeditions have none, so their
// configured final boss still wins the run directly.
inline constexpr Id kFinalEncounterFloor = 5;
// The floor's one loot drop. It is placed deterministically when the run starts and has no
// item identity until the player collects it, so publishing it allocates nothing.
struct LootDrop {
    std::string definition;
    std::string rarity;
    std::vector<std::string> characters;
    Tile tile;
};
// Active run owns floor-local state and the player build carried between floors.
struct Run {
    Id id, floor_id, player_id, next_entity_id;
    // Floors in this expedition. The last floor's boss ends the run, so it has no exit.
    Id floor_count = kExpeditionFloors;
    std::uint64_t seed;
    World world;
    std::optional<CampaignProgress> campaign;
    Loadout loadout;
    // Ticks until the player may attack again. Owned by the run so it survives publication.
    unsigned player_attack_cooldown = 0;
    // Ticks until the character's active ability may be used again. Independent of the weapon
    // cadence and reset by a floor transition and by a new run, like the attack cadence.
    unsigned player_ability_cooldown = 0;
    // Set when this floor's boss is defeated; the player decides when to use the exit.
    bool floor_cleared = false;
    // The one drop placed on the first floor, cleared when the player advances. A run without
    // the shipped loot armour in its catalogue has none, so controlled catalogues are unchanged.
    std::optional<LootDrop> loot;
    // Run-local entity ID of the five-floor expedition's final boss once it has entered the
    // last floor, zero before that. It marks that encounter's own boss, so victory stays gated
    // on its death while the floor boss before it only summons it.
    Id final_boss_id = 0;
    // Profile-wide identity used by reward grant keys; empty when no profile is configured.
    std::string reward_key;
    // Coins earned in this run. They carry across floors and reset when a new run starts.
    unsigned coins = 0;
    // Extra damage added to every player weapon hit for the rest of the run ("sharpen").
    int weapon_damage_bonus = 0;
    // Offers already bought in this run's shop, in purchase order. Each offer is bought at
    // most once per shop, and the shop record is cleared when its window closes.
    std::vector<std::string> purchased_offers;
    // Weapons bought in this run's shops, in purchase order. One run-scoped ledger is shared by
    // both weapon offers and is NEVER cleared by a floor transition, so a bought weapon cannot
    // be re-bought after it was replaced and no purchase can reroll. A new run starts empty.
    std::vector<std::string> purchased_weapons;
    // Monotonic run-local counter for installed effect instances. It survives floor changes,
    // so an instance ID identifies one installed definition for the whole run and is never
    // reused. Hitting never allocates.
    Id next_effect_id = 1;
    // Monotonic run-local counter for item identities. The starting weapons take the first
    // slots, so a body item equipped later has a stable identity above every starting item.
    Id next_item_id = 1;
    // Modifier instances installed from the character's passives when the run started. They
    // are retained across floors and apply to every player weapon hit.
    std::vector<ModifierInstance> passive_modifiers;
};
// True once this floor's boss is defeated and a further floor exists. The final floor of a
// configured run never opens an exit, because its boss ends the run in victory.
inline bool exit_unlocked(const Run& run) {
    return run.floor_cleared && run.floor_id < run.floor_count;
}
// Coins awarded for one defeat: an ordinary enemy is worth 2, a boss 5.
inline constexpr unsigned kEnemyCoins = 2;
inline constexpr unsigned kBossCoins = 5;
// The inter-floor shop sells these fixed offers at these fixed prices.
// The one shipped loot drop: a rare body item restricted to the wanderer. It is not a shop
// offer; the floor places it and the player collects it with the pickUpLoot command.
inline constexpr const char* kLootArmor = "duelist_coat";
inline constexpr std::uint64_t kLootDropTag = 0x44524F50ULL; // "DROP", the placement draw
inline constexpr const char* kOfferBandage = "bandage";
inline constexpr const char* kOfferSharpen = "sharpen";
inline constexpr const char* kOfferHitEcho = "hit_echo";
// The one body armor offer. Its id is the catalogue definition it equips, so the generic
// buyOffer command needs no armor-specific command or inventory.
inline constexpr const char* kOfferSpikedVest = "spiked_vest";
// The one weapon offer. Its id is the catalogue weapon it buys into the active slot; the same
// generic buyOffer command consumes one entry of the weapon's roll_pool.
inline constexpr const char* kOfferAshenEdge = "ashen_edge";
// The one passive offer. Its id is the catalogue passive it adds to the run; the passive is
// appended once and never replaced, so no separate purchase ledger is needed.
inline constexpr const char* kOfferFocusingLens = "focusing_lens";
// The magic weapon offer. It is sold into the same ACTIVE slot with no roll: the catalogue
// definition carries no roll_pool, so the purchase installs its own modifiers only.
inline constexpr const char* kOfferEmberStaff = "ember_staff";
inline constexpr unsigned kBandagePrice = 4;
inline constexpr unsigned kSharpenPrice = 5;
inline constexpr unsigned kHitEchoPrice = 5;
inline constexpr unsigned kSpikedVestPrice = 6;
inline constexpr unsigned kAshenEdgePrice = 6;
inline constexpr unsigned kFocusingLensPrice = 6;
inline constexpr unsigned kEmberStaffPrice = 6;
inline constexpr int kBandageHeal = 3;
inline constexpr int kSharpenDamageBonus = 1;
// The shop is open exactly while the exit is: the window after the first boss falls.
inline bool shop_open(const Run& run) { return exit_unlocked(run); }
// Award the coins for one defeated entity. The caller awards each defeat exactly once, as the
// defeated entity leaves the world.
void award_defeat_coins(Run& run, bool boss);
// Place the floor's one seeded drop on a reachable free tile other than the entry and boss tile.
// A catalogue without the shipped loot armour, or a floor with no such tile, places nothing.
void place_loot(Run& run, const Catalogue& catalogue);
// Collect the drop when the live player stands on it. Return false, leaving both the drop and the
// loadout untouched, when there is nothing to collect, the character is not allowed to wear it,
// or the body slot already holds that definition. A success allocates one run-local item ID,
// installs the catalogue modifiers once (owned by that item) and equips or replaces the body item.
bool collect_loot(Run& run, const Catalogue& catalogue);
// Append the offers available right now. "bandage" is offered while the player is missing
// health, "sharpen" until bought in this window, and "hit_echo" until the run owns one. The
// list reflects availability only: affordability never hides an offer; a bought offer is gone.
void describe_shop(const Run& run, const Catalogue& catalogue, std::vector<ShopOfferView>& offers);
// Resolve one purchase against the current window and balance. Return true only when the
// purchase was accepted; an invalid, unavailable or unaffordable offer changes nothing.
bool buy_offer(Run& run, const Catalogue& catalogue, const std::string& offer);
// Start the chosen character at the entry and instantiate the floor's spawn list. The run keeps
// the configured floor count, which decides when a boss defeat advances and when it wins.
Run start_run(Id id, std::uint64_t seed, const ActorDefinition& character,
              const Catalogue& catalogue, Floor floor, Id floors = kExpeditionFloors);
// Install the next validated floor and retain player health, build, and ID allocation.
void advance_floor(Run& run, const Catalogue& catalogue, Floor next);
// Summon the five-floor expedition's final boss on the current floor. It arrives at the
// floor's own boss tile when that tile is free, otherwise at the farthest free tile reachable
// from the player with a row-major tie-break, so the location is reachable and deterministic.
// Return false when the catalogue does not define the actor or nothing can be placed; the
// caller then keeps the previous rule and ends the run on the floor boss.
bool spawn_final_boss(Run& run, const Catalogue& catalogue);
// Copy the committed run into a browser-visible view for the specified tick.
GameView describe_run(const Run& run, const Catalogue& catalogue, Id tick,
                      const std::vector<std::string>& characters, Phase phase);
} // namespace dcdc
