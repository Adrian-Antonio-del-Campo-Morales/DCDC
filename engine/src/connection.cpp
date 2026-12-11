// Native local host for the first playable slice and the two-floor expedition.
//
// libwebsockets owns every RFC 6455 detail: the HTTP upgrade, masking, fragmentation,
// ping/pong and the close handshake. This file starts at the DCDC handshake and covers
// sessions, command validation, snapshots, deltas and reconnection for two wires: protocol
// v1 (contracts/first-slice.json, the fixture sandbox) and protocol v2
// (contracts/expedition-v2.json, the expedition).
//
// Threading:
//   * One libwebsockets service thread runs the endpoint and its callbacks. It performs
//     socket I/O and pushes received text frames into a synchronized inbox.
//   * The owner thread (the caller of run_local_host) is the only code that calls
//     Simulation::step, clear_input and view. It drains the inbox, advances exactly one
//     fixed tick, encodes the immutable view and enqueues messages for the transport.
//   * Socket threads never touch the simulation, and the owner never touches a wsi.
//
// Publication state lives with the session: revision advances only when a message has been
// accepted by the connection's ordered outbound queue.

#include "connection.hpp"
#include "host_control.hpp"

#ifndef DCDC_WASM
#include <libwebsockets.h>
#endif
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace dcdc {

namespace host {
namespace {
std::atomic<bool> g_shutdown{false};
} // namespace

void request_shutdown() { g_shutdown.store(true); }
void reset_shutdown() { g_shutdown.store(false); }
bool shutdown_requested() { return g_shutdown.load(); }
} // namespace host

namespace {

using Json = nlohmann::ordered_json;
using Clock = std::chrono::steady_clock;

// Both wires publish one message every third completed tick: v1 keeps the first-delivery
// fixture, v2 adds the expedition fields of docs/protocol-v2.md.
constexpr int kProtocolV1 = 1;
constexpr int kProtocolV2 = 2;
constexpr Id kPublicationDivisor = 3;
constexpr std::chrono::nanoseconds kTickInterval{16666667}; // 60 ticks per second.
constexpr std::size_t kMaxMessageBytes = 64 * 1024;
constexpr std::size_t kReceiveBufferBytes = 4096;
constexpr const char* kProtocolName = "dcdc";

// ---------------------------------------------------------------------------------------
// Wire codec helpers
// ---------------------------------------------------------------------------------------

void log_line(const std::string& text) {
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    std::cout << "[host] " << text << std::endl;
}

bool read_identifier(const Json& value, Id& out, bool allow_zero) {
    unsigned long long parsed = 0;
    if (value.is_number_unsigned()) {
        parsed = value.get<unsigned long long>();
    } else if (value.is_number_integer()) {
        const long long signed_value = value.get<long long>();
        if (signed_value < 0) return false;
        parsed = static_cast<unsigned long long>(signed_value);
    } else {
        return false;
    }
    if (parsed > 9007199254740991ULL || (!allow_zero && parsed == 0)) return false;
    out = static_cast<Id>(parsed);
    return true;
}

bool read_integer(const Json& value, int& out) {
    if (!value.is_number_integer()) return false;
    if (value.is_number_unsigned() && value.get<unsigned long long>() > static_cast<unsigned>(std::numeric_limits<int>::max())) return false;
    const long long parsed = value.get<long long>();
    if (parsed < std::numeric_limits<int>::min() || parsed > std::numeric_limits<int>::max()) {
        return false;
    }
    out = static_cast<int>(parsed);
    return true;
}

const Json* field(const Json& object, const char* key) {
    if (!object.is_object()) return nullptr;
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

Json id_or_null(const std::optional<Id>& value) {
    return value ? Json(*value) : Json(nullptr);
}

// Protocol v1 has no boss flag; v2 makes it explicit on every actor.
Json actor_json(const ActorView& actor, int version) {
    Json value;
    value["id"] = actor.id;
    value["kind"] = actor.kind == ActorKind::player ? "player" : "enemy";
    if (version >= kProtocolV2) value["boss"] = actor.boss;
    value["definition"] = actor.definition;
    value["x"] = actor.x;
    value["y"] = actor.y;
    value["hp"] = actor.hp;
    return value;
}

bool same_actor(const ActorView& left, const ActorView& right) {
    return left.id == right.id && left.kind == right.kind && left.boss == right.boss &&
           left.definition == right.definition && left.x == right.x && left.y == right.y &&
           left.hp == right.hp;
}

const char* phase_name(Phase phase) {
    switch (phase) {
    case Phase::selection: return "selection";
    case Phase::running: return "running";
    case Phase::victory: return "victory";
    case Phase::defeat: return "defeat";
    }
    return "running";
}

// Additive v2 weapon record: itemId, the rolled modifiers and the magic flag join the catalogue
// stats. v1 snapshots and deltas return before `weapons`, so none of them can appear on v1.
Json weapon_json(const WeaponView& weapon, int version) {
    Json value;
    value["slot"] = weapon.slot;
    if (version >= kProtocolV2) {
        value["itemId"] = weapon.item_id;
    }
    value["definition"] = weapon.definition;
    // The closed v2 kind enum keeps its old value: a magic weapon casts along the ranged
    // geometry, so it publishes "ranged" plus one additive optional flag. An unchanged strict
    // v2 reader accepts "ranged" and ignores the unknown field, and v1 publishes no weapons.
    value["kind"] = weapon.kind == WeaponKind::melee ? "melee" : "ranged";
    if (version >= kProtocolV2 && weapon.kind == WeaponKind::magic) {
        value["magic"] = true;
    }
    value["damage"] = weapon.damage;
    value["range"] = weapon.range;
    value["cooldownTicks"] = weapon.cooldown_ticks;
    if (version >= kProtocolV2) {
        value["modifiers"] = weapon.modifiers;
    }
    return value;
}

Json weapons_json(const std::vector<WeaponView>& weapons, int version) {
    Json array = Json::array();
    for (const WeaponView& weapon : weapons) array.push_back(weapon_json(weapon, version));
    return array;
}

bool same_weapons(const std::vector<WeaponView>& left, const std::vector<WeaponView>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].slot != right[index].slot ||
            left[index].item_id != right[index].item_id ||
            left[index].definition != right[index].definition ||
            left[index].kind != right[index].kind ||
            left[index].damage != right[index].damage ||
            left[index].range != right[index].range ||
            left[index].cooldown_ticks != right[index].cooldown_ticks ||
            left[index].modifiers != right[index].modifiers) {
            return false;
        }
    }
    return true;
}

