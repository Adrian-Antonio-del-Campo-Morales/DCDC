#include "effects.hpp"
#include "run.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace dcdc {
namespace {

// The distinct final boss the five-floor expedition summons when its floor boss falls. It is
// an ordinary catalogue enemy with its own definition, so activation stays content data and a
// browser can tell it apart by `definition` without a new wire field.
constexpr char kFinalBossEnemy[] = "warden_ascendant";

std::string describe_tile(Tile tile) {
    return "(" + std::to_string(tile.x) + ", " + std::to_string(tile.y) + ")";
}

void validate_floor(const Floor& floor, const char* caller) {
    if (floor.grid.rows.empty()) {
        throw std::runtime_error(std::string(caller) + ": the floor has no grid rows");
    }
    if (is_solid(floor.grid, floor.entry)) {
        throw std::runtime_error(std::string(caller) + ": the floor entry " + describe_tile(floor.entry) + " is not walkable");
    }
    if (is_solid(floor.grid, floor.boss)) {
        throw std::runtime_error(std::string(caller) + ": the floor boss tile " + describe_tile(floor.boss) + " is not walkable");
    }
    unsigned bosses = 0;
    for (const Spawn& spawn : floor.spawns) {
        if (is_solid(floor.grid, spawn.tile)) {
            throw std::runtime_error(std::string(caller) + ": spawn '" + spawn.definition + "' at " +
                                     describe_tile(spawn.tile) + " is not walkable");
        }
        if (spawn.boss) ++bosses;
    }
    if (bosses > 1) {
        throw std::runtime_error(std::string(caller) + ": a floor can define at most one boss spawn");
    }
}

const ActorDefinition& require_definition(const Catalogue& catalogue, const std::string& id) {
    const auto found = catalogue.actors.find(id);
    if (found == catalogue.actors.end()) {
        throw std::runtime_error("run: floor spawn references unknown definition '" + id + "'");
    }
    return found->second;
}

// Instantiate the floor's spawn list in declared order, allocating IDs monotonically.
void add_spawns(World& world, const Catalogue& catalogue, Id& next_entity_id,
                Id& next_effect_id) {
    for (const Spawn& spawn : world.floor.spawns) {
        const ActorDefinition& definition = require_definition(catalogue, spawn.definition);
        if (definition.kind != ActorKind::enemy) {
            throw std::runtime_error("run: floor spawn '" + spawn.definition + "' is not an enemy definition");
        }
        // Earlier spawns are already in the map, so this also rejects two spawns on one tile.
        for (const auto& entry : world.entities) {
            if (same_tile(entry.second.position, spawn.tile)) {
                throw std::runtime_error("run: spawn '" + spawn.definition + "' at " + describe_tile(spawn.tile) +
                                         " overlaps another actor");
            }
        }
        Entity entity = spawn_entity(next_entity_id++, definition, spawn.tile);
        entity.boss = spawn.boss;
        // Effect instances are installed once per spawn from the actor definition, so a hit
        // never allocates and every replay installs the same instance IDs.
        install_triggers(catalogue, entity.id, definition.triggers, next_effect_id,
                         entity.triggers);
        install_modifiers(catalogue, entity.id, definition.modifiers, next_effect_id,
                          entity.modifiers);
        world.entities.emplace(entity.id, entity);
    }
}

// The player's live entity and its starting maximum health. False when the run has no player
// or the catalogue no longer defines its character; the shop then has nothing to offer.
bool player_vitals(const Run& run, const Catalogue& catalogue, const Entity** player,
                   int* maximum_hp) {
    const auto found = run.world.entities.find(run.player_id);
    if (found == run.world.entities.end()) return false;
    const auto definition = catalogue.actors.find(found->second.definition);
    if (definition == catalogue.actors.end()) return false;
    *player = &found->second;
    *maximum_hp = definition->second.initial_hp;
    return true;
}

// The active ability of the run's player character, or nullptr when the character declares none
// or the catalogue no longer defines it. One ability per character; there is no ability slot.
const AbilityDefinition* player_ability(const Run& run, const Catalogue& catalogue) {
    const auto player = run.world.entities.find(run.player_id);
    if (player == run.world.entities.end()) return nullptr;
    const auto character = catalogue.actors.find(player->second.definition);
    if (character == catalogue.actors.end() || character->second.ability.empty()) return nullptr;
    return find_ability(catalogue, character->second.ability);
}

bool bought_offer(const Run& run, const std::string& offer) {
    return std::find(run.purchased_offers.begin(), run.purchased_offers.end(), offer) !=
           run.purchased_offers.end();
}

// The run-scoped weapon ledger, shared by every weapon offer. Unlike purchased_offers it is not
// cleared by a floor transition: it is the authority that refuses a rebuy after the item was
// replaced and that keeps the rolled weapon from rerolling.
bool bought_weapon(const Run& run, const std::string& definition) {
    return std::find(run.purchased_weapons.begin(), run.purchased_weapons.end(), definition) !=
           run.purchased_weapons.end();
}

// True when the live player already owns a trigger of this definition. The installed instance,
// not a parallel purchase flag, is the authority for an offer that may be bought once per run.
bool player_has_trigger(const Run& run, const std::string& definition) {
    const auto player = run.world.entities.find(run.player_id);
    if (player == run.world.entities.end()) return false;
    return std::any_of(player->second.triggers.begin(), player->second.triggers.end(),
                       [&definition](const TriggerInstance& trigger) {
                           return trigger.definition == definition;
                       });
}

// Deterministic arrival tile for the final boss. The floor's own boss tile is the preferred
// choice: generation reserves it as a mandatory, validated-reachable tile and keeps spawns off
// it. The fallback runs only when the player or another survivor stands there, and then takes
// the farthest tile the player can still walk to with a row-major tie-break.
std::optional<Tile> final_boss_tile(const World& world, Tile origin) {
    auto occupied = [&world](Tile tile) {
        for (const auto& entry : world.entities) {
            if (entry.second.hp > 0 && same_tile(entry.second.position, tile)) return true;
        }
        return false;
    };
    auto free_tile = [&world, &occupied](Tile tile) {
        return !is_solid(world.floor.grid, tile) && !occupied(tile);
    };

    if (free_tile(world.floor.boss)) return world.floor.boss;

    int width = 0;
    for (const std::string& row : world.floor.grid.rows) {
        width = std::max(width, static_cast<int>(row.size()));
    }
    const int height = static_cast<int>(world.floor.grid.rows.size());
    if (width <= 0 || height <= 0) return std::nullopt;

    auto index_of = [width](Tile tile) {
        return static_cast<std::size_t>(tile.y) * static_cast<std::size_t>(width) +
               static_cast<std::size_t>(tile.x);
    };
    std::vector<char> reached(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
    std::vector<Tile> pending;
    if (origin.x >= 0 && origin.y >= 0 && origin.x < width && origin.y < height &&
        !is_solid(world.floor.grid, origin)) {
        reached[index_of(origin)] = 1;
        pending.push_back(origin);
    }
    while (!pending.empty()) {
        const Tile current = pending.back();
        pending.pop_back();
        const Tile neighbours[4] = {Tile{current.x + 1, current.y}, Tile{current.x - 1, current.y},
                                    Tile{current.x, current.y + 1}, Tile{current.x, current.y - 1}};
        for (const Tile& next : neighbours) {
            if (next.x < 0 || next.y < 0 || next.x >= width || next.y >= height) continue;
            if (is_solid(world.floor.grid, next)) continue;
            if (reached[index_of(next)] != 0) continue;
            reached[index_of(next)] = 1;
            pending.push_back(next);
        }
    }

    std::optional<Tile> farthest;
    int best_distance = -1;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const Tile tile{x, y};
            if (reached[index_of(tile)] == 0) continue;
            if (!free_tile(tile)) continue;
            const int distance = tile_distance(origin, tile);
            if (distance > best_distance) {
                best_distance = distance;
                farthest = tile;
            }
        }
    }
    return farthest;
}