// The run economy. Coins are authoritative; an offer travels as its identity and price only,
// because what it does stays in the engine. Offers describe availability, never affordability.
Json shop_offer_json(const ShopOfferView& offer) {
    Json value;
    value["id"] = offer.id;
    value["price"] = offer.price;
    return value;
}

Json shop_offers_json(const std::vector<ShopOfferView>& offers) {
    Json array = Json::array();
    for (const ShopOfferView& offer : offers) array.push_back(shop_offer_json(offer));
    return array;
}

bool same_shop_offers(const std::vector<ShopOfferView>& left,
                      const std::vector<ShopOfferView>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].id != right[index].id || left[index].price != right[index].price) return false;
    }
    return true;
}

// The equipped body item. `null` means unarmored and is the only clearing value this slice
// can express; there is no unequip command. A message without the field keeps its baseline.
Json armor_json(const std::optional<ArmorView>& armor) {
    if (!armor) return Json(nullptr);
    Json value;
    value["itemId"] = armor->item_id;
    value["definition"] = armor->definition;
    // Additive: the shared codec fixtures written before rarity existed stay byte-identical,
    // while a real engine view publishes the catalogue tier so the HUD never guesses it.
    if (!armor->rarity.empty()) value["rarity"] = armor->rarity;
    return value;
}

// The floor's one uncollected drop. It is absent from a snapshot while there is no drop, so a
// client reads a missing key as none; a delta always publishes the field when it changed,
// including an explicit null when the drop is collected.
Json loot_json(const std::optional<LootView>& loot) {
    if (!loot) return Json(nullptr);
    Json value;
    value["definition"] = loot->definition;
    value["rarity"] = loot->rarity;
    value["characters"] = loot->characters;
    value["x"] = loot->x;
    value["y"] = loot->y;
    return value;
}

// Passive items acquired in the run: {itemId, definition} only. The array is the complete
// authoritative list, so an empty array clears it and an omitted delta field retains the
// baseline; older v2 baselines simply lack the key.
Json acquired_passives_json(const std::vector<AcquiredPassiveView>& passives) {
    Json array = Json::array();
    for (const AcquiredPassiveView& passive : passives) {
        Json value;
        value["itemId"] = passive.item_id;
        value["definition"] = passive.definition;
        array.push_back(value);
    }
    return array;
}

bool same_acquired_passives(const std::vector<AcquiredPassiveView>& left,
                            const std::vector<AcquiredPassiveView>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].item_id != right[index].item_id ||
            left[index].definition != right[index].definition) {
            return false;
        }
    }
    return true;
}

// Live travelling shots. The array is authoritative whenever it is carried; positions are
// engine-owned tiles and `telegraphTicks` is the visible wind-up still to spend.
Json projectile_json(const ProjectileView& projectile) {
    Json value;
    value["id"] = projectile.id;
    value["owner"] = projectile.owner;
    value["x"] = projectile.x;
    value["y"] = projectile.y;
    value["dx"] = projectile.dx;
    value["dy"] = projectile.dy;
    value["telegraphTicks"] = projectile.telegraph_ticks;
    value["lifetimeTicks"] = projectile.lifetime_ticks;
    return value;
}

Json projectiles_json(const std::vector<ProjectileView>& projectiles) {
    Json array = Json::array();
    for (const ProjectileView& projectile : projectiles) array.push_back(projectile_json(projectile));
    return array;
}

bool same_projectiles(const std::vector<ProjectileView>& left,
                      const std::vector<ProjectileView>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index) {
        if (left[index].id != right[index].id || left[index].owner != right[index].owner ||
            left[index].x != right[index].x || left[index].y != right[index].y ||
            left[index].dx != right[index].dx || left[index].dy != right[index].dy ||
            left[index].telegraph_ticks != right[index].telegraph_ticks ||
            left[index].lifetime_ticks != right[index].lifetime_ticks) {
            return false;
        }
    }
    return true;
}

bool same_armor(const std::optional<ArmorView>& left, const std::optional<ArmorView>& right) {
    if (left.has_value() != right.has_value()) return false;
    if (!left) return true;
    return left->item_id == right->item_id && left->definition == right->definition &&
           left->rarity == right->rarity;
}

bool same_loot(const std::optional<LootView>& left, const std::optional<LootView>& right) {
    if (left.has_value() != right.has_value()) return false;
    if (!left) return true;
    return left->definition == right->definition && left->rarity == right->rarity &&
           left->characters == right->characters && left->x == right->x && left->y == right->y;
}

// The character ability is published with its catalogue values; the client never derives them.
Json ability_json(const std::optional<AbilityView>& ability) {
    if (!ability) return Json(nullptr);
    Json value;
    value["definition"] = ability->definition;
    value["damage"] = ability->damage;
    value["radius"] = ability->radius;
    value["cooldownTicks"] = ability->cooldown_ticks;
    return value;
}

bool same_ability(const std::optional<AbilityView>& left, const std::optional<AbilityView>& right) {
    if (left.has_value() != right.has_value()) return false;
    if (!left) return true;
    return left->definition == right->definition && left->damage == right->damage &&
           left->radius == right->radius && left->cooldown_ticks == right->cooldown_ticks;
}

const ActorView* find_actor(const std::vector<ActorView>& actors, Id id) {
    for (const ActorView& actor : actors) {
        if (actor.id == id) return &actor;
    }
    return nullptr;
}