bool character_may_wear(const ArmorDefinition& armor, const std::string& character) {
    return armor.characters.empty() ||
           std::find(armor.characters.begin(), armor.characters.end(), character) !=
               armor.characters.end();
}

// Reachable, unoccupied tiles other than the entry and the boss tile, in row-major order so a
// seeded index is reproducible. Actors are ignored: a tile under an enemy becomes reachable once
// that enemy is killed, and the drop never shares a tile with a spawn because spawns are placed
// before the candidates are collected.
std::vector<Tile> loot_candidates(const World& world) {
    std::vector<Tile> candidates;
    const int height = static_cast<int>(world.floor.grid.rows.size());
    int width = 0;
    for (const std::string& row : world.floor.grid.rows) {
        width = std::max(width, static_cast<int>(row.size()));
    }
    if (width <= 0 || height <= 0) return candidates;

    auto index_of = [width](Tile tile) {
        return static_cast<std::size_t>(tile.y) * static_cast<std::size_t>(width) +
               static_cast<std::size_t>(tile.x);
    };
    std::vector<char> reached(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0);
    std::vector<Tile> pending;
    if (!is_solid(world.floor.grid, world.floor.entry)) {
        reached[index_of(world.floor.entry)] = 1;
        pending.push_back(world.floor.entry);
    }
    while (!pending.empty()) {
        const Tile current = pending.back();
        pending.pop_back();
        const Tile neighbours[4] = {Tile{current.x + 1, current.y}, Tile{current.x - 1, current.y},
                                    Tile{current.x, current.y + 1}, Tile{current.x, current.y - 1}};
        for (const Tile& next : neighbours) {
            if (next.x < 0 || next.y < 0 || next.x >= width || next.y >= height) continue;
            if (is_solid(world.floor.grid, next)) continue;
            if (reached[index_of(next)] != 0) continue;
            reached[index_of(next)] = 1;
            pending.push_back(next);
        }
    }

    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const Tile tile{x, y};
            if (reached[index_of(tile)] == 0) continue;
            if (same_tile(tile, world.floor.entry) || same_tile(tile, world.floor.boss)) continue;
            bool occupied = false;
            for (const auto& entry : world.entities) {
                if (same_tile(entry.second.position, tile)) {
                    occupied = true;
                    break;
                }
            }
            if (occupied) continue;
            candidates.push_back(tile);
        }
    }
    return candidates;
}