void append_envelope(Json& message, const HostSession& session, const GameView& current,
                     Id revision) {
    message["session"] = session.id;
    message["runId"] = id_or_null(current.run_id);
    message["floorId"] = id_or_null(current.floor_id);
    message["tick"] = current.tick;
    message["revision"] = revision;
    message["ack"] = session.acknowledged;
}

// Fields that a delta cannot carry. When one of them changes the host must send a snapshot.
bool static_fields_changed(const GameView& previous, const GameView& current) {
    if (previous.phase != current.phase) return true;
    if (previous.run_id != current.run_id) return true;
    if (previous.floor_id != current.floor_id) return true;
    if (previous.player_id != current.player_id) return true;
    if (previous.characters != current.characters) return true;
    if (previous.floor.has_value() != current.floor.has_value()) return true;
    if (previous.floor && previous.floor->rows != current.floor->rows) return true;
    return false;
}

// A delta is safe only against a delivered baseline that agrees on every field a delta cannot
// express (phase, run, floor, player, characters, geometry). A floor change keeps the run and
// still needs a full snapshot.
bool delta_is_safe(const HostSession& session, const GameView& current) {
    return session.last_sent && !static_fields_changed(*session.last_sent, current);
}

// v1 carries no boss flag, no phase beyond selection/running and no expedition fields.
Json snapshot_message(const HostSession& session, const GameView& current, Id revision,
                      int version) {
    Json message;
    message["type"] = "snapshot";
    append_envelope(message, session, current, revision);
    message["phase"] = version >= kProtocolV2
                           ? phase_name(current.phase)
                           : (current.phase == Phase::selection ? "selection" : "running");
    message["floor"] = current.floor ? Json{{"rows", current.floor->rows}} : Json(nullptr);
    message["playerId"] = id_or_null(current.player_id);
    message["characters"] = current.characters;
    Json entities = Json::array();
    for (const ActorView& actor : current.entities) {
        entities.push_back(actor_json(actor, version));
    }
    message["entities"] = entities;
    if (version < kProtocolV2) return message;

    if (!current.campaign_view.empty()) message["campaign"] = Json::parse(current.campaign_view);
    message["weapons"] = weapons_json(current.weapons, version);
    message["activeWeaponSlot"] = current.active_weapon_slot;
    message["playerHealth"] = current.player_health;
    message["ticksUntilAttack"] = current.ticks_until_attack;
    message["exitAvailable"] = current.exit_available;
    message["coins"] = current.coins;
    message["shopOffers"] = shop_offers_json(current.shop_offers);
    message["armor"] = armor_json(current.armor);
    // Optional: an expedition floor without a drop publishes no loot key at all, which keeps the
    // older codec fixtures byte-identical and reads as "no drop" on the client.
    if (current.loot) message["loot"] = loot_json(current.loot);
    message["acquiredPassives"] = acquired_passives_json(current.acquired_passives);
    message["ability"] = ability_json(current.ability);
    message["ticksUntilAbility"] = current.ticks_until_ability;
    // Optional and omitted while no shot travels, so every earlier v2 fixture stays byte-identical.
    // A missing key means no live projectile, exactly like the additive older-baseline fields.
    if (!current.projectiles.empty()) message["projectiles"] = projectiles_json(current.projectiles);
    return message;
}

// The caller guarantees a delivered baseline; v2 adds the view fields that changed.
Json delta_message(const HostSession& session, const GameView& current, Id revision,
                   int version) {
    const GameView& base = *session.last_sent;

    Json message;
    message["type"] = "delta";
    append_envelope(message, session, current, revision);
    message["baseRevision"] = session.revision;

    Json upsert = Json::array();
    for (const ActorView& actor : current.entities) {
        const ActorView* previous = find_actor(base.entities, actor.id);
        if (!previous || !same_actor(*previous, actor)) {
            upsert.push_back(actor_json(actor, version));
        }
    }
    Json remove = Json::array();
    for (const ActorView& actor : base.entities) {
        if (!find_actor(current.entities, actor.id)) remove.push_back(actor.id);
    }
    message["upsert"] = upsert;
    message["remove"] = remove;
    if (version < kProtocolV2) return message;

    // Only changed fields travel: an omitted field keeps its value on the client.
    Json view = Json::object();
    if (!same_weapons(base.weapons, current.weapons)) {
        // The array is the complete authoritative loadout: an item replacement publishes the
        // whole list, including item identity and rolled modifiers.
        view["weapons"] = weapons_json(current.weapons, version);
    }
    if (base.active_weapon_slot != current.active_weapon_slot) {
        view["activeWeaponSlot"] = current.active_weapon_slot;
    }
    if (base.player_health != current.player_health) {
        view["playerHealth"] = current.player_health;
    }
    if (base.ticks_until_attack != current.ticks_until_attack) {
        view["ticksUntilAttack"] = current.ticks_until_attack;
    }
    if (base.ticks_until_ability != current.ticks_until_ability) {
        view["ticksUntilAbility"] = current.ticks_until_ability;
    }
    if (base.exit_available != current.exit_available) {
        view["exitAvailable"] = current.exit_available;
    }
    if (base.coins != current.coins) {
        view["coins"] = current.coins;
    }
    // The shop opens, closes and loses a bought offer inside a floor, so the offer list travels
    // in the delta view and a focus-preserving client can update it in place.
    if (!same_shop_offers(base.shop_offers, current.shop_offers)) {
        view["shopOffers"] = shop_offers_json(current.shop_offers);
    }
    // The equipped body item travels only when it changed, like every other view field.
    if (!same_armor(base.armor, current.armor)) {
        view["armor"] = armor_json(current.armor);
    }
    // The drop travels only when it changed; a pickup clears it with an explicit null while the
    // same delta publishes the equipped item.
    if (!same_loot(base.loot, current.loot)) {
        view["loot"] = loot_json(current.loot);
    }
    // The acquired list is one whole array: a change republishes it, including an empty array
    // that clears the baseline, while an unchanged list is omitted.
    if (!same_acquired_passives(base.acquired_passives, current.acquired_passives)) {
        view["acquiredPassives"] = acquired_passives_json(current.acquired_passives);
    }
    // The ability identity only changes with a new player, but the codec can still clear it
    // with an explicit null; an omitted field retains the baseline value.
    if (!same_ability(base.ability, current.ability)) {
        view["ability"] = ability_json(current.ability);
    }
    // A live shot changes every tick, so it travels as the whole authoritative list; an empty
    // array clears the baseline when the last shot lands, hits a wall or expires.
    if (!same_projectiles(base.projectiles, current.projectiles)) {
        view["projectiles"] = projectiles_json(current.projectiles);
    }
    if (base.campaign_view != current.campaign_view) {
        view["campaign"] = current.campaign_view.empty() ? Json(nullptr) : Json::parse(current.campaign_view);
    }
    message["view"] = view.empty() ? Json(nullptr) : view;
    return message;
}