// Install the character's starting weapons once. A weapon's modifier instances keep their
// run-local instance IDs, so switching slots only changes which instances apply to a hit.
void initialize_loadout(Run& run, const ActorDefinition& character, const Catalogue& catalogue) {
    run.loadout.active_slot = 0;
    for (std::size_t index = 0; index < character.weapons.size() && index < run.loadout.weapons.size(); ++index) {
        Item item;
        item.id = run.next_item_id++;
        item.definition = character.weapons[index];
        if (const WeaponDefinition* weapon = find_weapon(catalogue, item.definition)) {
            item.modifiers = weapon->modifiers;
            install_modifiers(catalogue, item.id, item.modifiers, run.next_effect_id,
                              item.modifier_instances);
        }
        run.loadout.weapons[index] = item;
    }
}

// Buy one catalogue weapon into the ACTIVE slot, shared by both weapon offers. A definition
// with a roll pool rolls exactly one entry from the run seed and the allocated item ID; one
// without keeps its own modifier references and never rolls. Every rejection happens before an
// item or effect ID is allocated.
bool buy_weapon(Run& run, const Catalogue& catalogue, const std::string& definition) {
    const WeaponDefinition* weapon = find_weapon(catalogue, definition);
    const unsigned slot = run.loadout.active_slot;
    if (weapon == nullptr) return false;
    if (run.world.entities.find(run.player_id) == run.world.entities.end()) return false;
    if (weapon_at(run.loadout, slot) == nullptr) return false;

    Item item;
    item.id = run.next_item_id;
    item.definition = weapon->id;
    // The definition's own modifiers are kept and the chosen roll is appended, so a weapon that
    // declares both fields instantiates the same build however it is acquired. Repeated
    // references stay independent instances: base and roll may name the same modifier.
    item.modifiers = weapon->modifiers;
    if (!weapon->roll_pool.empty()) {
        const std::size_t rolled =
            roll_modifier_index(run.seed, item.id, weapon->roll_pool.size());
        item.modifiers.push_back(weapon->roll_pool[rolled]);
    }
    const Id item_id = item.id;
    // Replacing the slot drops the previous weapon with its installed instances; the new item
    // installs the combined list once, owned by the item ID.
    if (!replace_weapon(run.loadout, slot, std::move(item))) return false;
    Item& installed = *run.loadout.weapons[slot];
    install_modifiers(catalogue, item_id, installed.modifiers, run.next_effect_id,
                      installed.modifier_instances);
    ++run.next_item_id;
    return true;
}

} // namespace

void validate_floor_count(Id floors) {
    if (floors >= kMinimumFloors && floors <= kMaximumFloors) return;
    throw std::runtime_error("floors: expected a count between " + std::to_string(kMinimumFloors) +
                             " and " + std::to_string(kMaximumFloors) + ", got " +
                             std::to_string(floors));
}

Run start_run(Id id, std::uint64_t seed, const ActorDefinition& character,
              const Catalogue& catalogue, Floor floor, Id floors) {
    if (character.kind != ActorKind::player) {
        throw std::runtime_error("run: character '" + character.id + "' is not a player definition");
    }
    validate_floor_count(floors);
    validate_floor(floor, "run");

    Run run{};
    run.id = id;
    run.floor_count = floors;
    run.floor_id = 1;
    run.seed = seed;
    run.world.floor = std::move(floor);
    run.next_entity_id = 1;
    run.player_id = run.next_entity_id++;

    Entity player = spawn_entity(run.player_id, character, run.world.floor.entry);
    // The player's own effect instances are installed once and are carried across floors.
    install_triggers(catalogue, player.id, character.triggers, run.next_effect_id,
                     player.triggers);
    install_modifiers(catalogue, player.id, character.modifiers, run.next_effect_id,
                      player.modifiers);
    run.world.entities.emplace(player.id, player);

    initialize_loadout(run, character, catalogue);
    // Passive modifier instances belong to the run: they survive a floor change and are not
    // tied to a weapon slot.
    for (const std::string& passive_id : character.passives) {
        const auto passive = catalogue.passives.find(passive_id);
        if (passive == catalogue.passives.end()) continue;
        install_modifiers(catalogue, run.player_id, passive->second.modifiers, run.next_effect_id,
                          run.passive_modifiers);
    }
    add_spawns(run.world, catalogue, run.next_entity_id, run.next_effect_id);
    if (!catalogue.campaign) place_loot(run, catalogue);
    return run;
}

void advance_floor(Run& run, const Catalogue& catalogue, Floor next) {
    validate_floor(next, "run");
    const auto player = run.world.entities.find(run.player_id);
    if (player == run.world.entities.end()) {
        throw std::runtime_error("run: the active run has no player to carry to the next floor");
    }

    // Health, definition, loadout and ID allocation survive the transition.
    Entity carried = player->second;
    carried.position = next.entry;
    carried.cooldown_remaining = 0;

    run.world.entities.clear();
    run.world.entities.emplace(carried.id, carried);
    // Travelling shots belong to the floor they were fired on; none follow the player.
    run.world.projectiles.clear();
    run.world.floor = std::move(next);
    ++run.floor_id;
    run.player_attack_cooldown = 0;
    run.player_ability_cooldown = 0;
    run.floor_cleared = false;
    // The drop belongs to the floor it was placed on; an uncollected one does not follow the
    // player to the next floor.
    run.loot.reset();
    // Coins, damage bonuses and health are carried; the previous floor's shop record is not,
    // because each shop sells its offers once and the next window is a new shop. The run-level
    // echo is not re-offered, because its installed instance travels with the carried player.
    // The weapon ledger deliberately survives: a weapon bought in any window is never offered
    // again in this run, even after being replaced and even across a floor change.
    run.purchased_offers.clear();
    // Effect instance IDs and the passive modifier instances carry over with the player.
    add_spawns(run.world, catalogue, run.next_entity_id, run.next_effect_id);
}

void award_defeat_coins(Run& run, bool boss) { run.coins += boss ? kBossCoins : kEnemyCoins; }

void place_loot(Run& run, const Catalogue& catalogue) {
    const ArmorDefinition* armor = find_armor(catalogue, kLootArmor);
    if (armor == nullptr) return;
    const std::vector<Tile> candidates = loot_candidates(run.world);
    if (candidates.empty()) return;
    // The run seed and one purpose tag decide the tile, so the same run reproduces the drop and
    // the draw stays independent of the shop's roll stream.
    const std::size_t index = roll_index(run.seed, kLootDropTag, candidates.size());
    run.loot = LootDrop{armor->id, armor->rarity, armor->characters, candidates[index]};
}