// One publication for the negotiated version. A delta is used only when a compatible baseline
// was delivered; every other case becomes a full snapshot.
std::string encode_publication(const HostSession& session, const GameView& current, Id revision,
                               int version, Publication publication) {
    const Json message = publication == Publication::delta && delta_is_safe(session, current)
                             ? delta_message(session, current, revision, version)
                             : snapshot_message(session, current, revision, version);
    return message.dump();
}

// Decode an envelope that is already parsed. Anything that is not a valid command, including a
// message of another type, yields no value and the caller answers with invalidMessage.
std::optional<QueuedCommand> decode_command_message(const Json& message) {
    const Json* type = field(message, "type");
    if (!type || !type->is_string() || type->get<std::string>() != "command") {
        return std::nullopt;
    }

    QueuedCommand queued;
    const Json* session = field(message, "session");
    if (!session || !read_identifier(*session, queued.session, false)) return std::nullopt;

    const Json* run_id = field(message, "runId");
    if (!run_id) return std::nullopt;
    if (!run_id->is_null()) {
        Id parsed_run = 0;
        if (!read_identifier(*run_id, parsed_run, false)) return std::nullopt;
        queued.run_id = parsed_run;
    }

    const Json* sequence = field(message, "seq");
    if (!sequence || !read_identifier(*sequence, queued.sequence, false)) return std::nullopt;

    const Json* intent = field(message, "intent");
    if (!intent || !intent->is_object()) return std::nullopt;
    const Json* kind = field(*intent, "kind");
    if (!kind || !kind->is_string()) return std::nullopt;

    const std::string intent_kind = kind->get<std::string>();
    if (intent_kind == "selectCharacter") {
        const Json* definition = field(*intent, "definition");
        if (!definition || !definition->is_string()) return std::nullopt;
        const std::string id = definition->get<std::string>();
        if (id.empty()) return std::nullopt;
        queued.command = SelectCharacter{id};
        return queued;
    }
    if (intent_kind == "setMovement") {
        const Json* dx = field(*intent, "dx");
        const Json* dy = field(*intent, "dy");
        if (!dx || !dy) return std::nullopt;
        int horizontal = 0;
        int vertical = 0;
        if (!read_integer(*dx, horizontal) || !read_integer(*dy, vertical)) return std::nullopt;
        const bool in_range = horizontal >= -1 && horizontal <= 1 && vertical >= -1 &&
                              vertical <= 1;
        // Stationary or exactly one cardinal direction.
        if (!in_range || std::abs(horizontal) + std::abs(vertical) > 1) return std::nullopt;
        queued.command = SetMovement{horizontal, vertical};
        return queued;
    }
    if (intent_kind == "attack") {
        // One cardinal direction. The engine resolves the target from the active weapon.
        const Json* dx = field(*intent, "dx");
        const Json* dy = field(*intent, "dy");
        if (!dx || !dy) return std::nullopt;
        int horizontal = 0;
        int vertical = 0;
        if (!read_integer(*dx, horizontal) || !read_integer(*dy, vertical)) return std::nullopt;
        if (std::abs(horizontal) + std::abs(vertical) != 1) return std::nullopt;
        queued.command = AttackAt{horizontal, vertical};
        return queued;
    }
    if (intent_kind == "selectWeapon") {
        const Json* slot = field(*intent, "slot");
        int index = 0;
        if (!slot || !read_integer(*slot, index) || index < 0 || index > 31) return std::nullopt;
        queued.command = SelectWeapon{static_cast<unsigned>(index)};
        return queued;
    }
    if (intent_kind == "returnToSelection") {
        queued.command = ReturnToSelection{};
        return queued;
    }
    if (intent_kind == "advanceFloor") {
        queued.command = AdvanceFloor{};
        return queued;
    }
    if (intent_kind == "useAbility") {
        queued.command = UseAbility{};
        return queued;
    }
    if (intent_kind == "pickUpLoot") {
        queued.command = PickUpLoot{};
        return queued;
    }
    if (intent_kind == "campaignAction") {
        const Json* action = field(*intent, "action");
        const Json* id = field(*intent, "id");
        if (!action || !id || !action->is_string() || !id->is_string()) return std::nullopt;
        const auto kind = action->get<std::string>();
        const auto value = id->get<std::string>();
        const bool chunk = kind == "openPart";
        const bool setup = kind == "setup" || kind == "variant";
        if (value.size() > (chunk ? 8192u : setup ? 4096u : 80u) ||
            (kind != "equip" && kind != "skill" && kind != "reward" && kind != "compare" &&
             kind != "arena" && kind != "study" && kind != "ablation" && kind != "matrix" &&
             kind != "branch" && kind != "save" && kind != "openStart" &&
             !chunk && !setup && kind != "openFinish" && kind != "history" &&
             kind != "studyMode" && kind != "pin" && kind != "comparePinned" && kind != "preview" && kind != "replayStudy" && kind != "compareHistory" && kind != "pause" && kind != "resume" && kind != "stop" && kind != "replace" && kind != "unequip")) return std::nullopt;
        queued.command = CampaignAction{kind, value};
        return queued;
    }
    if (intent_kind == "buyOffer") {
        // v2 economy: the shop offer id. Whether it exists, what it costs and what it does are
        // the engine's decisions, so an unknown or unaffordable id is a consumed no-op.
        const Json* offer = field(*intent, "offer");
        if (!offer || !offer->is_string()) return std::nullopt;
        const std::string id = offer->get<std::string>();
        if (id.empty()) return std::nullopt;
        queued.command = BuyOffer{id};
        return queued;
    }
    return std::nullopt;
}