bool collect_loot(Run& run, const Catalogue& catalogue) {
    if (!run.loot) return false;
    const auto player = run.world.entities.find(run.player_id);
    if (player == run.world.entities.end() || player->second.hp <= 0) return false;
    if (!same_tile(player->second.position, run.loot->tile)) return false;

    const ArmorDefinition* armor = find_armor(catalogue, run.loot->definition);
    if (armor == nullptr) return false;
    // The engine enforces the catalogue restriction: a forbidden pickup leaves the drop in place
    // and never touches the equipped item.
    if (!character_may_wear(*armor, player->second.definition)) return false;
    // Duplicate rejection: the same definition already occupies the body slot. A different item
    // may replace it, which is the loot path's one meaningful equipment choice.
    const Item* worn = equipped_armor(run.loadout);
    if (worn != nullptr && worn->definition == armor->id) return false;

    Item item;
    item.id = run.next_item_id;
    item.definition = armor->id;
    item.modifiers = armor->modifiers;
    install_modifiers(catalogue, item.id, item.modifiers, run.next_effect_id,
                      item.modifier_instances);
    equip_or_replace_armor(run.loadout, std::move(item));
    ++run.next_item_id;
    run.loot.reset();
    return true;
}

bool spawn_final_boss(Run& run, const Catalogue& catalogue) {
    if (run.final_boss_id != 0) return false;
    const auto definition = catalogue.actors.find(kFinalBossEnemy);
    if (definition == catalogue.actors.end() || definition->second.kind != ActorKind::enemy) {
        return false;
    }
    const auto player = run.world.entities.find(run.player_id);
    if (player == run.world.entities.end()) return false;
    const std::optional<Tile> tile = final_boss_tile(run.world, player->second.position);
    if (!tile) return false;

    // Same creation path as a floor spawn: catalogue stats, boss flag and the definition's
    // own installed triggers and modifiers, with run-local instance IDs allocated once.
    Entity entity = spawn_entity(run.next_entity_id, definition->second, *tile);
    entity.boss = true;
    install_triggers(catalogue, entity.id, definition->second.triggers, run.next_effect_id,
                     entity.triggers);
    install_modifiers(catalogue, entity.id, definition->second.modifiers, run.next_effect_id,
                      entity.modifiers);
    run.final_boss_id = entity.id;
    ++run.next_entity_id;
    run.world.entities.emplace(entity.id, std::move(entity));
    return true;
}

void describe_shop(const Run& run, const Catalogue& catalogue, std::vector<ShopOfferView>& offers) {
    offers.clear();
    if (!shop_open(run)) return;

    // Fixed offer order, decided by availability alone: price never hides an offer.
    const Entity* player = nullptr;
    int maximum_hp = 0;
    if (!bought_offer(run, kOfferBandage) && player_vitals(run, catalogue, &player, &maximum_hp) &&
        player->hp < maximum_hp) {
        offers.push_back(ShopOfferView{kOfferBandage, kBandagePrice});
    }
    if (!bought_offer(run, kOfferSharpen)) offers.push_back(ShopOfferView{kOfferSharpen, kSharpenPrice});
    // "hit_echo" is a run-long acquisition, so the player's installed instance decides
    // availability: the catalogue must define it, the run must have a live player and that
    // player must not own one yet. Without a player the offer is hidden, not merely refused.
    if (find_trigger(catalogue, kOfferHitEcho) != nullptr && !bought_offer(run, kOfferHitEcho) &&
        run.world.entities.find(run.player_id) != run.world.entities.end() &&
        !player_has_trigger(run, kOfferHitEcho)) {
        offers.push_back(ShopOfferView{kOfferHitEcho, kHitEchoPrice});
    }
    // The body armor is sold once per run and auto-equipped. The occupied slot is the
    // authority, so a later window never lists it again. Without a live player the offer is
    // hidden, not merely refused.
    if (find_armor(catalogue, kOfferSpikedVest) != nullptr && !bought_offer(run, kOfferSpikedVest) &&
        run.world.entities.find(run.player_id) != run.world.entities.end() && !run.loadout.armor) {
        offers.push_back(ShopOfferView{kOfferSpikedVest, kSpikedVestPrice});
    }
    // The weapon offers replace the ACTIVE slot. The run-scoped weapon ledger, not the held
    // definition, is the authority: it also refuses a rebuy after the item was replaced on an
    // earlier floor. A catalogue weapon without a roll pool cannot honour the rolled offer and
    // is not listed.
    const WeaponDefinition* ashen_edge = find_weapon(catalogue, kOfferAshenEdge);
    if (ashen_edge != nullptr && !ashen_edge->roll_pool.empty() &&
        run.world.entities.find(run.player_id) != run.world.entities.end() &&
        !bought_weapon(run, kOfferAshenEdge)) {
        offers.push_back(ShopOfferView{kOfferAshenEdge, kAshenEdgePrice});
    }
    // The passive is sold once per run. The owned definition, not a purchase flag, is the
    // authority: a passive is appended and never replaced, so an owned one hides the offer.
    const auto focusing_lens = catalogue.passives.find(kOfferFocusingLens);
    if (focusing_lens != catalogue.passives.end() &&
        run.world.entities.find(run.player_id) != run.world.entities.end() &&
        std::none_of(run.loadout.passives.begin(), run.loadout.passives.end(),
                     [](const Item& item) { return item.definition == kOfferFocusingLens; })) {
        offers.push_back(ShopOfferView{kOfferFocusingLens, kFocusingLensPrice});
    }
    // The magic weapon is listed last in the same window. It needs no roll pool: the purchase
    // installs the catalogue definition's own modifiers and never rolls.
    if (find_weapon(catalogue, kOfferEmberStaff) != nullptr &&
        run.world.entities.find(run.player_id) != run.world.entities.end() &&
        !bought_weapon(run, kOfferEmberStaff)) {
        offers.push_back(ShopOfferView{kOfferEmberStaff, kEmberStaffPrice});
    }
}