// ---------------------------------------------------------------------------------------
#ifndef DCDC_WASM
// Transport shared between the service thread and the owner thread
// ---------------------------------------------------------------------------------------

// Ordered outbound queue of one socket. Messages are written in the order the owner
// enqueued them, which is what lets the owner advance the session revision.
struct Outbox {
    enum class EnqueueResult { accepted, closed, overflow };

    // The owner thread enqueues; the service thread writes in this order. A client that stops
    // reading cannot grow the queue without bound: past the limit the backlog is dropped and
    // the caller is told to rebuild the session from a snapshot.
    EnqueueResult enqueue(std::string message, std::size_t limit) {
        std::lock_guard<std::mutex> lock(mutex);
        if (closed) return EnqueueResult::closed;
        if (limit != 0 && messages.size() >= limit) {
            messages.clear();
            return EnqueueResult::overflow;
        }
        messages.push_back(std::move(message));
        return EnqueueResult::accepted;
    }

    void close() {
        std::lock_guard<std::mutex> lock(mutex);
        closed = true;
        messages.clear();
        close_after_flush = false;
    }

    void request_close_after_flush() {
        std::lock_guard<std::mutex> lock(mutex);
        close_after_flush = true;
    }

    bool has_pending() {
        std::lock_guard<std::mutex> lock(mutex);
        return !messages.empty();
    }

    bool pop(std::string& out) {
        std::lock_guard<std::mutex> lock(mutex);
        if (messages.empty()) return false;
        out = std::move(messages.front());
        messages.pop_front();
        return true;
    }

    bool close_when_drained() {
        std::lock_guard<std::mutex> lock(mutex);
        return close_after_flush && messages.empty();
    }

    std::mutex mutex;
    std::deque<std::string> messages;
    bool closed = false;
    bool close_after_flush = false;
};

// Per-connection libwebsockets session data.
struct SessionSlot {
    Id connection = 0;
    std::shared_ptr<Outbox> outbox;
    std::string fragments;
};

struct HostEvent {
    enum class Kind { message, closed };
    Kind kind = Kind::message;
    Id connection = 0;
    std::string text;
};

struct Inbox {
    void push(HostEvent event) {
        std::lock_guard<std::mutex> lock(mutex);
        events.push_back(std::move(event));
    }

    std::deque<HostEvent> drain() {
        std::lock_guard<std::mutex> lock(mutex);
        std::deque<HostEvent> drained;
        drained.swap(events);
        return drained;
    }

    std::mutex mutex;
    std::deque<HostEvent> events;
};

// Connection id -> outbound queue. The service thread creates and destroys entries; the
// owner reads them to publish. Connection ids are monotonic, never reused.
struct Registry {
    std::mutex mutex;
    std::map<Id, std::shared_ptr<Outbox>> outboxes;
    std::atomic<Id> next_connection{1};
};

struct Transport {
    Inbox inbox;
    Registry registry;
    std::atomic<bool> stopping{false};
    lws_context* context = nullptr;
    // Owned by the service thread.
    std::map<lws*, std::shared_ptr<Outbox>> live;
};

// A single local host runs per process; the service thread publishes its transport for
// callbacks that libwebsockets delivers without a wsi.
thread_local Transport* t_transport = nullptr;

Transport* transport_for(lws* wsi) {
    if (wsi) {
        const lws_protocols* protocol = lws_get_protocol(wsi);
        if (protocol && protocol->user) return static_cast<Transport*>(protocol->user);
    }
    return t_transport;
}

// ---------------------------------------------------------------------------------------
// Server callbacks
// ---------------------------------------------------------------------------------------

int write_message(lws* wsi, const std::string& message) {
    std::vector<unsigned char> buffer(LWS_PRE + message.size());
    std::memcpy(buffer.data() + LWS_PRE, message.data(), message.size());
    const int written = lws_write(wsi, buffer.data() + LWS_PRE, message.size(), LWS_WRITE_TEXT);
    if (written < static_cast<int>(message.size())) return -1;
    return 0;
}

int on_server_callback(lws* wsi, lws_callback_reasons reason, void* user, void* in,
                       std::size_t len) {
    Transport* transport = transport_for(wsi);
    SessionSlot** slot = static_cast<SessionSlot**>(user);

    switch (reason) {
    case LWS_CALLBACK_ESTABLISHED: {
        if (!transport || !slot) return 0;
        // libwebsockets 4.4.0 omits the last CRLF of the 101 response when it negotiates no
        // subprotocol, so a browser can never finish that handshake. The public headers of
        // this release expose no way to inject the header, so a client that offered none is
        // closed here with a diagnostic instead of being left hanging. The browser must open
        // the socket with the "dcdc" subprotocol; see engine/HOST.md.
        if (lws_hdr_total_length(wsi, WSI_TOKEN_PROTOCOL) == 0) {
            log_line("rejecting a client that offered no WebSocket subprotocol; connect with "
                     "new WebSocket(url, \"dcdc\") (libwebsockets 4.4.0 cannot complete that "
                     "handshake)");
            return -1;
        }
        SessionSlot* state = new SessionSlot();
        state->connection = transport->registry.next_connection.fetch_add(1);
        state->outbox = std::make_shared<Outbox>();
        {
            std::lock_guard<std::mutex> lock(transport->registry.mutex);
            transport->registry.outboxes[state->connection] = state->outbox;
        }
        transport->live[wsi] = state->outbox;
        *slot = state;
        return 0;
    }
    case LWS_CALLBACK_RECEIVE: {
        if (!transport || !slot || !*slot) return 0;
        SessionSlot& state = **slot;
        // The DCDC wire contract is text JSON only; binary frames are ignored.
        if (lws_frame_is_binary(wsi)) return 0;
        state.fragments.append(static_cast<const char*>(in), len);
        if (state.fragments.size() > kMaxMessageBytes) {
            state.fragments.clear();
            return -1;
        }
        if (!lws_is_final_fragment(wsi) || lws_remaining_packet_payload(wsi) != 0) return 0;

        HostEvent event;
        event.kind = HostEvent::Kind::message;
        event.connection = state.connection;
        event.text = std::move(state.fragments);
        state.fragments.clear();
        transport->inbox.push(std::move(event));
        return 0;
    }
    case LWS_CALLBACK_SERVER_WRITEABLE: {
        if (!slot || !*slot) return 0;
        SessionSlot& state = **slot;
        std::string message;
        if (state.outbox->pop(message)) {
            if (write_message(wsi, message) < 0) return -1;
        }
        if (state.outbox->close_when_drained()) {
            // Everything ordered before the close has been written.
            lws_set_timeout(wsi, PENDING_TIMEOUT_CLOSE_SEND, 1);
            return 0;
        }
        if (state.outbox->has_pending()) lws_callback_on_writable(wsi);
        return 0;
    }
    case LWS_CALLBACK_EVENT_WAIT_CANCELLED: {
        if (!transport) return 0;
        for (auto& entry : transport->live) {
            if (entry.second->has_pending()) lws_callback_on_writable(entry.first);
        }
        return 0;
    }
    case LWS_CALLBACK_CLOSED: {
        if (!transport || !slot || !*slot) return 0;
        SessionSlot* state = *slot;
        *slot = nullptr;
        state->outbox->close();
        transport->live.erase(wsi);
        {
            std::lock_guard<std::mutex> lock(transport->registry.mutex);
            transport->registry.outboxes.erase(state->connection);
        }
        HostEvent event;
        event.kind = HostEvent::Kind::closed;
        event.connection = state->connection;
        transport->inbox.push(std::move(event));
        delete state;
        return 0;
    }
    default:
        return 0;
    }
}

const lws_protocols kServerProtocols[] = {
    {kProtocolName, &on_server_callback, sizeof(SessionSlot*), kReceiveBufferBytes, 0, nullptr,
     0},
    LWS_PROTOCOL_LIST_TERM,
};

// ---------------------------------------------------------------------------------------
// Owner-side host
// ---------------------------------------------------------------------------------------

class LocalHost {
public:
    LocalHost(Simulation& simulation, const HostOptions& options)
        : simulation_(simulation), options_(options) {}
    LocalHost(const LocalHost&) = delete;
    LocalHost& operator=(const LocalHost&) = delete;

    void serve(std::uint16_t port);

private:
    struct SessionState {
        HostSession session;
        Id connection = 0;
        // Negotiated wire version; v1 is only offered by the fixture scenario.
        int version = kProtocolV1;
        std::vector<QueuedCommand> pending;
        Id last_accepted_sequence = 0;
        bool force_baseline = false;
    };

    void service_loop();
    void tick_loop();
    void run_tick();
    void drain_events();
    void process(const HostEvent& event);
    void handle_message(Id connection, const std::string& text);
    void handle_hello(Id connection, const Json& message);
    void handle_resync(Id connection, const Json& message);
    void handle_command(Id connection, QueuedCommand command);
    void handle_closed(Id connection);
    void drop_active_session();
    void publish(const GameView& current, bool force_baseline, bool clock_frozen = false);
    std::shared_ptr<Outbox> outbox_for(Id connection);
    Outbox::EnqueueResult send_to(Id connection, const std::string& message,
                                  std::size_t limit);
    void send_error(Id connection, const char* code);
    void refuse_version(Id connection, const char* reason);
    std::vector<Command> close_tick_batch();

    Simulation& simulation_;
    HostOptions options_;
    Transport transport_;
    std::map<Id, SessionState> sessions_;
    Id active_session_ = 0;
    Id active_connection_ = 0;
    Id next_session_ = 1;
    GameView last_view_;
    bool wake_transport_ = false;
    std::thread service_thread_;
};

void LocalHost::serve(std::uint16_t port) {
    // libwebsockets stays quiet unless the operator asks for its diagnostics.
    if (std::getenv("DCDC_LWS_LOG")) {
        lws_set_log_level(LLL_ERR | LLL_WARN | LLL_NOTICE | LLL_INFO, nullptr);
    } else {
        lws_set_log_level(LLL_ERR, nullptr);
    }

    lws_protocols protocols[2];
    protocols[0] = kServerProtocols[0];
    protocols[0].user = &transport_;
    protocols[1] = kServerProtocols[1];

    lws_context_creation_info info;
    std::memset(&info, 0, sizeof(info));
    info.port = static_cast<int>(port);
    info.iface = "127.0.0.1"; // Loopback only: the browser is served from the same machine.
    info.protocols = protocols;
    info.gid = -1;
    info.uid = -1;
    info.user = &transport_;

    transport_.context = lws_create_context(&info);
    if (!transport_.context) {
        throw std::runtime_error("local host: libwebsockets could not listen on ws://127.0.0.1:" +
                                 std::to_string(port) + "/ (port in use?)");
    }

    last_view_ = simulation_.view();
    log_line("listening on ws://127.0.0.1:" + std::to_string(port) + "/" +
             (options_.scenario == Scenario::expedition ? " scenario expedition, protocol v2"
                                                        : " scenario fixture, protocol v1 and v2"));

    service_thread_ = std::thread([this] { service_loop(); });
    tick_loop();

    transport_.stopping.store(true);
    lws_cancel_service(transport_.context);
    if (service_thread_.joinable()) service_thread_.join();
    lws_context_destroy(transport_.context);
    transport_.context = nullptr;
    log_line("stopped");
}