bool buy_offer(Run& run, const Catalogue& catalogue, const std::string& offer) {
    // Resolve against the offers available now, so a closed window, a withdrawn offer and a
    // short balance all reject without touching the run.
    std::vector<ShopOfferView> offers;
    describe_shop(run, catalogue, offers);
    const auto available = std::find_if(offers.begin(), offers.end(),
                                        [&offer](const ShopOfferView& entry) { return entry.id == offer; });
    if (available == offers.end() || run.coins < available->price) return false;

    if (offer == kOfferBandage) {
        // Heal up to the starting maximum. The offer exists only while health is missing.
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end()) return false;
        const auto definition = catalogue.actors.find(player->second.definition);
        if (definition == catalogue.actors.end()) return false;
        player->second.hp = std::min(definition->second.initial_hp, player->second.hp + kBandageHeal);
    } else if (offer == kOfferHitEcho) {
        // Install the shipped echo on the live player through the production installer. The run's
        // only allocator issues its instance ID, so the effect is active from the next hit and
        // travels with the entity when the floor changes.
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end()) return false; // no player: reject, spend nothing
        install_triggers(catalogue, run.player_id, {kOfferHitEcho}, run.next_effect_id,
                         player->second.triggers);
    } else if (offer == kOfferSpikedVest) {
        // Auto-equip the one body item and install its catalogue modifiers once on the live
        // player. The equipped item's instances are gathered by the damage build from then on;
        // no hit allocates and the item identity survives every floor change.
        const ArmorDefinition* armor = find_armor(catalogue, kOfferSpikedVest);
        const auto player = run.world.entities.find(run.player_id);
        if (armor == nullptr || player == run.world.entities.end()) return false;
        Item item;
        item.id = run.next_item_id;
        item.definition = armor->id;
        item.modifiers = armor->modifiers;
        if (!equip_armor(run.loadout, std::move(item))) return false;
        install_modifiers(catalogue, run.player_id, run.loadout.armor->modifiers,
                          run.next_effect_id, run.loadout.armor->modifier_instances);
        ++run.next_item_id;
    } else if (offer == kOfferFocusingLens) {
        // Append one passive item with a run-local identity and its modifier instances installed
        // exactly once, owned by that item identity like a weapon's instances. A passive is
        // never replaced, so this append is the whole acquisition.
        const auto passive = catalogue.passives.find(kOfferFocusingLens);
        const auto player = run.world.entities.find(run.player_id);
        if (passive == catalogue.passives.end() || player == run.world.entities.end()) return false;
        Item item;
        item.id = run.next_item_id;
        item.definition = passive->second.id;
        item.modifiers = passive->second.modifiers;
        install_modifiers(catalogue, item.id, item.modifiers, run.next_effect_id,
                          item.modifier_instances);
        run.loadout.passives.push_back(std::move(item));
        ++run.next_item_id;
    } else if (offer == kOfferAshenEdge || offer == kOfferEmberStaff) {
        // Buy one weapon into the ACTIVE slot only. Both weapon offers share one helper: the
        // roll is resolved there exactly once, only for a definition that declares a pool, and
        // every rejection happens before an item or effect ID is allocated.
        if (!buy_weapon(run, catalogue, offer)) return false;
    } else if (offer == kOfferSharpen) {
        // "sharpen" adds one damage to every player weapon hit for the rest of the run.
        run.weapon_damage_bonus += kSharpenDamageBonus;
    } else {
        return false;
    }

    run.coins -= available->price;
    run.purchased_offers.push_back(available->id);
    if (available->id == kOfferAshenEdge || available->id == kOfferEmberStaff) {
        // The run-scoped weapon ledger outlives this window and every floor transition, so a
        // bought weapon can never be re-bought (and never rerolled) later in the same run.
        run.purchased_weapons.push_back(available->id);
    }
    return true;
}