void LocalHost::service_loop() {
    t_transport = &transport_;
    while (!transport_.stopping.load(std::memory_order_relaxed)) {
        lws_service(transport_.context, 0); // Blocks until an event needs servicing.
    }
    t_transport = nullptr;
}

void LocalHost::tick_loop() {
    auto next_tick = Clock::now();
    while (!host::shutdown_requested()) {
        int steps = 0;
        auto now = Clock::now();
        // At most four catch-up steps per pass so transport keeps getting serviced.
        while (now >= next_tick && steps < 4) {
            run_tick();
            next_tick += kTickInterval;
            ++steps;
            now = Clock::now();
        }
        if (steps == 4 && Clock::now() >= next_tick) {
            // Discard the excess wall-clock backlog instead of accumulating it.
            next_tick = Clock::now() + kTickInterval;
        }
        std::this_thread::sleep_until(next_tick);
    }
}

void LocalHost::drain_events() {
    const std::deque<HostEvent> events = transport_.inbox.drain();
    for (const HostEvent& event : events) process(event);
}

void LocalHost::run_tick() {
    drain_events();

    const std::vector<Command> batch = close_tick_batch();
    simulation_.step(batch);
    auto current = simulation_.view();
    const bool clock_frozen = !current.campaign_view.empty() && current.tick == last_view_.tick;
    last_view_ = std::move(current);
    publish(last_view_, false, clock_frozen);

    if (wake_transport_) {
        wake_transport_ = false;
        lws_cancel_service(transport_.context);
    }
}

// Close this tick's input batch: recheck identity, convert to native commands and advance
// the acknowledged sequence for everything consumed, including game-rule no-ops.
std::vector<Command> LocalHost::close_tick_batch() {
    std::vector<Command> batch;
    if (active_session_ == 0) return batch;

    const auto session = sessions_.find(active_session_);
    if (session == sessions_.end()) return batch;

    SessionState& state = session->second;
    Id highest_consumed = 0;
    for (const QueuedCommand& queued : state.pending) {
        if (queued.session != state.session.id) continue;
        // The run can change between queueing and the tick boundary; a stale command is
        // consumed as a no-op rather than replayed against a different run.
        if (queued.run_id != last_view_.run_id) {
            highest_consumed = std::max(highest_consumed, queued.sequence);
            continue;
        }
        batch.push_back(queued.command);
        highest_consumed = std::max(highest_consumed, queued.sequence);
    }
    state.pending.clear();
    if (highest_consumed > 0) state.session.acknowledged = highest_consumed;
    return batch;
}

void LocalHost::process(const HostEvent& event) {
    if (event.kind == HostEvent::Kind::closed) {
        handle_closed(event.connection);
        return;
    }
    handle_message(event.connection, event.text);
}

void LocalHost::handle_message(Id connection, const std::string& text) {
    const Json message = Json::parse(text, nullptr, false);
    if (message.is_discarded() || !message.is_object()) {
        send_error(connection, "invalidMessage");
        return;
    }
    const Json* type = field(message, "type");
    if (!type || !type->is_string()) {
        send_error(connection, "invalidMessage");
        return;
    }
    const std::string kind = type->get<std::string>();
    if (kind == "hello") {
        handle_hello(connection, message);
    } else if (kind == "resync") {
        handle_resync(connection, message);
    } else if (kind == "command") {
        std::optional<QueuedCommand> decoded = decode_command_message(message);
        if (!decoded) {
            send_error(connection, "invalidMessage");
            return;
        }
        handle_command(connection, std::move(*decoded));
    } else {
        send_error(connection, "invalidMessage");
    }
}

void LocalHost::handle_hello(Id connection, const Json& message) {
    int version = 0;
    const Json* declared = field(message, "version");
    if (!declared || !read_integer(*declared, version)) {
        send_error(connection, "invalidMessage");
        return;
    }
    if (version != kProtocolV1 && version != kProtocolV2) {
        refuse_version(connection, "refused an unknown wire version");
        return;
    }
    if (version == kProtocolV1 && options_.scenario != Scenario::fixture) {
        // v1 cannot express the expedition phases, loadout, boss flag or exit; the fixture
        // scenario keeps it only for the first-delivery regressions.
        refuse_version(connection, "refused protocol v1 on an expedition host; announce version 2");
        return;
    }

    // Superseding a session clears the held direction and the queued input of the session
    // it replaces, and the active run continues untouched.
    drop_active_session();

    SessionState state;
    state.session.id = next_session_++;
    state.session.acknowledged = 0;
    state.session.revision = 0;
    state.version = version;
    state.connection = connection;
    const Id session_id = state.session.id;
    sessions_[session_id] = std::move(state);
    active_session_ = session_id;
    active_connection_ = connection;

    // hello always starts from a full baseline: revision 1, ack 0.
    publish(simulation_.view(), true);
    log_line("session " + std::to_string(session_id) + " started on connection " +
             std::to_string(connection));
}

void LocalHost::handle_resync(Id connection, const Json& message) {
    Id session = 0;
    const Json* declared = field(message, "session");
    if (!declared || !read_identifier(*declared, session, false)) {
        send_error(connection, "invalidMessage");
        return;
    }
    if (active_session_ == 0 || session != active_session_ || connection != active_connection_) {
        return;
    }
    // A resync is answered immediately from the last committed tick.
    publish(simulation_.view(), true);
}