GameView describe_run(const Run& run, const Catalogue& catalogue, Id tick,
                      const std::vector<std::string>& characters, Phase phase) {
    GameView view;
    view.phase = phase;
    view.tick = tick;
    view.run_id = run.id;
    view.floor_id = run.floor_id;
    view.floor = run.world.floor.grid;
    view.player_id = run.player_id;
    view.characters = characters;
    view.entities.reserve(run.world.entities.size());
    // std::map iteration publishes actors in ascending ID order.
    for (const auto& entry : run.world.entities) view.entities.push_back(describe_entity(entry.second));

    for (unsigned slot = 0; slot < run.loadout.weapons.size(); ++slot) {
        const Item* item = weapon_at(run.loadout, slot);
        if (item == nullptr) continue;
        const WeaponDefinition* weapon = find_weapon(catalogue, item->definition);
        if (weapon == nullptr) continue;
        WeaponView entry;
        entry.slot = slot;
        entry.item_id = item->id;
        entry.definition = weapon->id;
        entry.kind = weapon->kind;
        entry.damage = weapon->damage;
        entry.range = weapon->range;
        entry.cooldown_ticks = weapon->cooldown_ticks;
        entry.modifiers = item->modifiers;
        view.weapons.push_back(entry);
    }

    view.active_weapon_slot =
        active_weapon(run.loadout) == nullptr ? -1 : static_cast<int>(run.loadout.active_slot);

    const auto player = run.world.entities.find(run.player_id);
    view.player_health = player == run.world.entities.end() ? 0 : player->second.hp;
    view.ticks_until_attack = run.player_attack_cooldown;
    view.ticks_until_ability = run.player_ability_cooldown;
    if (const AbilityDefinition* ability = player_ability(run, catalogue)) {
        AbilityView published;
        published.definition = ability->id;
        published.damage = ability->damage;
        published.radius = ability->radius;
        published.cooldown_ticks = ability->cooldown_ticks;
        view.ability = published;
    }
    view.exit_available = exit_unlocked(run);
    view.run_key = run.reward_key;
    if (const Item* armor = equipped_armor(run.loadout)) {
        ArmorView equipped;
        equipped.item_id = armor->id;
        equipped.definition = armor->definition;
        if (const ArmorDefinition* definition = find_armor(catalogue, armor->definition)) {
            equipped.rarity = definition->rarity;
        }
        view.armor = equipped;
    }
    if (run.loot) {
        LootView published;
        published.definition = run.loot->definition;
        published.rarity = run.loot->rarity;
        published.characters = run.loot->characters;
        published.x = run.loot->tile.x;
        published.y = run.loot->tile.y;
        view.loot = published;
    }
    view.coins = run.coins;
    // Acquired passives are published in every phase and keep the run-local item identity, so
    // the client labels the items it owns instead of inferring effects from a definition.
    for (const Item& passive : run.loadout.passives) {
        view.acquired_passives.push_back(AcquiredPassiveView{passive.id, passive.definition});
    }
    // Live shots are published from the authoritative world; no client derives their motion.
    for (const auto& entry : run.world.projectiles) {
        const Projectile& projectile = entry.second;
        view.projectiles.push_back(ProjectileView{projectile.id, projectile.owner,
                                                  projectile.position.x, projectile.position.y,
                                                  projectile.dx, projectile.dy,
                                                  projectile.telegraph_ticks,
                                                  projectile.lifetime_ticks});
    }
    if (phase == Phase::running) describe_shop(run, catalogue, view.shop_offers);
    return view;
}

} // namespace dcdc