void LocalHost::handle_command(Id connection, QueuedCommand command) {
    if (active_session_ == 0 || connection != active_connection_) return;
    const auto session = sessions_.find(active_session_);
    if (session == sessions_.end()) return;

    SessionState& state = session->second;
    if (command.session != state.session.id) return;
    // v1 has no economy or abilities, so a v2-only intent is refused there exactly like an
    // unknown kind and the v1 contract stays unchanged.
    if (state.version < kProtocolV2 &&
        (std::holds_alternative<BuyOffer>(command.command) ||
         std::holds_alternative<UseAbility>(command.command) ||
         std::holds_alternative<PickUpLoot>(command.command) ||
         std::holds_alternative<CampaignAction>(command.command))) {
        send_error(connection, "invalidMessage");
        return;
    }
    if (command.sequence <= state.last_accepted_sequence) return; // duplicate or out of order
    if (command.run_id != last_view_.run_id) return;              // wrong run for this phase

    state.last_accepted_sequence = command.sequence;
    state.pending.push_back(std::move(command));
}

void LocalHost::handle_closed(Id connection) {
    // A superseded socket closing later must leave the new session and its input intact.
    if (connection != active_connection_ || active_session_ == 0) return;
    log_line("connection " + std::to_string(connection) + " closed; session " +
             std::to_string(active_session_) + " released");
    drop_active_session();
}

void LocalHost::drop_active_session() {
    if (active_session_ == 0) return;
    // Releases the retained movement direction on the simulation thread without a tick.
    simulation_.clear_input();
    const auto session = sessions_.find(active_session_);
    if (session != sessions_.end()) {
        session->second.pending.clear();
        sessions_.erase(session);
    }
    active_session_ = 0;
    active_connection_ = 0;
}

void LocalHost::publish(const GameView& current, bool force_baseline, bool clock_frozen) {
    if (active_session_ == 0) return;
    const auto session = sessions_.find(active_session_);
    if (session == sessions_.end()) return;

    SessionState& state = session->second;
    const bool baseline_reset = force_baseline || state.force_baseline ||
                                !state.session.last_sent ||
                                static_fields_changed(*state.session.last_sent, current);
    state.force_baseline = false;

    // Pausing stops simulation ticks but lab results and control changes still reach the page.
    const Publication publication = clock_frozen && !baseline_reset
        ? (state.session.last_sent->campaign_view != current.campaign_view ? Publication::delta : Publication::none)
        : choose_publication(current.tick, baseline_reset);
    if (publication == Publication::none) return;

    const Id revision = state.session.revision + 1;
    // A delta that would need a baseline the client does not hold (a floor transition always
    // lands here) is upgraded to a snapshot by the encoder.
    const std::string message =
        encode_publication(state.session, current, revision, state.version, publication);
    const Outbox::EnqueueResult sent =
        send_to(state.connection, message, options_.outbound_backlog);
    if (sent == Outbox::EnqueueResult::overflow) {
        // A client that stopped reading lost its ordered backlog; the run is untouched and
        // the next publication rebuilds the session from a full baseline.
        state.force_baseline = true;
        log_line("slow client: dropped its queued backlog; the next publication is a snapshot");
        return;
    }
    if (sent != Outbox::EnqueueResult::accepted) {
        // The transport refused the message: keep the baseline for the next attempt.
        state.force_baseline = true;
        return;
    }
    state.session.revision = revision;
    state.session.last_sent = current;
}

// The service thread writes the registry and the owner reads it; every lookup takes the lock
// and returns the shared queue, so a close cannot invalidate it mid-publish.
std::shared_ptr<Outbox> LocalHost::outbox_for(Id connection) {
    std::lock_guard<std::mutex> lock(transport_.registry.mutex);
    const auto found = transport_.registry.outboxes.find(connection);
    return found == transport_.registry.outboxes.end() ? nullptr : found->second;
}

Outbox::EnqueueResult LocalHost::send_to(Id connection, const std::string& message,
                                         std::size_t limit) {
    const std::shared_ptr<Outbox> outbox = outbox_for(connection);
    if (!outbox) return Outbox::EnqueueResult::closed;
    const Outbox::EnqueueResult result = outbox->enqueue(message, limit);
    if (result == Outbox::EnqueueResult::accepted) wake_transport_ = true;
    return result;
}

void LocalHost::send_error(Id connection, const char* code) {
    Json message;
    message["type"] = "error";
    message["code"] = code;
    send_to(connection, message.dump(), 0);
    wake_transport_ = true;
}

void LocalHost::refuse_version(Id connection, const char* reason) {
    send_error(connection, "unsupportedVersion");
    // Close only after the error was written, so the client reads the code instead of a
    // dropped socket.
    if (const std::shared_ptr<Outbox> outbox = outbox_for(connection)) {
        outbox->request_close_after_flush();
        lws_cancel_service(transport_.context);
    }
    log_line(reason);
}

#endif
} // namespace

// ---------------------------------------------------------------------------------------
// Public wire contract
// ---------------------------------------------------------------------------------------

Publication choose_publication(Id tick, bool baseline_reset) {
    if (baseline_reset) return Publication::snapshot;
    if (tick != 0 && tick % kPublicationDivisor == 0) return Publication::delta;
    return Publication::none;
}

std::optional<QueuedCommand> decode_command(const std::string& json) {
    const Json message = Json::parse(json, nullptr, false);
    if (message.is_discarded() || !message.is_object()) return std::nullopt;
    return decode_command_message(message);
}

std::string encode_snapshot(const HostSession& session, const GameView& current, Id revision) {
    return snapshot_message(session, current, revision, kProtocolV1).dump();
}

std::string encode_snapshot_v2(const HostSession& session, const GameView& current,
                               Id revision) {
    return snapshot_message(session, current, revision, kProtocolV2).dump();
}

std::string encode_delta(const HostSession& session, const GameView& current, Id revision) {
    if (!delta_is_safe(session, current)) return {};
    return delta_message(session, current, revision, kProtocolV1).dump();
}

std::string encode_delta_v2(const HostSession& session, const GameView& current, Id revision) {
    if (!delta_is_safe(session, current)) return {};
    return delta_message(session, current, revision, kProtocolV2).dump();
}

#ifndef DCDC_WASM
void run_local_host(Simulation& simulation, const HostOptions& options) {
    host::reset_shutdown();
    LocalHost local(simulation, options);
    local.serve(options.port);
}
#endif

} // namespace dcdc
