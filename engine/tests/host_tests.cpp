// Host checks for the first playable slice.
//
// Two layers:
//   * The wire codec is compared with contracts/first-slice.json, the shared fixture.
//   * The real loopback endpoint is driven by a real libwebsockets client against an
//     injected Simulation double, so the host path runs without the engine core.

#include "connection.hpp"
#include "host_control.hpp"
#include "metaprogression.hpp"
#include "run.hpp"
#include "test_arena.hpp"
#include "test_navigation.hpp"

#include <libwebsockets.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
using test_socket = SOCKET;
constexpr test_socket kInvalidTestSocket = INVALID_SOCKET;
void close_test_socket(test_socket socket) { closesocket(socket); }
#else
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using test_socket = int;
constexpr test_socket kInvalidTestSocket = -1;
void close_test_socket(test_socket socket) { ::close(socket); }
#endif

namespace {

using Json = nlohmann::ordered_json;
using Clock = std::chrono::steady_clock;

int g_failures = 0;

void check(bool condition, const std::string& what) {
    std::cout << (condition ? "  ok   " : "  FAIL ") << what << "\n";
    if (!condition) ++g_failures;
}

// ---------------------------------------------------------------------------------------
// Simulation double: the reference fixture behavior of docs/parallel-start.md, without the
// engine core. Counters are atomic so the checks can read them from the test thread.
// ---------------------------------------------------------------------------------------

class DoubleSimulation final : public dcdc::Simulation {
public:
    void step(const std::vector<dcdc::Command>& commands) override {
        ++tick_;
        for (const dcdc::Command& command : commands) {
            consumed_.fetch_add(1);
            if (const auto* selection = std::get_if<dcdc::SelectCharacter>(&command)) {
                if (phase_ == dcdc::Phase::running) continue;
                if (selection->definition != "wanderer") continue;
                phase_ = dcdc::Phase::running;
                player_x_ = 1;
                player_y_ = 1;
                direction_ = {0, 0};
            } else if (const auto* movement = std::get_if<dcdc::SetMovement>(&command)) {
                if (phase_ != dcdc::Phase::running) continue;
                direction_ = *movement;
            }
        }
        if (phase_ == dcdc::Phase::running && tick_ % 6 == 0) attempt_move();
    }

    void clear_input() override {
        direction_ = {0, 0};
        clears_.fetch_add(1);
    }

    dcdc::GameView view() const override {
        dcdc::GameView view;
        view.tick = tick_;
        view.characters = {"wanderer"};
        if (phase_ != dcdc::Phase::running) {
            view.phase = dcdc::Phase::selection;
            return view;
        }
        view.phase = dcdc::Phase::running;
        view.run_id = 1;
        view.floor_id = 1;
        view.floor = dcdc::FloorView{{"#####", "#...#", "#.#.#", "#...#", "#####"}};
        view.player_id = 1;
        view.entities = {
            dcdc::ActorView{1, dcdc::ActorKind::player, "wanderer", player_x_, player_y_, 10},
            dcdc::ActorView{2, dcdc::ActorKind::enemy, "sentinel", 3, 1, 5},
        };
        return view;
    }

    int consumed() const { return consumed_.load(); }
    int clears() const { return clears_.load(); }

private:
    void attempt_move() {
        const int target_x = player_x_ + direction_.dx;
        const int target_y = player_y_ + direction_.dy;
        const std::vector<std::string> rows{"#####", "#...#", "#.#.#", "#...#", "#####"};
        if (target_y < 0 || static_cast<std::size_t>(target_y) >= rows.size()) return;
        const std::string& row = rows[static_cast<std::size_t>(target_y)];
        if (target_x < 0 || static_cast<std::size_t>(target_x) >= row.size()) return;
        if (row[static_cast<std::size_t>(target_x)] == '#') return;
        if (target_x == 3 && target_y == 1) return; // sentinel occupies the tile
        player_x_ = target_x;
        player_y_ = target_y;
    }

    dcdc::Id tick_ = 0;
    dcdc::Phase phase_ = dcdc::Phase::selection;
    int player_x_ = 0;
    int player_y_ = 0;
    dcdc::SetMovement direction_{0, 0};
    std::atomic<int> consumed_{0};
    std::atomic<int> clears_{0};
};

// ---------------------------------------------------------------------------------------
// Expedition double: the v2 rules of docs/protocol-v2.md on a hand-built two-floor map, so
// the host can be driven through combat, a loadout switch, a boss kill, a floor change and a
// win without the engine core. Damage is the weapon damage plus the catalogue's keen_edge
// bonus, and an attack only lands on a live enemy the active weapon can reach.
// ---------------------------------------------------------------------------------------

class ExpeditionDouble final : public dcdc::Simulation {
public:
    void step(const std::vector<dcdc::Command>& commands) override {
        ++tick_;
        for (const dcdc::Command& command : commands) {
            consumed_.fetch_add(1);
            if (const auto* selection = std::get_if<dcdc::SelectCharacter>(&command)) {
                if (phase_ != dcdc::Phase::selection || selection->definition != "wanderer") continue;
                start_run();
            } else if (const auto* movement = std::get_if<dcdc::SetMovement>(&command)) {
                if (phase_ != dcdc::Phase::running) continue;
                direction_ = *movement;
            } else if (const auto* attack = std::get_if<dcdc::AttackAt>(&command)) {
                if (phase_ != dcdc::Phase::running) continue;
                attack_at(attack->dx, attack->dy);
            } else if (const auto* weapon = std::get_if<dcdc::SelectWeapon>(&command)) {
                if (phase_ != dcdc::Phase::running) continue;
                if (weapon->slot < weapons_.size()) active_slot_ = static_cast<int>(weapon->slot);
            } else if (std::get_if<dcdc::AdvanceFloor>(&command)) {
                if (phase_ != dcdc::Phase::running || !exit_available_) continue;
                advance_floor();
            }
        }
        for (unsigned& cooldown : cooldowns_) {
            if (cooldown > 0) --cooldown;
        }
        if (phase_ == dcdc::Phase::running && tick_ % 6 == 0) attempt_move();
    }

    void clear_input() override {
        direction_ = {0, 0};
        clears_.fetch_add(1);
    }

    dcdc::GameView view() const override {
        dcdc::GameView view;
        view.tick = tick_;
        view.phase = phase_;
        view.characters = {"wanderer"};
        if (phase_ == dcdc::Phase::selection) return view;

        view.run_id = 1;
        view.floor_id = floor_id_;
        view.floor = dcdc::FloorView{rows_};
        view.player_id = 1;
        dcdc::ActorView player{1, dcdc::ActorKind::player, "wanderer", player_x_, player_y_, player_hp_};
        player.boss = false;
        view.entities.push_back(player);
        for (const Enemy& enemy : enemies_) {
            dcdc::ActorView actor{enemy.id, dcdc::ActorKind::enemy, enemy.definition, enemy.x,
                                  enemy.y, enemy.hp};
            actor.boss = enemy.boss;
            view.entities.push_back(actor);
        }
        for (std::size_t index = 0; index < weapons_.size(); ++index) {
            dcdc::WeaponView weapon;
            weapon.slot = static_cast<unsigned>(index);
            weapon.definition = weapons_[index].definition;
            weapon.kind = weapons_[index].kind;
            weapon.damage = weapons_[index].damage;
            weapon.range = weapons_[index].range;
            weapon.cooldown_ticks = weapons_[index].cadence;
            view.weapons.push_back(weapon);
        }
        view.active_weapon_slot = active_slot_;
        view.player_health = player_hp_;
        view.ticks_until_attack = ticks_until_attack();
        view.exit_available = exit_available_;
        return view;
    }

    int consumed() const { return consumed_.load(); }
    int clears() const { return clears_.load(); }
    dcdc::Id tick() const { return tick_; }

private:
    struct Weapon {
        std::string definition;
        dcdc::WeaponKind kind;
        int damage;
        int range;
        unsigned cadence;
    };

    struct Enemy {
        dcdc::Id id;
        std::string definition;
        bool boss;
        int x;
        int y;
        int hp;
    };

    void start_run() {
        phase_ = dcdc::Phase::running;
        floor_id_ = 1;
        rows_ = {"#####", "#...#", "#.#.#", "#...#", "#####"};
        player_x_ = 1;
        player_y_ = 1;
        player_hp_ = 10;
        weapons_ = {
            Weapon{"blade", dcdc::WeaponKind::melee, 3, 1, 12},
            Weapon{"wand", dcdc::WeaponKind::ranged, 2, 5, 18},
        };
        cooldowns_ = {0, 0};
        active_slot_ = 0;
        enemies_ = {
            Enemy{2, "sentinel", false, 3, 1, 5},
            Enemy{3, "warden", true, 2, 1, 16},
        };
        exit_available_ = false;
        direction_ = {0, 0};
    }

    void advance_floor() {
        if (floor_id_ == 1) {
            floor_id_ = 2;
            rows_ = {"######", "#....#", "#.##.#", "#....#", "######"};
            player_x_ = 1;
            player_y_ = 1;
            enemies_ = {
                Enemy{4, "warden", true, 3, 1, 16},
                Enemy{5, "sentinel", false, 2, 1, 5},
            };
            exit_available_ = false;
            direction_ = {0, 0};
            return;
        }
        // The second floor's boss is already down and the player took the exit.
        phase_ = dcdc::Phase::victory;
        enemies_.clear();
        exit_available_ = false;
    }

    unsigned ticks_until_attack() const {
        if (active_slot_ < 0 || static_cast<std::size_t>(active_slot_) >= cooldowns_.size()) {
            return 0;
        }
        return cooldowns_[static_cast<std::size_t>(active_slot_)];
    }

    bool solid(int x, int y) const {
        if (y < 0 || static_cast<std::size_t>(y) >= rows_.size()) return true;
        const std::string& row = rows_[static_cast<std::size_t>(y)];
        if (x < 0 || static_cast<std::size_t>(x) >= row.size()) return true;
        return row[static_cast<std::size_t>(x)] == '#';
    }

    const Enemy* enemy_at(int x, int y) const {
        for (const Enemy& enemy : enemies_) {
            if (enemy.x == x && enemy.y == y) return &enemy;
        }
        return nullptr;
    }

    void attack_at(int dx, int dy) {
        if (std::abs(dx) + std::abs(dy) != 1) return;
        if (active_slot_ < 0 || static_cast<std::size_t>(active_slot_) >= weapons_.size()) return;
        if (cooldowns_[static_cast<std::size_t>(active_slot_)] > 0) return;

        const Weapon& weapon = weapons_[static_cast<std::size_t>(active_slot_)];
        dcdc::Id target = 0;
        for (int step = 1; step <= weapon.range; ++step) {
            const int x = player_x_ + dx * step;
            const int y = player_y_ + dy * step;
            if (solid(x, y)) break;
            if (const Enemy* hit = enemy_at(x, y)) {
                target = hit->id;
                break;
            }
        }
        if (target == 0) return;

        cooldowns_[static_cast<std::size_t>(active_slot_)] = weapon.cadence;
        const auto found = std::find_if(enemies_.begin(), enemies_.end(),
                                        [target](const Enemy& enemy) { return enemy.id == target; });
        if (found == enemies_.end()) return;
        found->hp -= weapon.damage + 2; // keen_edge from the catalogue
        if (found->hp > 0) return;
        const bool boss = found->boss;
        enemies_.erase(found);
        if (boss) exit_available_ = true;
    }

    void attempt_move() {
        const int x = player_x_ + direction_.dx;
        const int y = player_y_ + direction_.dy;
        if (solid(x, y) || enemy_at(x, y) != nullptr) return;
        player_x_ = x;
        player_y_ = y;
    }

    dcdc::Id tick_ = 0;
    dcdc::Phase phase_ = dcdc::Phase::selection;
    dcdc::Id floor_id_ = 0;
    std::vector<std::string> rows_;
    int player_x_ = 0;
    int player_y_ = 0;
    int player_hp_ = 10;
    std::vector<Weapon> weapons_;
    std::vector<unsigned> cooldowns_;
    int active_slot_ = -1;
    std::vector<Enemy> enemies_;
    bool exit_available_ = false;
    dcdc::SetMovement direction_{0, 0};
    std::atomic<int> consumed_{0};
    std::atomic<int> clears_{0};
};

// ---------------------------------------------------------------------------------------
// Real WebSocket client on loopback, backed by libwebsockets like the host.
// ---------------------------------------------------------------------------------------

class TestClient {
public:
    TestClient() {
        lws_context_creation_info info;
        std::memset(&info, 0, sizeof(info));
        info.port = CONTEXT_PORT_NO_LISTEN;
        info.protocols = protocols_;
        info.gid = -1;
        info.uid = -1;
        context_ = lws_create_context(&info);
        if (context_) {
            shared_.context = context_;
            thread_ = std::thread([this] { service_loop(); });
        }
    }

    ~TestClient() { close(); }

    TestClient(const TestClient&) = delete;
    TestClient& operator=(const TestClient&) = delete;

    bool connect(std::uint16_t port, int timeout_ms = 3000) {
        if (!context_) return false;
        {
            std::lock_guard<std::mutex> lock(shared_.mutex);
            shared_.port = port;
            shared_.connect_requested = true;
        }
        lws_cancel_service(context_);
        std::unique_lock<std::mutex> lock(shared_.mutex);
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        shared_.cv.wait_until(lock, deadline,
                              [this] { return shared_.connected || shared_.closed; });
        return shared_.connected;
    }

    bool send(const Json& message) {
        if (!context_) return false;
        {
            std::lock_guard<std::mutex> lock(shared_.mutex);
            if (shared_.closed) return false;
            shared_.outgoing.push_back(message.dump());
        }
        lws_cancel_service(context_);
        return true;
    }

    // Raw payloads let the checks send text the JSON codec must reject.
    bool send_raw(const std::string& text) {
        if (!context_) return false;
        {
            std::lock_guard<std::mutex> lock(shared_.mutex);
            if (shared_.closed) return false;
            shared_.outgoing.push_back(text);
        }
        lws_cancel_service(context_);
        return true;
    }

    std::optional<Json> receive(int timeout_ms) {
        std::unique_lock<std::mutex> lock(shared_.mutex);
        if (!shared_.cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                 [this] { return !shared_.incoming.empty(); })) {
            return std::nullopt;
        }
        std::string text = std::move(shared_.incoming.front());
        shared_.incoming.pop_front();
        const Json parsed = Json::parse(text, nullptr, false);
        if (parsed.is_discarded()) return std::nullopt;
        // Track the newest revision this client has read. A delta's baseRevision is the host's
        // last sent revision, which is exactly this value when messages are consumed in order;
        // caching a revision from an older message races the every-third-tick cadence.
        if (parsed.is_object() && parsed.contains("revision") &&
            parsed["revision"].is_number_integer()) {
            previous_revision_ = last_revision_;
            last_revision_ = parsed["revision"].get<long long>();
        }
        return parsed;
    }

    std::optional<Json> receive_matching(const std::function<bool(const Json&)>& predicate,
                                         int timeout_ms) {
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
        for (;;) {
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - Clock::now());
            if (remaining.count() <= 0) return std::nullopt;
            std::optional<Json> message = receive(static_cast<int>(remaining.count()));
            if (!message) return std::nullopt;
            if (predicate(*message)) return message;
        }
    }

    // The newest revision this client has actually read, updated by every receive, and the one
    // read immediately before it: a delta's baseRevision names that previous publication.
    long long last_revision() const { return last_revision_; }
    long long previous_revision() const { return previous_revision_; }

    bool wait_closed(int timeout_ms) {
        std::unique_lock<std::mutex> lock(shared_.mutex);
        return shared_.cv.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                   [this] { return shared_.closed; });
    }

    void close() {
        running_.store(false);
        if (context_) lws_cancel_service(context_);
        if (thread_.joinable()) thread_.join();
        if (context_) {
            lws_context_destroy(context_);
            context_ = nullptr;
            shared_.context = nullptr;
        }
    }

private:
    struct Shared {
        std::mutex mutex;
        std::condition_variable cv;
        std::deque<std::string> incoming;
        std::deque<std::string> outgoing;
        std::string fragments;
        bool connect_requested = false;
        bool connected = false;
        bool closed = false;
        std::uint16_t port = 0;
        // Service thread only.
        lws_context* context = nullptr;
        lws* wsi = nullptr;
        bool connect_started = false;
    };

    static int callback(lws* wsi, lws_callback_reasons reason, void* user, void* in,
                        std::size_t len) {
        Shared* shared = t_shared;
        if (!shared) return 0;
        switch (reason) {
        case LWS_CALLBACK_CLIENT_CONNECTION_ERROR: {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->closed = true;
            shared->cv.notify_all();
            return 0;
        }
        case LWS_CALLBACK_CLIENT_ESTABLISHED: {
            shared->wsi = wsi;
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                shared->connected = true;
                shared->cv.notify_all();
            }
            if (!shared->outgoing.empty()) lws_callback_on_writable(wsi);
            return 0;
        }
        case LWS_CALLBACK_CLIENT_RECEIVE: {
            if (lws_frame_is_binary(wsi)) return 0;
            if (lws_is_first_fragment(wsi)) shared->fragments.clear();
            shared->fragments.append(static_cast<const char*>(in), len);
            if (!lws_is_final_fragment(wsi)) return 0;
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                shared->incoming.push_back(std::move(shared->fragments));
                shared->fragments.clear();
                shared->cv.notify_all();
            }
            return 0;
        }
        case LWS_CALLBACK_CLIENT_WRITEABLE: {
            std::string message;
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                if (shared->outgoing.empty()) return 0;
                message = std::move(shared->outgoing.front());
                shared->outgoing.pop_front();
            }
            std::vector<unsigned char> buffer(LWS_PRE + message.size());
            std::memcpy(buffer.data() + LWS_PRE, message.data(), message.size());
            if (lws_write(wsi, buffer.data() + LWS_PRE, message.size(), LWS_WRITE_TEXT) <
                static_cast<int>(message.size())) {
                return -1;
            }
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                if (!shared->outgoing.empty()) lws_callback_on_writable(wsi);
            }
            return 0;
        }
        case LWS_CALLBACK_CLIENT_CLOSED: {
            shared->wsi = nullptr;
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->closed = true;
            shared->cv.notify_all();
            return 0;
        }
        case LWS_CALLBACK_EVENT_WAIT_CANCELLED: {
            std::uint16_t port = 0;
            bool requested = false;
            bool has_pending = false;
            {
                std::lock_guard<std::mutex> lock(shared->mutex);
                port = shared->port;
                requested = shared->connect_requested;
                has_pending = !shared->outgoing.empty();
            }
            if (requested && !shared->connect_started && shared->context) {
                shared->connect_started = true;
                lws_client_connect_info connect_info;
                std::memset(&connect_info, 0, sizeof(connect_info));
                connect_info.context = shared->context;
                connect_info.address = "127.0.0.1";
                connect_info.port = port;
                connect_info.path = "/";
                connect_info.host = "127.0.0.1";
                connect_info.origin = "http://127.0.0.1";
                connect_info.protocol = "dcdc";
                connect_info.ietf_version_or_minus_one = -1;
                shared->wsi = lws_client_connect_via_info(&connect_info);
            }
            if (has_pending && shared->wsi) lws_callback_on_writable(shared->wsi);
            return 0;
        }
        default:
            return 0;
        }
    }

    void service_loop() {
        t_shared = &shared_;
        while (running_.load(std::memory_order_relaxed)) {
            lws_service(context_, 0);
        }
        t_shared = nullptr;
    }

    static thread_local Shared* t_shared;

    lws_protocols protocols_[2] = {
        {"dcdc", &TestClient::callback, 0, 4096, 0, nullptr, 0},
        LWS_PROTOCOL_LIST_TERM,
    };
    Shared shared_;
    lws_context* context_ = nullptr;
    std::thread thread_;
    std::atomic<bool> running_{true};
    long long last_revision_ = 0;
    long long previous_revision_ = 0;
};

thread_local TestClient::Shared* TestClient::t_shared = nullptr;

// ---------------------------------------------------------------------------------------
// Fixture
// ---------------------------------------------------------------------------------------

std::string read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

dcdc::GameView selection_view() {
    dcdc::GameView view;
    view.phase = dcdc::Phase::selection;
    view.tick = 0;
    view.characters = {"wanderer"};
    return view;
}

dcdc::GameView running_view(dcdc::Id tick, int player_x) {
    dcdc::GameView view;
    view.phase = dcdc::Phase::running;
    view.tick = tick;
    view.run_id = 1;
    view.floor_id = 1;
    view.floor = dcdc::FloorView{{"#####", "#...#", "#.#.#", "#...#", "#####"}};
    view.player_id = 1;
    view.characters = {"wanderer"};
    view.entities = {
        dcdc::ActorView{1, dcdc::ActorKind::player, "wanderer", player_x, 1, 10},
        dcdc::ActorView{2, dcdc::ActorKind::enemy, "sentinel", 3, 1, 5},
    };
    return view;
}

Json parse(const std::string& text) { return Json::parse(text, nullptr, false); }

// A command envelope the wire decoder must refuse.
bool command_rejected(const Json& message) {
    return !dcdc::decode_command(message.dump()).has_value();
}

// ---------------------------------------------------------------------------------------
// Codec checks against the shared fixture and the command rules
// ---------------------------------------------------------------------------------------

void run_codec_tests(const Json& fixture) {
    std::cout << "wire codec\n";

    check(dcdc::choose_publication(0, false) == dcdc::Publication::none,
          "tick 0 publishes nothing without a baseline reset");
    check(dcdc::choose_publication(2, false) == dcdc::Publication::none,
          "tick 2 publishes nothing");
    check(dcdc::choose_publication(3, false) == dcdc::Publication::delta,
          "every third completed tick publishes a delta");
    check(dcdc::choose_publication(9, false) == dcdc::Publication::delta,
          "the cadence continues at tick 9");
    check(dcdc::choose_publication(4, true) == dcdc::Publication::snapshot,
          "a baseline reset publishes a snapshot immediately");

    // Fixture comparison: encode the same state the fixture describes.
    dcdc::HostSession session;
    session.id = 1;
    session.acknowledged = 0;
    session.revision = 0;
    check(parse(dcdc::encode_snapshot(session, selection_view(), 1)) == fixture["selection"],
          "selection snapshot matches contracts/first-slice.json");

    session.acknowledged = 1;
    check(parse(dcdc::encode_snapshot(session, running_view(1, 1), 2)) == fixture["running"],
          "running snapshot matches the fixture");

    dcdc::HostSession delivery = session;
    delivery.acknowledged = 2;
    delivery.revision = 2;
    delivery.last_sent = running_view(1, 1);
    check(parse(dcdc::encode_delta(delivery, running_view(3, 1), 3)) == fixture["beforeMove"],
          "unchanged delta matches the fixture and names its base revision");

    delivery.revision = 3;
    delivery.last_sent = running_view(3, 1);
    check(parse(dcdc::encode_delta(delivery, running_view(6, 2), 4)) == fixture["moved"],
          "movement delta carries the complete changed actor record");

    check(parse(dcdc::encode_snapshot(delivery, running_view(6, 2), 5)) == fixture["recovered"],
          "recovered snapshot matches the fixture");

    dcdc::HostSession no_baseline;
    no_baseline.id = 1;
    check(dcdc::encode_delta(no_baseline, running_view(6, 2), 1).empty(),
          "no delta is produced without a delivered baseline");

    // Command decoding.
    const Json select = fixture["select"];
    Json unsafe_sequence = select;
    unsafe_sequence["seq"] = 9007199254740992ULL;
    check(!dcdc::decode_command(unsafe_sequence.dump()), "reject sequence outside JSON-safe range");
    const auto decoded_select = dcdc::decode_command(select.dump());
    check(decoded_select.has_value() && decoded_select->session == 1 &&
              decoded_select->sequence == 1 && !decoded_select->run_id &&
              std::holds_alternative<dcdc::SelectCharacter>(decoded_select->command) &&
              std::get<dcdc::SelectCharacter>(decoded_select->command).definition == "wanderer",
          "the fixture select command decodes");

    const auto decoded_move = dcdc::decode_command(fixture["move"].dump());
    check(decoded_move.has_value() && decoded_move->run_id == 1 &&
              decoded_move->sequence == 2 &&
              std::holds_alternative<dcdc::SetMovement>(decoded_move->command) &&
              std::get<dcdc::SetMovement>(decoded_move->command).dx == 1,
          "the fixture movement command decodes");

    check(command_rejected(Json{{"type", "command"}, {"session", 1}, {"runId", nullptr},
                        {"intent", {{"kind", "selectCharacter"}, {"definition", "wanderer"}}}}),
          "a command without a sequence is rejected");
    check(command_rejected(Json{{"type", "command"}, {"session", 1}, {"runId", nullptr}, {"seq", 0},
                        {"intent", {{"kind", "selectCharacter"}, {"definition", "wanderer"}}}}),
          "sequence numbers start at one");
    check(command_rejected(Json{{"type", "command"}, {"session", 0}, {"runId", nullptr}, {"seq", 1},
                        {"intent", {{"kind", "selectCharacter"}, {"definition", "wanderer"}}}}),
          "a session id of zero is rejected");
    check(command_rejected(Json{{"type", "command"}, {"session", 1}, {"runId", 1}, {"seq", 1},
                        {"intent", {{"kind", "setMovement"}, {"dx", 1}, {"dy", 1}}}}),
          "diagonal movement is rejected");
    check(command_rejected(Json{{"type", "command"}, {"session", 1}, {"runId", 1}, {"seq", 1},
                        {"intent", {{"kind", "setMovement"}, {"dx", 2}, {"dy", 0}}}}),
          "movement beyond one tile is rejected");
    check(command_rejected(Json{{"type", "command"}, {"session", 1}, {"runId", 1}, {"seq", 1},
                        {"intent", {{"kind", "setMovement"}, {"dx", 0.5}, {"dy", 0}}}}),
          "fractional movement is rejected");
    check(command_rejected(Json{{"type", "command"}, {"session", 1}, {"runId", 1}, {"seq", 1},
                        {"intent", {{"kind", "attack"}}}}),
          "an unknown intent kind is rejected");
    check(command_rejected(parse("{not json")), "malformed JSON is rejected");
    check(dcdc::decode_command(fixture["hello"].dump()) == std::nullopt,
          "a hello is not a command");
}

// ---------------------------------------------------------------------------------------
// Live endpoint checks
// ---------------------------------------------------------------------------------------

// A port this process can listen on. The scan starts at a per-run offset so two runs at once do
// not both settle on the first candidate, and it asks for a listen because bind alone also
// succeeds against a host that already holds the port with SO_REUSEADDR.
std::uint16_t pick_free_port() {
    const int spread = static_cast<int>(Clock::now().time_since_epoch().count() % 120);
    for (int step = 0; step < 120; ++step) {
        const std::uint16_t port = static_cast<std::uint16_t>(18765 + (spread + step) % 120);
        const test_socket candidate = ::socket(AF_INET, SOCK_STREAM, 0);
        if (candidate == kInvalidTestSocket) break;
        sockaddr_in address;
        std::memset(&address, 0, sizeof(address));
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const bool bound =
            ::bind(candidate, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
        const bool free = bound && ::listen(candidate, 1) == 0;
        close_test_socket(candidate);
        if (free) return port;
    }
    return 18765;
}

// The endpoint and its service thread, started before the clients of the check and joined
// when the check leaves its scope.
class RunningHost {
public:
    RunningHost(dcdc::Simulation& simulation, const dcdc::HostOptions& options)
        : port_(options.port) {
        dcdc::host::reset_shutdown();
        thread_ = std::thread([&simulation, options] {
            try {
                dcdc::run_local_host(simulation, options);
            } catch (const std::exception& error) {
                std::cout << "  host failed: " << error.what() << "\n";
            }
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }

    ~RunningHost() {
        dcdc::host::request_shutdown();
        if (thread_.joinable()) thread_.join();
    }

    RunningHost(const RunningHost&) = delete;
    RunningHost& operator=(const RunningHost&) = delete;

    std::uint16_t port() const { return port_; }

private:
    std::uint16_t port_;
    std::thread thread_;
};

Json hello_message(int version) {
    return Json{{"type", "hello"}, {"version", version}};
}

Json select_message(dcdc::Id session, dcdc::Id sequence,
                    const std::string& definition = "wanderer") {
    return Json{{"type", "command"},
                {"session", session},
                {"runId", nullptr},
                {"seq", sequence},
                {"intent", {{"kind", "selectCharacter"}, {"definition", definition}}}};
}

Json movement_message(dcdc::Id session, dcdc::Id run_id, dcdc::Id sequence, int dx, int dy) {
    return Json{{"type", "command"},
                {"session", session},
                {"runId", run_id},
                {"seq", sequence},
                {"intent", {{"kind", "setMovement"}, {"dx", dx}, {"dy", dy}}}};
}

Json resync_message(dcdc::Id session) {
    return Json{{"type", "resync"}, {"session", session}};
}

const Json* actor_at(const Json& entities, dcdc::Id id) {
    for (const Json& actor : entities) {
        if (actor["id"] == id) return &actor;
    }
    return nullptr;
}

bool has_actor_position(const Json& message, dcdc::Id id, int x) {
    if (message["type"] != "delta") return false;
    const Json* actor = actor_at(message["upsert"], id);
    return actor != nullptr && (*actor)["x"] == x;
}

void run_live_tests() {
    std::cout << "live loopback endpoint\n";

    DoubleSimulation simulation;
    dcdc::HostOptions options;
    options.port = pick_free_port();
    RunningHost host(simulation, options);
    const std::uint16_t port = host.port();

    TestClient client;
    check(client.connect(port), "ws://127.0.0.1:" + std::to_string(port) + "/ accepts a client");

    // A gameplay command before hello must not reach the simulation.
    client.send(select_message(1, 1));
    client.send(hello_message(1));

    const auto selection = client.receive(3000);
    check(selection.has_value() && (*selection)["type"] == "snapshot",
          "hello is answered with a complete snapshot");
    if (selection) {
        check((*selection)["session"] == 1, "the first session is 1");
        check((*selection)["revision"] == 1 && (*selection)["ack"] == 0,
              "the first snapshot has revision 1 and ack 0");
        check((*selection)["phase"] == "selection", "the initial phase is selection");
        check((*selection)["runId"].is_null() && (*selection)["floorId"].is_null() &&
                  (*selection)["playerId"].is_null() && (*selection)["floor"].is_null(),
              "the selection view has no run, floor or player");
        check((*selection)["characters"] == Json::array({"wanderer"}),
              "the catalogue character is published");
        check((*selection)["entities"].empty(),
              "a command sent before hello is ignored; the selection view has no entities");
    }

    // Select. The reason it is accepted now is that hello opened the session.
    client.send(select_message(1, 1));
    const auto running = client.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    check(running.has_value(), "selecting the character publishes a running snapshot");
    if (running) {
        check((*running)["phase"] == "running", "the run starts on floor 1");
        check((*running)["runId"] == 1 && (*running)["floorId"] == 1 &&
                  (*running)["playerId"] == 1,
              "the running snapshot carries the run, floor and player ids");
        check((*running)["ack"] == 1, "the selection is acknowledged on the tick that consumed it");
        check((*running)["revision"] > 1, "a phase change advances the revision");
        check((*running)["floor"]["rows"] ==
                  Json::array({"#####", "#...#", "#.#.#", "#...#", "#####"}),
              "the reference floor is published as rows");
        const Json* player = actor_at((*running)["entities"], 1);
        const Json* sentinel = actor_at((*running)["entities"], 2);
        check(player && (*player)["definition"] == "wanderer" && (*player)["x"] == 1 &&
                  (*player)["y"] == 1 && (*player)["hp"] == 10,
              "the player starts at (1,1) with 10 HP");
        check(sentinel && (*sentinel)["kind"] == "enemy" && (*sentinel)["x"] == 3 &&
                  (*sentinel)["y"] == 1 && (*sentinel)["hp"] == 5,
              "the sentinel stands at (3,1) with 5 HP");
    }

    // Movement: deltas name their base revision and carry the changed actor.
    client.send(movement_message(1, 1, 2, 1, 0));
    const auto moved = client.receive_matching(
        [](const Json& message) { return has_actor_position(message, 1, 2); }, 4000);
    check(moved.has_value(), "moving right publishes the player at (2,1)");
    if (moved) {
        check((*moved)["upsert"].size() == 1, "a delta carries complete changed actor records");
        check((*moved)["remove"].empty(), "a delta with no removals sends an empty list");
        check((*moved)["baseRevision"] == client.previous_revision(),
              "the delta names the last sent revision as its base");
        check((*moved)["ack"] == 2, "the movement is acknowledged when it was consumed");
        check((*moved)["tick"].get<long long>() % 3 == 0,
              "deltas are published on the every-third-tick cadence");
    }

    // Duplicate sequences are ignored without touching game state.
    const int consumed_before = simulation.consumed();
    client.send(movement_message(1, 1, 2, 0, 1));
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    check(simulation.consumed() == consumed_before,
          "a duplicate sequence never reaches the simulation");

    // Resync answers with a fresh baseline.
    client.send(resync_message(1));
    const auto recovered = client.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    check(recovered.has_value(), "a resync request is answered with a snapshot");
    if (recovered) {
        check((*recovered)["runId"] == 1 && (*recovered)["phase"] == "running",
              "the resync keeps the active run");
        const Json* player = actor_at((*recovered)["entities"], 1);
        check(player && (*player)["x"] == 2, "the resync carries the current position");
        check((*recovered)["ack"] == 2, "the resync repeats the acknowledged sequence");
    }

    // Reconnection: a new session supersedes the old one and keeps the run.
    const int clears_before = simulation.clears();
    TestClient replacement;
    check(replacement.connect(port), "a second connection is accepted");
    replacement.send(hello_message(1));
    const auto second = replacement.receive(3000);
    check(second.has_value() && (*second)["session"] == 2,
          "a reconnection opens a new session");
    if (second) {
        check((*second)["revision"] == 1 && (*second)["ack"] == 0,
              "the new session starts again at revision 1 and ack 0");
        check((*second)["runId"] == 1, "the reconnection preserves the active run");
        const Json* player = actor_at((*second)["entities"], 1);
        check(player && (*player)["x"] == 2, "the new baseline shows the same position");
    }
    check(simulation.clears() == clears_before + 1,
          "superseding the session clears the retained direction exactly once");

    // The successor's input must survive the superseded socket closing later.
    replacement.send(movement_message(2, 1, 1, -1, 0));
    client.close();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    check(simulation.clears() == clears_before + 1,
          "a late close of the superseded socket does not clear the new session");
    const auto moved_back = replacement.receive_matching(
        [](const Json& message) { return has_actor_position(message, 1, 1); }, 4000);
    check(moved_back.has_value(),
          "input queued by the replacement session is still consumed after the old close");
    if (moved_back) {
        check((*moved_back)["ack"] == 1, "the new session acknowledges its own sequence");
    }

    // An incompatible protocol version is refused and closed. Version 2 is accepted by every
    // host (the fixture scenario speaks both wires); version 3 does not exist.
    TestClient outdated;
    check(outdated.connect(port), "a third connection is accepted");
    outdated.send(hello_message(3));
    const auto unsupported = outdated.receive(3000);
    check(unsupported.has_value() && (*unsupported)["type"] == "error" &&
              (*unsupported)["code"] == "unsupportedVersion",
          "an unsupported version receives an error");
    check(outdated.wait_closed(3000), "an unsupported version is disconnected");
    check(simulation.clears() == clears_before + 1,
          "refusing a version leaves the active session alone");

    replacement.close();
    outdated.close();
}

// ---------------------------------------------------------------------------------------
// Protocol v2: the expedition contract of contracts/expedition-v2.json
// ---------------------------------------------------------------------------------------

// Reference client applier: the rules of docs/protocol-v2.md the browser enforces. A delta is
// applied only on its own session, run, floor and base revision.
std::optional<Json> apply_reference_delta(const Json& baseline, const Json& delta) {
    if (baseline["type"] != "snapshot" || delta["type"] != "delta") return std::nullopt;
    if (delta["session"] != baseline["session"]) return std::nullopt;
    if (delta["runId"] != baseline["runId"]) return std::nullopt;
    if (delta["floorId"] != baseline["floorId"]) return std::nullopt;
    if (delta["baseRevision"] != baseline["revision"]) return std::nullopt;
    if (delta["revision"].get<long long>() <= baseline["revision"].get<long long>()) {
        return std::nullopt;
    }

    Json next = baseline;
    next["tick"] = delta["tick"];
    next["revision"] = delta["revision"];
    if (delta["ack"].get<long long>() > baseline["ack"].get<long long>()) next["ack"] = delta["ack"];
    if (delta.contains("view") && delta["view"].is_object()) {
        for (auto& entry : delta["view"].items()) next[entry.key()] = entry.value();
    }

    std::set<long long> removed;
    for (const Json& id : delta["remove"]) removed.insert(id.get<long long>());
    std::map<long long, Json> incoming;
    for (const Json& actor : delta["upsert"]) incoming[actor["id"].get<long long>()] = actor;

    Json entities = Json::array();
    for (const Json& actor : next["entities"]) {
        const long long id = actor["id"].get<long long>();
        if (removed.count(id)) continue;
        const auto found = incoming.find(id);
        if (found != incoming.end()) {
            entities.push_back(found->second);
            incoming.erase(found);
        } else {
            entities.push_back(actor);
        }
    }
    for (const auto& entry : incoming) entities.push_back(entry.second);
    next["entities"] = entities;
    return next;
}

dcdc::HostSession v2_session(dcdc::Id acknowledged, dcdc::Id revision) {
    dcdc::HostSession session;
    session.id = 1;
    session.acknowledged = acknowledged;
    session.revision = revision;
    return session;
}

dcdc::ActorView expedition_actor(dcdc::Id id, dcdc::ActorKind kind, const char* definition,
                                 int x, int y, int hp, bool boss) {
    dcdc::ActorView actor{id, kind, definition, x, y, hp};
    actor.boss = boss;
    return actor;
}

std::vector<dcdc::WeaponView> expedition_weapons() {
    dcdc::WeaponView blade;
    blade.slot = 0;
    blade.item_id = 1;
    blade.definition = "blade";
    blade.kind = dcdc::WeaponKind::melee;
    blade.damage = 3;
    blade.range = 1;
    blade.cooldown_ticks = 12;
    dcdc::WeaponView wand;
    wand.slot = 1;
    wand.item_id = 2;
    wand.definition = "wand";
    wand.kind = dcdc::WeaponKind::ranged;
    wand.damage = 2;
    wand.range = 5;
    wand.cooldown_ticks = 18;
    return {blade, wand};
}

dcdc::GameView expedition_selection() {
    dcdc::GameView view;
    view.phase = dcdc::Phase::selection;
    view.tick = 0;
    view.characters = {"wanderer"};
    return view;
}

dcdc::GameView expedition_floor_one(dcdc::Id tick) {
    dcdc::GameView view;
    view.phase = dcdc::Phase::running;
    view.tick = tick;
    view.run_id = 1;
    view.floor_id = 1;
    view.floor = dcdc::FloorView{{"#####", "#...#", "#.#.#", "#...#", "#####"}};
    view.player_id = 1;
    view.characters = {"wanderer"};
    view.entities = {
        expedition_actor(1, dcdc::ActorKind::player, "wanderer", 1, 1, 10, false),
        expedition_actor(2, dcdc::ActorKind::enemy, "sentinel", 3, 1, 5, false),
        expedition_actor(3, dcdc::ActorKind::enemy, "warden", 2, 1, 16, true),
    };
    view.weapons = expedition_weapons();
    view.active_weapon_slot = 0;
    view.player_health = 10;
    view.ability = dcdc::AbilityView{"sunder", 2, 2, 180};
    return view;
}

dcdc::GameView expedition_attacked(dcdc::Id tick) {
    dcdc::GameView view = expedition_floor_one(tick);
    view.entities[2].hp = 11;
    view.ticks_until_attack = 12;
    return view;
}

dcdc::GameView expedition_switched(dcdc::Id tick) {
    dcdc::GameView view = expedition_attacked(tick);
    view.active_weapon_slot = 1;
    view.ticks_until_attack = 0;
    return view;
}

dcdc::GameView expedition_boss_down(dcdc::Id tick) {
    dcdc::GameView view = expedition_switched(tick);
    view.entities.erase(view.entities.begin() + 2);
    view.player_health = 8;
    view.exit_available = true;
    // The boss pays five and the exit window is also the shop window; the player is hurt, so
    // the bandage is offered beside the sharpen.
    view.coins = 5;
    view.shop_offers = {dcdc::ShopOfferView{"bandage", 4}, dcdc::ShopOfferView{"sharpen", 5}};
    return view;
}

// The same window after buying sharpen: it costs five, so the balance is empty and only the
// bandage remains on offer.
dcdc::GameView expedition_sharpen_bought(dcdc::Id tick) {
    dcdc::GameView view = expedition_boss_down(tick);
    view.coins = 0;
    view.shop_offers = {dcdc::ShopOfferView{"bandage", 4}};
    return view;
}

// The window before the body armor purchase: six coins left after earlier purchases and all
// four offers, still unarmored.
dcdc::GameView expedition_armor_window(dcdc::Id tick) {
    dcdc::GameView view = expedition_boss_down(tick);
    view.coins = 6;
    view.shop_offers = {dcdc::ShopOfferView{"bandage", 4}, dcdc::ShopOfferView{"sharpen", 5},
                        dcdc::ShopOfferView{"hit_echo", 5},
                        dcdc::ShopOfferView{"spiked_vest", 6}};
    return view;
}

// The same window after the engine accepted the armor purchase: auto-equipped body item,
// price spent and the offer withdrawn.
dcdc::GameView expedition_armor_bought(dcdc::Id tick) {
    dcdc::GameView view = expedition_armor_window(tick);
    view.coins = 0;
    view.shop_offers = {dcdc::ShopOfferView{"bandage", 4}, dcdc::ShopOfferView{"sharpen", 5},
                        dcdc::ShopOfferView{"hit_echo", 5}};
    view.armor = dcdc::ArmorView{3, "spiked_vest"};
    return view;
}

// The weapon window: seven coins and every offer, the rolled weapon last. The carried view is
// still on the ranged slot, so the purchase replaces slot 1 and keeps the blade in slot 0.
dcdc::GameView expedition_weapon_window(dcdc::Id tick) {
    dcdc::GameView view = expedition_boss_down(tick);
    view.coins = 7;
    view.shop_offers = {dcdc::ShopOfferView{"bandage", 4}, dcdc::ShopOfferView{"sharpen", 5},
                        dcdc::ShopOfferView{"hit_echo", 5},
                        dcdc::ShopOfferView{"spiked_vest", 6},
                        dcdc::ShopOfferView{"ashen_edge", 6}};
    return view;
}

// The same window after the engine accepted the weapon purchase: item 3 rolled blade_focus and
// the active ranged slot now holds it, while the inactive blade is untouched.
dcdc::GameView expedition_weapon_bought(dcdc::Id tick) {
    dcdc::GameView view = expedition_weapon_window(tick);
    view.coins = 1;
    view.shop_offers = {dcdc::ShopOfferView{"bandage", 4}, dcdc::ShopOfferView{"sharpen", 5},
                        dcdc::ShopOfferView{"hit_echo", 5},
                        dcdc::ShopOfferView{"spiked_vest", 6}};
    view.weapons[1].item_id = 3;
    view.weapons[1].definition = "ashen_edge";
    view.weapons[1].kind = dcdc::WeaponKind::melee;
    view.weapons[1].damage = 4;
    view.weapons[1].range = 1;
    view.weapons[1].cooldown_ticks = 12;
    view.weapons[1].modifiers = {"blade_focus"};
    return view;
}

// Floor 2 of the expedition captured for contracts/expedition-v2.json (real engine, seed 2, tick
// 185): the real geometry, ids, health and loadout.
dcdc::GameView expedition_floor_two(dcdc::Id tick) {
    dcdc::GameView view;
    view.phase = dcdc::Phase::running;
    view.tick = tick;
    view.run_id = 1;
    view.floor_id = 2;
    view.floor = dcdc::FloorView{{
        "#############################################",
        "#############################################",
        "#############################################",
        "#########################........############",
        "#########################........############",
        "############.......######........############",
        "############............................#####",
        "############.......#######.......######.#####",
        "############.#.....#######.#.....###.......##",
        "############.......##########.#.####.......##",
        "###############.#############.....##......###",
        "#############.....###########.....##....#..##",
        "#############.....#####.................#####",
        "#############.....................#####.#####",
        "#############.....#####.#####.....#####.#####",
        "#######################.###############.#####",
        "#######################.###############.#####",
        "#######################.###########........##",
        "#######################.###########.#......##",
        "#######################.###########........##",
        "#######################.###########........##",
        "#######################.############.......##",
        "#######################.#####################",
        "#######################.#####################",
        "###################.#......##################",
        "###################..#.....##################",
        "###################........##################",
        "###################........##################",
        "#############################################",
        "#############################################",
        "#############################################",
    }};
    view.player_id = 1;
    view.characters = {"wanderer"};
    view.entities = {
        expedition_actor(1, dcdc::ActorKind::player, "wanderer", 23, 26, 6, false),
        expedition_actor(6, dcdc::ActorKind::enemy, "sentinel", 31, 11, 5, false),
        expedition_actor(7, dcdc::ActorKind::enemy, "sentinel", 16, 13, 5, false),
        expedition_actor(8, dcdc::ActorKind::enemy, "sentinel", 28, 6, 5, false),
        expedition_actor(9, dcdc::ActorKind::enemy, "sentinel", 38, 19, 5, false),
        expedition_actor(10, dcdc::ActorKind::enemy, "warden", 40, 10, 16, true),
    };
    view.weapons = expedition_weapons();
    view.active_weapon_slot = 0;
    view.player_health = 6;
    view.coins = 7; // one sentinel and the floor-one boss fell before this capture
    view.ability = dcdc::AbilityView{"sunder", 2, 2, 180};
    return view;
}

// The victory snapshot of the same run (tick 329): the boss left the view and the run ended.
dcdc::GameView expedition_victory(dcdc::Id tick) {
    dcdc::GameView view = expedition_floor_two(tick);
    view.phase = dcdc::Phase::victory;
    view.entities = {
        expedition_actor(1, dcdc::ActorKind::player, "wanderer", 23, 12, 3, false),
        expedition_actor(6, dcdc::ActorKind::enemy, "sentinel", 23, 13, 5, false),
        expedition_actor(7, dcdc::ActorKind::enemy, "sentinel", 22, 13, 5, false),
        expedition_actor(8, dcdc::ActorKind::enemy, "sentinel", 28, 8, 5, false),
        expedition_actor(9, dcdc::ActorKind::enemy, "sentinel", 35, 17, 5, false),
    };
    view.player_health = 3;
    view.ticks_until_attack = 12;
    view.coins = 12; // the floor-one balance plus the floor-two boss
    return view;
}

// The defeat snapshot of a later run (seed 8, tick 277): its own floor and the player gone.
dcdc::GameView expedition_defeat(dcdc::Id tick) {
    dcdc::GameView view;
    view.phase = dcdc::Phase::defeat;
    view.tick = tick;
    view.run_id = 1;
    view.floor_id = 2;
    view.floor = dcdc::FloorView{{
        "#############################################",
        "###########........##########################",
        "###########........##########################",
        "###########.....#..##########################",
        "###########.......###########################",
        "###############.#############################",
        "###############.################.....#.######",
        "###############.################.......######",
        "###############.########.............#.######",
        "###############.########.#######.....#.######",
        "###############.########.#######.......######",
        "############.##......###.#######.##.#########",
        "############.......#.###.#######.##.#########",
        "############.........###.#######.##.#########",
        "############.........###.#######.##.#########",
        "##........###......#.###.#######.##.#########",
        "##........#####..#######.#######.##.#########",
        "##.................#####.#######.##.#########",
        "##........#........###.....#####.##.#########",
        "######.....................#####.##.#########",
        "###########........###.....#####.##.#########",
        "###############..................##.#########",
        "######################.....#####.##.#########",
        "#######################.#..##.......#########",
        "######################.....##.......#########",
        "########################............#########",
        "#############################.......#########",
        "#############################################",
        "#############################################",
        "#############################################",
        "#############################################",
    }};
    view.player_id = 1;
    view.characters = {"wanderer"};
    view.entities = {
        expedition_actor(6, dcdc::ActorKind::enemy, "sentinel", 15, 20, 5, false),
        expedition_actor(7, dcdc::ActorKind::enemy, "sentinel", 16, 21, 5, false),
        expedition_actor(8, dcdc::ActorKind::enemy, "sentinel", 14, 20, 5, false),
        expedition_actor(9, dcdc::ActorKind::enemy, "sentinel", 32, 20, 5, false),
        expedition_actor(10, dcdc::ActorKind::enemy, "warden", 15, 18, 16, true),
    };
    view.weapons = expedition_weapons();
    view.active_weapon_slot = 1;
    view.player_health = 0;
    view.coins = 11;
    // The player left the view, so describe_run derives no ability; this capture never used it,
    // so the run's countdown is still 0. Both values are the observed ones, not forced.
    return view;
}

Json attack_message(dcdc::Id session, dcdc::Id run_id, dcdc::Id sequence, int dx, int dy) {
    return Json{{"type", "command"},
                {"session", session},
                {"runId", run_id},
                {"seq", sequence},
                {"intent", {{"kind", "attack"}, {"dx", dx}, {"dy", dy}}}};
}

Json weapon_message(dcdc::Id session, dcdc::Id run_id, dcdc::Id sequence, int slot) {
    return Json{{"type", "command"},
                {"session", session},
                {"runId", run_id},
                {"seq", sequence},
                {"intent", {{"kind", "selectWeapon"}, {"slot", slot}}}};
}

Json advance_message(dcdc::Id session, dcdc::Id run_id, dcdc::Id sequence) {
    return Json{{"type", "command"},
                {"session", session},
                {"runId", run_id},
                {"seq", sequence},
                {"intent", {{"kind", "advanceFloor"}}}};
}

Json hello_v2() { return Json{{"type", "hello"}, {"version", 2}}; }

Json buy_message(dcdc::Id session, dcdc::Id run_id, dcdc::Id sequence, const std::string& offer) {
    return Json{{"type", "command"},
                {"session", session},
                {"runId", run_id},
                {"seq", sequence},
                {"intent", {{"kind", "buyOffer"}, {"offer", offer}}}};
}

Json ability_message(dcdc::Id session, dcdc::Id run_id, dcdc::Id sequence) {
    return Json{{"type", "command"},
                {"session", session},
                {"runId", run_id},
                {"seq", sequence},
                {"intent", {{"kind", "useAbility"}}}};
}

bool upsert_hp(const Json& message, dcdc::Id id, int hp) {
    if (message["type"] != "delta") return false;
    const Json* actor = actor_at(message["upsert"], id);
    return actor != nullptr && (*actor)["hp"] == hp;
}

bool removes_id(const Json& message, dcdc::Id id) {
    if (message["type"] != "delta") return false;
    for (const Json& removed : message["remove"]) {
        if (removed == id) return true;
    }
    return false;
}

bool sets_active_slot(const Json& message, int slot) {
    if (message["type"] != "delta") return false;
    if (!message.contains("view") || !message["view"].is_object()) return false;
    return message["view"].contains("activeWeaponSlot") && message["view"]["activeWeaponSlot"] == slot;
}

bool has_boss_flag(const Json& entities) {
    for (const Json& actor : entities) {
        if (actor["boss"] == true) return true;
    }
    return false;
}

// GameView with the shape of contracts/expedition-v2.json, compared field by field.
void run_v2_codec_tests(const Json& fixture) {
    std::cout << "protocol v2 codec\n";

    check(parse(dcdc::encode_snapshot_v2(v2_session(0, 0), expedition_selection(), 1)) ==
              fixture["selection"],
          "the v2 selection snapshot matches contracts/expedition-v2.json");
    check(parse(dcdc::encode_snapshot_v2(v2_session(1, 0), expedition_floor_one(4), 2)) ==
              fixture["running"],
          "the running baseline publishes the loadout, health and the boss flag");

    dcdc::HostSession delivery = v2_session(3, 2);
    delivery.last_sent = expedition_floor_one(4);
    check(parse(dcdc::encode_delta_v2(delivery, expedition_attacked(7), 3)) ==
              fixture["attacked"],
          "an attack delta carries the damaged actor and the new cadence");

    delivery = v2_session(4, 3);
    delivery.last_sent = expedition_attacked(7);
    check(parse(dcdc::encode_delta_v2(delivery, expedition_switched(10), 4)) ==
              fixture["switched"],
          "a loadout switch travels as the changed view field only");

    delivery = v2_session(5, 4);
    delivery.last_sent = expedition_switched(10);
    check(parse(dcdc::encode_delta_v2(delivery, expedition_boss_down(13), 5)) ==
              fixture["bossDefeated"],
          "a defeated boss leaves through remove, pays coins and opens the shop with the exit");

    delivery = v2_session(6, 5);
    delivery.last_sent = expedition_boss_down(13);
    check(parse(dcdc::encode_delta_v2(delivery, expedition_sharpen_bought(16), 6)) ==
              fixture["sharpenBought"],
          "a purchase travels as the new balance and the withdrawn offer");

    check(parse(dcdc::encode_snapshot_v2(v2_session(0, 0), expedition_armor_bought(61), 1)) ==
              fixture["armored"],
          "a baseline published after the purchase carries the equipped body item");

    dcdc::HostSession armor_delivery = v2_session(7, 6);
    armor_delivery.last_sent = expedition_armor_window(16);
    check(parse(dcdc::encode_delta_v2(armor_delivery, expedition_armor_bought(19), 7)) ==
              fixture["armorBought"],
          "the armor purchase travels as the balance, the withdrawn offer and the equipped item");

    // The optional drop travels only while it exists; a pickup clears it with an explicit null in
    // the same delta that publishes the equipped item and its catalogue rarity.
    dcdc::GameView loot_view = expedition_floor_one(22);
    loot_view.loot = dcdc::LootView{"duelist_coat", "rare", {"wanderer"}, 5, 3};
    const Json loot_snapshot = parse(dcdc::encode_snapshot_v2(v2_session(0, 0), loot_view, 1));
    check(loot_snapshot.contains("loot") && loot_snapshot["loot"]["definition"] == "duelist_coat" &&
              loot_snapshot["loot"]["rarity"] == "rare" &&
              loot_snapshot["loot"]["characters"].size() == 1 &&
              loot_snapshot["loot"]["characters"][0] == "wanderer" &&
              loot_snapshot["loot"]["x"] == 5 && loot_snapshot["loot"]["y"] == 3,
          "a snapshot publishes the drop with its tier and character restriction");
    check(!parse(dcdc::encode_snapshot_v2(v2_session(0, 0), expedition_floor_one(22), 1))
               .contains("loot"),
          "a floor without a drop publishes no loot field");
    const Json v1_loot = parse(dcdc::encode_snapshot(v2_session(1, 0), loot_view, 2));
    check(v1_loot.is_object() && !v1_loot.contains("loot"),
          "the v1 snapshot never carries the expedition drop");

    dcdc::HostSession loot_delivery = v2_session(11, 11);
    loot_delivery.last_sent = loot_view;
    dcdc::GameView looted = loot_view;
    looted.loot.reset();
    looted.armor = dcdc::ArmorView{3, "duelist_coat", "rare"};
    const Json looted_delta = parse(dcdc::encode_delta_v2(loot_delivery, looted, 12));
    check(looted_delta["view"].is_object() && looted_delta["view"].contains("loot") &&
              looted_delta["view"]["loot"].is_null() &&
              looted_delta["view"]["armor"]["rarity"] == "rare",
          "a pickup clears the drop and publishes the rare equipped item");

    const auto pickup = dcdc::decode_command(
        "{\"type\":\"command\",\"session\":1,\"runId\":1,\"seq\":8,"
        "\"intent\":{\"kind\":\"pickUpLoot\"}}");
    check(pickup.has_value() && std::holds_alternative<dcdc::PickUpLoot>(pickup->command),
          "a v2 session accepts the pickUpLoot intent");

    dcdc::HostSession weapon_delivery = v2_session(5, 5);
    weapon_delivery.last_sent = expedition_boss_down(13);
    check(parse(dcdc::encode_delta_v2(weapon_delivery, expedition_weapon_bought(19), 6)) ==
              fixture["weaponBought"],
          "a weapon purchase replaces the whole array with item identity and the rolled modifier");

    // An older v2 baseline without itemId/modifiers stays readable: an omitted weapons field
    // keeps it, and the authoritative array later supplies both fields.
    Json legacy_running = fixture["running"];
    for (Json& weapon : legacy_running["weapons"]) {
        weapon.erase("itemId");
        weapon.erase("modifiers");
    }
    const auto legacy_weapon_applied = apply_reference_delta(legacy_running, fixture["attacked"]);
    check(legacy_weapon_applied.has_value() &&
              !(*legacy_weapon_applied)["weapons"][0].contains("itemId") &&
              (*legacy_weapon_applied)["weapons"][0].contains("definition"),
          "a legacy v2 baseline keeps its weapons when a delta omits the array");

    // Clearing is expressible even though this slice has no unequip path: a delta emits null.
    dcdc::HostSession clearing = v2_session(8, 7);
    clearing.last_sent = expedition_armor_bought(19);
    const Json cleared_delta =
        parse(dcdc::encode_delta_v2(clearing, expedition_boss_down(22), 8));
    check(cleared_delta["type"] == "delta" && cleared_delta["view"].is_object() &&
              cleared_delta["view"].contains("armor") && cleared_delta["view"]["armor"].is_null(),
          "a delta clears the equipped item with an explicit null");

    // The ability view and its independent cooldown travel additively: the cooldown in a delta
    // and an explicit null clear, while an omitted ability key keeps the baseline.
    dcdc::HostSession ability_delivery = v2_session(9, 8);
    ability_delivery.last_sent = expedition_floor_one(22);
    dcdc::GameView used = expedition_floor_one(25);
    used.ticks_until_ability = 180;
    const Json used_delta = parse(dcdc::encode_delta_v2(ability_delivery, used, 9));
    check(used_delta["type"] == "delta" && used_delta["view"].is_object() &&
              used_delta["view"].contains("ticksUntilAbility") &&
              used_delta["view"]["ticksUntilAbility"] == 180 &&
              !used_delta["view"].contains("ability"),
          "a delta carries the ability cooldown but omits the unchanged ability");

    dcdc::HostSession clearing_ability = v2_session(10, 9);
    clearing_ability.last_sent = used;
    dcdc::GameView none = expedition_floor_one(28);
    none.ability.reset();
    const Json cleared_ability = parse(dcdc::encode_delta_v2(clearing_ability, none, 10));
    check(cleared_ability["view"].is_object() &&
              cleared_ability["view"].contains("ability") &&
              cleared_ability["view"]["ability"].is_null() &&
              cleared_ability["view"]["ticksUntilAbility"] == 0,
          "a delta clears the ability with an explicit null and zeroes its cooldown");

    // The acquired passive list is one additive whole array: a snapshot always carries it, a
    // delta omits an unchanged list, republishes a changed one and clears it with an empty
    // array, and a v1 message never carries it.
    dcdc::GameView passive_view = expedition_floor_one(22);
    passive_view.acquired_passives = {dcdc::AcquiredPassiveView{3, "focusing_lens"}};
    const Json passive_snapshot =
        parse(dcdc::encode_snapshot_v2(v2_session(0, 0), passive_view, 1));
    check(passive_snapshot["acquiredPassives"].size() == 1 &&
              passive_snapshot["acquiredPassives"][0]["itemId"] == 3 &&
              passive_snapshot["acquiredPassives"][0]["definition"] == "focusing_lens",
          "a snapshot publishes the acquired passive list with its item identity");

    dcdc::HostSession passive_delivery = v2_session(11, 10);
    passive_delivery.last_sent = expedition_floor_one(22);
    const Json passive_delta =
        parse(dcdc::encode_delta_v2(passive_delivery, passive_view, 11));
    check(passive_delta["view"].is_object() &&
              passive_delta["view"].contains("acquiredPassives") &&
              passive_delta["view"]["acquiredPassives"].size() == 1,
          "an acquired passive travels as the changed whole array");

    passive_delivery.last_sent = passive_view;
    dcdc::GameView passive_unchanged = passive_view;
    passive_unchanged.tick = 25;
    const Json retained = parse(dcdc::encode_delta_v2(passive_delivery, passive_unchanged, 12));
    check(retained["view"].is_null() || !retained["view"].contains("acquiredPassives"),
          "an unchanged acquired list is omitted from the delta");

    dcdc::GameView passive_cleared = passive_unchanged;
    passive_cleared.acquired_passives.clear();
    const Json cleared_list =
        parse(dcdc::encode_delta_v2(passive_delivery, passive_cleared, 13));
    check(cleared_list["view"].is_object() &&
              cleared_list["view"].contains("acquiredPassives") &&
              cleared_list["view"]["acquiredPassives"].is_array() &&
              cleared_list["view"]["acquiredPassives"].empty(),
          "a delta clears the acquired list with an empty array");

    Json legacy_passive_baseline = fixture["running"];
    legacy_passive_baseline.erase("acquiredPassives");
    const auto legacy_passive_applied =
        apply_reference_delta(legacy_passive_baseline, fixture["attacked"]);
    check(legacy_passive_applied.has_value() &&
              !legacy_passive_applied->contains("acquiredPassives"),
          "an older v2 baseline without the list stays valid and reads as empty");

    check(parse(dcdc::encode_snapshot_v2(v2_session(39, 0), expedition_floor_two(185), 90)) ==
              fixture["floorTwo"],
          "the captured floor change re-encodes field by field");
    check(parse(dcdc::encode_snapshot_v2(v2_session(71, 0), expedition_victory(329), 161)) ==
              fixture["victory"],
          "the captured victory re-encodes field by field");
    check(parse(dcdc::encode_snapshot_v2(v2_session(52, 0), expedition_defeat(277), 135)) ==
              fixture["defeat"],
          "the captured defeat re-encodes field by field");

    // v1 is byte-compatible with the first delivery: the economy fields never appear there.
    const Json v1_baseline = parse(dcdc::encode_snapshot(v2_session(1, 0), expedition_boss_down(13), 1));
    check(!v1_baseline.contains("coins") && !v1_baseline.contains("shopOffers") &&
              !v1_baseline.contains("armor") && !v1_baseline.contains("ability") &&
              !v1_baseline.contains("ticksUntilAbility") && !v1_baseline.contains("weapons") &&
              !v1_baseline.contains("weapon"),
          "a v1 snapshot carries no economy, armor, ability or weapon fields even when the view has them");
    // v1 never gains the weapon item identity either: its snapshot has no weapons array at all.
    const Json v1_weapon = parse(dcdc::encode_snapshot(v2_session(1, 0), expedition_weapon_bought(19), 2));
    check(v1_weapon.is_object() && !v1_weapon.contains("weapons"),
          "a v1 snapshot of a rolled weapon is byte-identical in shape to the first delivery");
    // The magic weapon keeps the closed v2 kind value and travels with one additive optional
    // flag, so an unchanged strict v2 reader that only understands kind still applies it.
    dcdc::GameView magic_view = expedition_floor_one(20);
    magic_view.weapons[1].item_id = 3;
    magic_view.weapons[1].definition = "ember_staff";
    magic_view.weapons[1].kind = dcdc::WeaponKind::magic;
    magic_view.weapons[1].damage = 3;
    magic_view.weapons[1].range = 4;
    magic_view.weapons[1].cooldown_ticks = 24;
    magic_view.weapons[1].modifiers.clear();
    const Json magic_snapshot = parse(dcdc::encode_snapshot_v2(v2_session(0, 0), magic_view, 1));
    const Json& magic_weapon = magic_snapshot["weapons"][1];
    check(magic_weapon["definition"] == "ember_staff" && magic_weapon["kind"] == "ranged" &&
              magic_weapon["magic"] == true && magic_weapon["damage"] == 3 &&
              magic_weapon["range"] == 4 && magic_weapon["cooldownTicks"] == 24 &&
              magic_weapon["itemId"] == 3 && magic_weapon["modifiers"].empty(),
          "a magic weapon publishes kind ranged plus the additive optional magic flag");
    const Json magic_v1 = parse(dcdc::encode_snapshot(v2_session(1, 0), magic_view, 2));
    check(magic_v1.is_object() && !magic_v1.contains("weapons") &&
              !magic_v1.contains("magic"),
          "a v1 snapshot of a magic weapon keeps its first-delivery shape");

    dcdc::HostSession v1_delivery = v2_session(5, 4);
    v1_delivery.last_sent = expedition_switched(10);
    const Json v1_delta = parse(dcdc::encode_delta(v1_delivery, expedition_boss_down(13), 5));
    check(v1_delta.is_object() && !v1_delta.contains("view") &&
              !v1_delta.contains("coins") && !v1_delta.contains("shopOffers"),
          "a v1 delta keeps its shape and cannot express the shop");

    dcdc::HostSession crossing = v2_session(5, 6);
    crossing.last_sent = expedition_boss_down(13);
    check(dcdc::encode_delta_v2(crossing, expedition_floor_two(185), 7).empty(),
          "a floor change produces no delta even though the run id is unchanged");
    dcdc::HostSession no_baseline = v2_session(0, 0);
    check(dcdc::encode_delta_v2(no_baseline, expedition_floor_two(185), 1).empty(),
          "no v2 delta is produced without a delivered baseline");

    const auto applied = apply_reference_delta(fixture["running"], fixture["attacked"]);
    check(applied.has_value() && (*applied)["revision"] == 3 &&
              (*applied)["entities"][2]["hp"] == 11,
          "the reference client applies a delta on its own floor");
    const auto switched_applied = apply_reference_delta(*applied, fixture["switched"]);
    check(switched_applied.has_value() && (*switched_applied)["activeWeaponSlot"] == 1,
          "an omitted delta field keeps its previous value");
    // Economy over the delta chain: the boss delta opens the shop, the purchase shrinks it,
    // and a delta that omits the balance keeps the value the baseline already had.
    const auto armed = apply_reference_delta(fixture["running"], fixture["attacked"]);
    const auto switched_armed = armed ? apply_reference_delta(*armed, fixture["switched"]) : std::nullopt;
    const auto opened = switched_armed
                            ? apply_reference_delta(*switched_armed, fixture["bossDefeated"])
                            : std::nullopt;
    const auto bought = opened ? apply_reference_delta(*opened, fixture["sharpenBought"]) : std::nullopt;
    check(opened.has_value() && (*opened)["coins"] == 5 && (*opened)["shopOffers"].size() == 2,
          "the reference client opens the shop with the exit and the boss's coins");
    check(bought.has_value() && (*bought)["coins"] == 0 &&
              (*bought)["shopOffers"].size() == 1 && (*bought)["shopOffers"][0]["id"] == "bandage" &&
              (*bought)["entities"].size() == (*opened)["entities"].size(),
          "the shop delta updates the balance and offers without touching the actors");
    check(switched_armed.has_value() && (*switched_armed)["coins"] == 0 &&
              (*switched_armed)["shopOffers"].empty(),
          "a delta that omits the economy keeps the baseline's balance and offers");
    Json armor_baseline = fixture["running"];
    armor_baseline["revision"] = 6;
    armor_baseline["coins"] = 6;
    armor_baseline["shopOffers"] = Json::array(
        {Json{{"id", "bandage"}, {"price", 4}}, Json{{"id", "sharpen"}, {"price", 5}},
         Json{{"id", "hit_echo"}, {"price", 5}}, Json{{"id", "spiked_vest"}, {"price", 6}}});
    const auto armored = apply_reference_delta(armor_baseline, fixture["armorBought"]);
    check(armored.has_value() && (*armored)["armor"]["itemId"] == 3 &&
              (*armored)["armor"]["definition"] == "spiked_vest" && (*armored)["coins"] == 0 &&
              (*armored)["shopOffers"].size() == 3,
          "the reference client equips the armor and drops the bought offer");
    Json legacy_baseline = fixture["running"];
    legacy_baseline.erase("armor");
    const auto legacy_applied = apply_reference_delta(legacy_baseline, fixture["attacked"]);
    check(legacy_applied.has_value() && !legacy_applied->contains("armor"),
          "an older v2 baseline without armor stays valid and reads as unarmored");
    Json legacy_ability_baseline = fixture["running"];
    legacy_ability_baseline.erase("ability");
    legacy_ability_baseline.erase("ticksUntilAbility");
    const auto legacy_ability_applied =
        apply_reference_delta(legacy_ability_baseline, fixture["attacked"]);
    check(legacy_ability_applied.has_value() && !legacy_ability_applied->contains("ability"),
          "an older v2 baseline without ability stays valid and reads as none");
    check(!apply_reference_delta(fixture["floorTwo"], fixture["staleFloorDelta"]).has_value(),
          "a delta from the previous floor is never applied to the new floor");
    check(!apply_reference_delta(fixture["running"], fixture["staleFloorDelta"]).has_value(),
          "a delta whose base revision is not the baseline's is rejected");

    const auto attack = dcdc::decode_command(fixture["attack"].dump());
    check(attack.has_value() && attack->run_id == 1 &&
              std::holds_alternative<dcdc::AttackAt>(attack->command) &&
              std::get<dcdc::AttackAt>(attack->command).dx == 1,
          "the v2 attack intent decodes");
    const auto weapon = dcdc::decode_command(fixture["switchWeapon"].dump());
    check(weapon.has_value() && std::holds_alternative<dcdc::SelectWeapon>(weapon->command) &&
              std::get<dcdc::SelectWeapon>(weapon->command).slot == 1,
          "the v2 weapon switch decodes");
    const auto exit = dcdc::decode_command(fixture["advanceFloor"].dump());
    check(exit.has_value() && std::holds_alternative<dcdc::AdvanceFloor>(exit->command),
          "the v2 floor advance decodes");

    const auto use_ability = dcdc::decode_command(fixture["useAbility"].dump());
    check(use_ability.has_value() && use_ability->run_id == 1 &&
              std::holds_alternative<dcdc::UseAbility>(use_ability->command),
          "the v2 useAbility intent decodes");
    check(command_rejected(Json{{"type", "command"},
                                {"runId", 1},
                                {"seq", 1},
                                {"intent", {{"kind", "useAbility"}}}}),
          "a useAbility without a session is rejected");

    const auto purchase = dcdc::decode_command(fixture["buyOffer"].dump());
    check(purchase.has_value() && purchase->run_id == 1 &&
              std::holds_alternative<dcdc::BuyOffer>(purchase->command) &&
              std::get<dcdc::BuyOffer>(purchase->command).offer == "sharpen",
          "the v2 buyOffer intent decodes");
    check(command_rejected(Json{{"type", "command"},
                                {"session", 1},
                                {"runId", 1},
                                {"seq", 1},
                                {"intent", {{"kind", "buyOffer"}}}}),
          "a buyOffer without an offer id is rejected");
    check(command_rejected(Json{{"type", "command"},
                                {"session", 1},
                                {"runId", 1},
                                {"seq", 1},
                                {"intent", {{"kind", "buyOffer"}, {"offer", ""}}}}),
          "an empty offer id is rejected");
    check(command_rejected(Json{{"type", "command"},
                                {"session", 1},
                                {"runId", 1},
                                {"seq", 1},
                                {"intent", {{"kind", "buyOffer"}, {"offer", 4}}}}),
          "a non-string offer id is rejected");

    check(command_rejected(Json{{"type", "command"},
                        {"session", 1},
                        {"runId", 1},
                        {"seq", 1},
                        {"intent", {{"kind", "attack"}, {"dx", 1}, {"dy", 1}}}}),
          "a diagonal attack is rejected");
    check(command_rejected(Json{{"type", "command"},
                        {"session", 1},
                        {"runId", 1},
                        {"seq", 1},
                        {"intent", {{"kind", "attack"}, {"dx", 0}, {"dy", 0}}}}),
          "a stationary attack is rejected");
    check(command_rejected(Json{{"type", "command"},
                        {"session", 1},
                        {"runId", 1},
                        {"seq", 1},
                        {"intent", {{"kind", "selectWeapon"}, {"slot", -1}}}}),
          "a negative weapon slot is rejected");
}

void run_v2_live_tests(const Json& fixture) {
    std::cout << "protocol v2 over loopback (expedition double)\n";

    ExpeditionDouble simulation;
    dcdc::HostOptions options;
    options.port = pick_free_port();
    options.scenario = dcdc::Scenario::expedition;
    // Small on purpose: the slow-client path must be reachable in a short check.
    options.outbound_backlog = 24;
    RunningHost host(simulation, options);
    const std::uint16_t port = host.port();

    TestClient client;
    check(client.connect(port), "the expedition endpoint accepts a client");
    client.send(hello_v2());
    const auto selection = client.receive(3000);
    check(selection.has_value() && (*selection)["phase"] == "selection",
          "a version 2 hello is answered with the selection baseline");
    if (selection) {
        check((*selection)["session"] == 1 && (*selection)["revision"] == 1 &&
                  (*selection)["ack"] == 0,
              "the expedition session starts at revision 1 and ack 0");
        check((*selection)["weapons"].empty() && (*selection)["activeWeaponSlot"] == -1 &&
                  (*selection)["playerHealth"] == 0 && (*selection)["exitAvailable"] == false,
              "the selection baseline carries an empty loadout and no exit");
        check((*selection)["characters"] == Json::array({"wanderer"}),
              "the catalogue characters are published");
    }

    // Version 1 cannot express the expedition, so an expedition host refuses it.
    TestClient legacy;
    check(legacy.connect(port), "a second connection is accepted");
    legacy.send(hello_message(1));
    const auto refused = legacy.receive(3000);
    check(refused.has_value() && (*refused)["type"] == "error" &&
              (*refused)["code"] == "unsupportedVersion",
          "version 1 is refused on an expedition host");
    check(legacy.wait_closed(3000), "the refused client is disconnected");
    legacy.close();

    client.send(select_message(1, 1));
    const auto running = client.receive_matching(
        [](const Json& message) {
            return message["type"] == "snapshot" && message["phase"] == "running";
        },
        4000);
    long long revision = 2;
    check(running.has_value(), "selecting the character publishes the running baseline");
    if (running) {
        check((*running)["runId"] == 1 && (*running)["floorId"] == 1,
              "the run starts on floor 1");
        check((*running)["floor"]["rows"] ==
                  Json::array({"#####", "#...#", "#.#.#", "#...#", "#####"}),
              "the floor geometry is published as rows");
        check((*running)["weapons"].size() == 2 &&
                  (*running)["weapons"][0]["definition"] == "blade" &&
                  (*running)["weapons"][1]["definition"] == "wand",
              "both loadout slots are published");
        check((*running)["weapons"][0]["cooldownTicks"] == 12 &&
                  (*running)["weapons"][1]["cooldownTicks"] == 18,
              "each weapon publishes its own cadence");
        check((*running)["activeWeaponSlot"] == 0 && (*running)["playerHealth"] == 10 &&
                  (*running)["ticksUntilAttack"] == 0 && (*running)["exitAvailable"] == false,
              "the loadout starts on slot 0 and the exit is sealed");
        const Json* boss = actor_at((*running)["entities"], 3);
        check(boss && (*boss)["boss"] == true && (*boss)["hp"] == 16,
              "the engine-owned boss flag is published per actor");
        const Json* sentinel = actor_at((*running)["entities"], 2);
        check(sentinel && (*sentinel)["boss"] == false && (*sentinel)["hp"] == 5,
              "ordinary enemies are not marked as bosses");
        revision = (*running)["revision"].get<long long>();
    }

    client.send(attack_message(1, 1, 2, 1, 0));
    const auto hit = client.receive_matching(
        [](const Json& message) { return upsert_hp(message, 3, 11); }, 4000);
    check(hit.has_value(), "a melee attack damages the adjacent boss");
    if (hit) {
        check((*hit)["baseRevision"] == revision,
              "the delta names the delivered revision as its base");
        check((*hit)["ack"] == 2, "the attack is acknowledged on the tick that consumed it");
        const Json& view = (*hit)["view"];
        const int cadence = view.is_object() ? view["ticksUntilAttack"].get<int>() : 0;
        check(cadence > 0 && cadence <= 12,
              "the delta publishes the remaining cadence of the active weapon");
        revision = (*hit)["revision"].get<long long>();
    }

    const int consumed_before = simulation.consumed();
    client.send(attack_message(1, 1, 2, 1, 0));
    client.send(attack_message(1, 99, 3, 1, 0));
    client.send(Json{{"type", "command"},
                     {"session", 77},
                     {"runId", 1},
                     {"seq", 3},
                     {"intent", {{"kind", "attack"}, {"dx", 1}, {"dy", 0}}}});
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    check(simulation.consumed() == consumed_before,
          "a duplicate sequence, a foreign session and a stale run id never reach the simulation");

    client.send(resync_message(1));
    const auto after_noise = client.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    check(after_noise.has_value() && (*after_noise)["ack"] == 2,
          "the ignored commands are not acknowledged");
    if (after_noise) {
        const Json* boss = actor_at((*after_noise)["entities"], 3);
        check(boss && (*boss)["hp"] == 11, "the ignored commands left the boss untouched");
        revision = (*after_noise)["revision"].get<long long>();
    }

    client.send(weapon_message(1, 1, 3, 1));
    const auto switched = client.receive_matching(
        [](const Json& message) { return sets_active_slot(message, 1); }, 4000);
    check(switched.has_value(), "switching slots publishes the new active weapon");

    // A well-formed buyOffer is transport-accepted and acknowledged even when the engine treats
    // it as a no-op; the double ignores it, so the balance stays at zero.
    client.send(buy_message(1, 1, 4, "sharpen"));
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    client.send(resync_message(1));
    const auto after_buy = client.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    check(after_buy.has_value() && (*after_buy)["ack"] == 4,
          "a buyOffer is consumed and acknowledged like any other transport command");
    if (after_buy) {
        check((*after_buy)["coins"] == 0 && (*after_buy)["shopOffers"].empty(),
              "the disposal is the engine's: an unavailable offer leaves the view alone");
        revision = (*after_buy)["revision"].get<long long>();
    }

    // A well-formed useAbility is transport-accepted and acknowledged; the double owns no
    // ability, so the view stays unchanged and only the ack moves.
    client.send(ability_message(1, 1, 5));
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    client.send(resync_message(1));
    const auto after_ability = client.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    check(after_ability.has_value() && (*after_ability)["ack"] == 5,
          "a useAbility is consumed and acknowledged like any other transport command");
    if (after_ability) revision = (*after_ability)["revision"].get<long long>();

    int sequence = 6;
    bool boss_down = false;
    for (int attempt = 0; attempt < 8 && !boss_down; ++attempt) {
        client.send(attack_message(1, 1, sequence++, 1, 0));
        std::this_thread::sleep_for(std::chrono::milliseconds(330));
        client.send(resync_message(1));
        const auto state = client.receive_matching(
            [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
        if (!state) break;
        boss_down = actor_at((*state)["entities"], 3) == nullptr;
        if (boss_down) {
            check((*state)["exitAvailable"] == true, "the defeated boss opens the exit");
            check((*state)["ack"] == sequence - 1, "every attack is acknowledged");
        }
        revision = (*state)["revision"].get<long long>();
    }
    check(boss_down, "the ranged weapon removes the boss through the host");

    client.send(advance_message(1, 1, sequence++));
    const auto floor_two = client.receive_matching(
        [](const Json& message) { return message["floorId"] == 2; }, 4000);
    check(floor_two.has_value() && (*floor_two)["type"] == "snapshot",
          "a floor change always arrives as a full snapshot");
    if (floor_two) {
        check((*floor_two)["runId"] == 1 && (*floor_two)["session"] == 1,
              "the floor change keeps the run and the session");
        check((*floor_two)["floor"]["rows"] !=
                  Json::array({"#####", "#...#", "#.#.#", "#...#", "#####"}),
              "the floor geometry is replaced");
        check(actor_at((*floor_two)["entities"], 1) != nullptr &&
                  actor_at((*floor_two)["entities"], 4) != nullptr &&
                  actor_at((*floor_two)["entities"], 5) != nullptr,
              "the new baseline carries the new floor's actors");
        check(actor_at((*floor_two)["entities"], 2) == nullptr &&
                  actor_at((*floor_two)["entities"], 3) == nullptr,
              "no actor of the previous floor survives the change");
        check((*floor_two)["playerHealth"] == 10 && (*floor_two)["activeWeaponSlot"] == 1,
              "health and the active weapon survive the floor change");
        check((*floor_two)["exitAvailable"] == false, "the new floor starts sealed");
        check(!floor_two->contains("baseRevision"), "the floor baseline is not a delta");
        check(!apply_reference_delta(*floor_two, fixture["staleFloorDelta"]).has_value(),
              "a floor-one delta cannot be applied to the floor-two baseline");
        revision = (*floor_two)["revision"].get<long long>();
    }

    // Every delta after the new baseline belongs to floor 2.
    int floor_one_deltas = 0;
    const auto drain_deadline = Clock::now() + std::chrono::milliseconds(400);
    while (Clock::now() < drain_deadline) {
        const auto message = client.receive(20);
        if (!message) continue;
        if ((*message)["type"] == "delta" && (*message)["floorId"] == 1) ++floor_one_deltas;
    }
    check(floor_one_deltas == 0, "the host never sends a delta for the previous floor");

    client.send(attack_message(1, 1, sequence++, 1, 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(420));
    client.send(resync_message(1));
    const auto before_reconnect = client.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    int sentinel_hp = 0;
    int player_hp = 0;
    check(before_reconnect.has_value(), "the new floor answers a resync");
    if (before_reconnect) {
        const Json* sentinel = actor_at((*before_reconnect)["entities"], 5);
        sentinel_hp = sentinel ? (*sentinel)["hp"].get<int>() : 0;
        player_hp = (*before_reconnect)["playerHealth"].get<int>();
        check(sentinel_hp < 5, "the ranged attack damaged the new floor's sentinel");
    }

    const int clears_before = simulation.clears();
    const int consumed_before_reconnect = simulation.consumed();
    TestClient replacement;
    check(replacement.connect(port), "a reconnection is accepted in the middle of the fight");
    replacement.send(hello_v2());
    const auto reconnected = replacement.receive(3000);
    check(reconnected.has_value() && (*reconnected)["session"] == 2 &&
              (*reconnected)["revision"] == 1,
          "the reconnection opens session 2 at revision 1");
    if (reconnected) {
        check((*reconnected)["runId"] == 1 && (*reconnected)["floorId"] == 2 &&
                  (*reconnected)["phase"] == "running",
              "the reconnection keeps the run, the floor and the phase");
        check((*reconnected)["playerHealth"] == player_hp &&
                  (*reconnected)["activeWeaponSlot"] == 1,
              "the reconnection keeps health and the active weapon");
        const Json* sentinel = actor_at((*reconnected)["entities"], 5);
        check(sentinel && (*sentinel)["hp"] == sentinel_hp,
              "the reconnection keeps the damage dealt to the enemies");
        const Json* boss = actor_at((*reconnected)["entities"], 4);
        check(boss && (*boss)["boss"] == true, "the reconnection keeps the boss");
    }
    check(simulation.clears() == clears_before + 1,
          "the held direction is cleared exactly once on supersession");
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    check(simulation.consumed() == consumed_before_reconnect,
          "the superseded session's queued commands are dropped");

    int sequence_two = 1;
    bool cleared = false;
    for (int attempt = 0; attempt < 12 && !cleared; ++attempt) {
        replacement.send(attack_message(2, 1, sequence_two++, 1, 0));
        std::this_thread::sleep_for(std::chrono::milliseconds(330));
        replacement.send(resync_message(2));
        const auto state = replacement.receive_matching(
            [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
        if (!state) break;
        cleared = (*state)["exitAvailable"] == true;
    }
    check(cleared, "the second floor's boss can be defeated");

    replacement.send(advance_message(2, 1, sequence_two++));
    const auto victory = replacement.receive_matching(
        [](const Json& message) {
            return message["type"] == "snapshot" && message["phase"] == "victory";
        },
        4000);
    check(victory.has_value() && (*victory)["type"] == "snapshot",
          "taking the second exit publishes the victory snapshot");
    if (victory) {
        check((*victory)["runId"] == 1 && (*victory)["floorId"] == 2,
              "victory keeps the run and the floor");
        check((*victory)["entities"].size() == 1 &&
                  actor_at((*victory)["entities"], 1) != nullptr,
              "the victory view keeps only the player");
    }

    // Recoverable faults: the session stays usable.
    replacement.send_raw("{not json");
    const auto malformed = replacement.receive_matching(
        [](const Json& message) { return message["type"] == "error"; }, 3000);
    check(malformed.has_value() && (*malformed)["code"] == "invalidMessage",
          "malformed JSON is answered with invalidMessage");
    replacement.send_raw(Json{{"type", "nonsense"}}.dump());
    const auto unknown = replacement.receive_matching(
        [](const Json& message) { return message["type"] == "error"; }, 3000);
    check(unknown.has_value() && (*unknown)["code"] == "invalidMessage",
          "an unknown message type is answered with invalidMessage");
    replacement.send(resync_message(2));
    const auto still_alive = replacement.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    check(still_alive.has_value() && (*still_alive)["session"] == 2 &&
              (*still_alive)["phase"] == "victory",
          "the session stays usable after a recoverable error");

    // Every delta chains onto the revision the host delivered before it.
    if (still_alive) {
        Json chain = *still_alive;
        int applied = 0;
        int rejected = 0;
        const auto chain_deadline = Clock::now() + std::chrono::milliseconds(900);
        while (Clock::now() < chain_deadline) {
            const auto message = replacement.receive(60);
            if (!message) continue;
            if ((*message)["type"] == "snapshot") {
                chain = *message;
                continue;
            }
            const auto next = apply_reference_delta(chain, *message);
            if (next) {
                chain = *next;
                ++applied;
            } else {
                ++rejected;
            }
        }
        check(applied > 0 && rejected == 0,
              "every delta chains onto the previously delivered revision");
    }

    // A client that stops reading cannot wedge the session or the clock.
    TestClient silent;
    check(silent.connect(port), "a slow client is accepted");
    silent.send(hello_v2());
    const auto silent_baseline = silent.receive(3000);
    check(silent_baseline.has_value(), "the slow client receives its baseline");
    const dcdc::Id tick_before = simulation.tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2000));
    check(simulation.tick() > tick_before,
          "the simulation keeps ticking while a client stops reading");
    // Whether the transport closes the congested socket or the host drops its backlog, the
    // run must survive and the next client must see the true state.
    TestClient recovered;
    check(recovered.connect(port), "a new connection supersedes the slow client");
    recovered.send(hello_v2());
    const auto recovered_state = recovered.receive(3000);
    check(recovered_state.has_value() && (*recovered_state)["phase"] == "victory" &&
              (*recovered_state)["runId"] == 1 && (*recovered_state)["floorId"] == 2,
          "the recovered session shows the true state after a slow client");

    recovered.close();
    silent.close();
    replacement.close();
    client.close();
}

#ifdef DCDC_HAVE_CORE
// Same endpoint, same client, real engine: the integrated native route of
// docs/parallel-start.md (select, move to (2,1), blocked further movement, reconnect).
int run_engine_checks(const std::string& content_directory) {
    std::cout << "real engine over loopback (" << content_directory << ")\n";
    const int failures_before = g_failures;

    dcdc::SimulationConfig config;
    config.content_directory = content_directory;
    config.seed = 1;
    std::unique_ptr<dcdc::Simulation> simulation;
    try {
        simulation = dcdc::make_simulation(config);
    } catch (const std::exception& error) {
        check(false, std::string("the catalogue loads: ") + error.what());
        return g_failures - failures_before;
    }

    dcdc::HostOptions options;
    options.port = pick_free_port();
    RunningHost host(*simulation, options);
    const std::uint16_t port = host.port();

    TestClient client;
    check(client.connect(port),
          "the real host accepts a client on ws://127.0.0.1:" + std::to_string(port) + "/");
    client.send(hello_message(1));
    const auto selection = client.receive(3000);
    check(selection.has_value() && (*selection)["phase"] == "selection",
          "the real catalogue opens in the selection phase");
    check(selection.has_value() && (*selection)["characters"] == Json::array({"wanderer"}),
          "the real catalogue offers the wanderer");

    client.send(select_message(1, 1));
    const auto running = client.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    check(running.has_value() && (*running)["phase"] == "running",
          "selecting the character starts run 1 on floor 1");
    if (running) {
        const Json* player = actor_at((*running)["entities"], 1);
        check(player && (*player)["x"] == 1 && (*player)["y"] == 1,
              "the player starts at (1,1)");
    }

    client.send(movement_message(1, 1, 2, 1, 0));
    const auto moved = client.receive_matching(
        [](const Json& message) { return has_actor_position(message, 1, 2); }, 5000);
    check(moved.has_value(), "holding right moves the player to (2,1)");

    // A wall below and the sentinel to the right must both block the next attempts.
    client.send(movement_message(1, 1, 3, 0, 1));
    client.send(movement_message(1, 1, 4, 1, 0));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    client.send(resync_message(1));
    const auto blocked = client.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    check(blocked.has_value(), "a resync answers after the blocked attempts");
    if (blocked) {
        const Json* player = actor_at((*blocked)["entities"], 1);
        check(player && (*player)["x"] == 2 && (*player)["y"] == 1,
              "the wall below and the sentinel block further movement");
        check((*blocked)["ack"] == 4, "blocked attempts are still acknowledged");
    }

    TestClient replacement;
    check(replacement.connect(port), "a reconnection is accepted");
    replacement.send(hello_message(1));
    const auto second = replacement.receive(3000);
    check(second.has_value() && (*second)["session"] == 2, "the reconnection opens session 2");
    check(second.has_value() && (*second)["runId"] == 1, "the reconnection preserves run 1");
    if (second) {
        const Json* player = actor_at((*second)["entities"], 1);
        check(player && (*player)["x"] == 2 && (*player)["y"] == 1,
              "the new baseline shows the same position");
    }

    // No fresh input after the reconnect: the player must stay where it was.
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    replacement.send(resync_message(2));
    const auto stationary = replacement.receive_matching(
        [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    if (stationary) {
        const Json* player = actor_at((*stationary)["entities"], 1);
        check(player && (*player)["x"] == 2 && (*player)["y"] == 1,
              "the reconnected session stays stationary until fresh input");
    }

    replacement.close();
    client.close();
    return g_failures - failures_before;
}

// Manhattan distance between two published actors.
int actor_distance(const Json& left, const Json& right) {
    return std::abs(left["x"].get<int>() - right["x"].get<int>()) +
           std::abs(left["y"].get<int>() - right["y"].get<int>());
}

// JSON adapter for the route search both native suites share (engine/src/test_navigation.hpp).
std::optional<dcdc::test::Step> floor_step(const Json& rows, int from_x, int from_y, int to_x,
                                          int to_y) {
    if (!rows.is_array()) return std::nullopt;
    std::vector<std::string> grid;
    for (const Json& row : rows) grid.push_back(row.get<std::string>());
    return dcdc::test::first_step(grid, from_x, from_y, to_x, to_y);
}

// Play the published floor until `done` accepts a published view — the exit opening on the first
// floor, the victory phase on the second. Hits whatever stands next to the player, else takes one
// step along the route to the boss. Returns that view, or no value when the run ends another way
// or the route runs out.
std::optional<Json> fight_until(TestClient& client, dcdc::Id session, dcdc::Id& sequence,
                                const std::function<bool(const Json&)>& done,
                                const std::function<void(const Json&)>& observe = {}) {
    constexpr int kMaxTurns = 1400;
    // The client has to sample faster than the movement cadence (6 ticks): a looser loop lets
    // chasers land free hits between turns, which the run cannot afford on the second floor.
    constexpr std::chrono::milliseconds kTurnPause{25};
    constexpr int kDirections[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};

    for (int turn = 0; turn < kMaxTurns; ++turn) {
        client.send(resync_message(session));
        const auto state = client.receive_matching(
            [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
        if (!state) return std::nullopt;
        if (observe) observe(*state);
        if (done(*state)) return *state;
        if ((*state)["phase"] != "running" || !(*state)["floor"].is_object()) {
            return std::nullopt;
        }

        const Json* player =
            actor_at((*state)["entities"], (*state)["playerId"].get<long long>());
        if (player == nullptr) return std::nullopt;

        const Json* adjacent = nullptr;
        const Json* boss = nullptr;
        for (const Json& actor : (*state)["entities"]) {
            if (actor["id"] == (*state)["playerId"]) continue;
            if (actor["boss"] == true) boss = &actor;
            if (actor_distance(actor, *player) != 1) continue;
            if (adjacent == nullptr || actor["id"] < (*adjacent)["id"]) adjacent = &actor;
        }
        if (adjacent != nullptr) {
            // Stop the retained direction first, so the swing does not walk past the target, and
            // swing in all four directions: enemies step between the snapshot and the tick that
            // resolves the attack, so the aimed tile can be empty by then. A refused or missed
            // attack costs no cadence.
            client.send(movement_message(session, 1, sequence++, 0, 0));
            for (const auto& direction : kDirections) {
                client.send(attack_message(session, 1, sequence++, direction[0], direction[1]));
            }
            std::this_thread::sleep_for(kTurnPause);
            continue;
        }
        if (boss == nullptr) return std::nullopt;
        const std::optional<dcdc::test::Step> step =
            floor_step((*state)["floor"]["rows"], (*player)["x"].get<int>(),
                       (*player)["y"].get<int>(), (*boss)["x"].get<int>(),
                       (*boss)["y"].get<int>());
        if (!step.has_value()) return std::nullopt;
        client.send(movement_message(session, 1, sequence++, step->dx, step->dy));
        std::this_thread::sleep_for(kTurnPause);
    }
    return std::nullopt;
}

// Expedition with the real engine: selection, combat, a loadout switch, a reconnection, the
// boss kill and the floor transition. Seed 8 spawns an enemy next to the player; the walk loop
// below only runs if a content change moves it.
int run_engine_expedition_checks(const std::string& content_directory) {
    std::cout << "real engine expedition over loopback (" << content_directory << ")\n";
    const int failures_before = g_failures;

    dcdc::SimulationConfig config;
    config.content_directory = content_directory;
    config.seed = 8;
    config.scenario = dcdc::Scenario::expedition;
    std::unique_ptr<dcdc::Simulation> simulation;
    try {
        simulation = dcdc::make_simulation(config);
    } catch (const std::exception& error) {
        check(false, std::string("the catalogue loads: ") + error.what());
        return g_failures - failures_before;
    }

    dcdc::HostOptions options;
    options.port = pick_free_port();
    options.scenario = dcdc::Scenario::expedition;
    RunningHost host(*simulation, options);
    const std::uint16_t port = host.port();

    const auto snapshot_now = [](TestClient& client, dcdc::Id session) -> std::optional<Json> {
        client.send(resync_message(session));
        return client.receive_matching(
            [](const Json& message) { return message["type"] == "snapshot"; }, 3000);
    };

    TestClient client;
    check(client.connect(port),
          "the real expedition host accepts a client on ws://127.0.0.1:" +
              std::to_string(port) + "/");
    client.send(hello_v2());
    const auto selection = client.receive(3000);
    check(selection.has_value() && (*selection)["phase"] == "selection" &&
              (*selection)["weapons"].empty() && (*selection)["activeWeaponSlot"] == -1,
          "the real engine opens in selection without a loadout");

    client.send(select_message(1, 1));
    auto running = client.receive_matching(
        [](const Json& message) {
            return message["type"] == "snapshot" && message["phase"] == "running";
        },
        4000);
    check(running.has_value() && (*running)["runId"] == 1 && (*running)["floorId"] == 1,
          "selecting starts run 1 on floor 1");
    dcdc::Id sequence = 2;
    if (running) {
        check((*running)["weapons"].size() == 2 &&
                  (*running)["weapons"][0]["definition"] == "blade" &&
                  (*running)["weapons"][0]["cooldownTicks"] == 12 &&
                  (*running)["weapons"][1]["cooldownTicks"] == 18,
              "the real catalogue publishes both weapon cadences");
        check((*running)["activeWeaponSlot"] == 0 && (*running)["playerHealth"] == 10,
              "the run starts on the first slot with full health");
        check(has_boss_flag((*running)["entities"]),
              "the generated floor publishes its boss");
        check((*running)["floor"]["rows"].size() > 5 && (*running)["exitAvailable"] == false,
              "the generated floor is published and the exit is sealed");
    }

    // Walk up to the nearest enemy with the shared route search, then hit it with the starting
    // melee weapon. Seed 8 spawns one next to the player, so this normally takes no step.
    std::optional<Json> current = running;
    long long target_id = 0;
    int target_hp = 0;
    int attack_dx = 0;
    int attack_dy = 0;
    for (int attempt = 0; attempt < 30 && current && target_id == 0; ++attempt) {
        if ((*current)["phase"] != "running") break;
        const Json* player =
            actor_at((*current)["entities"], (*current)["playerId"].get<long long>());
        if (player == nullptr) break;
        const Json* nearest = nullptr;
        for (const Json& actor : (*current)["entities"]) {
            if (actor["id"] == (*current)["playerId"]) continue;
            if (nearest == nullptr || actor_distance(actor, *player) < actor_distance(*nearest, *player)) {
                nearest = &actor;
            }
        }
        if (nearest == nullptr) break;
        if (actor_distance(*nearest, *player) == 1) {
            target_id = (*nearest)["id"].get<long long>();
            target_hp = (*nearest)["hp"].get<int>();
            attack_dx = (*nearest)["x"].get<int>() - (*player)["x"].get<int>();
            attack_dy = (*nearest)["y"].get<int>() - (*player)["y"].get<int>();
            break;
        }
        const std::optional<dcdc::test::Step> step =
            floor_step((*current)["floor"]["rows"], (*player)["x"].get<int>(),
                       (*player)["y"].get<int>(), (*nearest)["x"].get<int>(),
                       (*nearest)["y"].get<int>());
        if (!step.has_value()) break;
        client.send(movement_message(1, 1, sequence++, step->dx, step->dy));
        std::this_thread::sleep_for(std::chrono::milliseconds(260));
        current = snapshot_now(client, 1);
    }
    check(target_id != 0, "the player can stand next to an enemy on the generated floor");
    if (target_id != 0) {
        // Stop the retained direction, so the snapshots below are taken while stationary.
        client.send(movement_message(1, 1, sequence++, 0, 0));
        // Two attacks in the same window: the engine keeps the weapon cadence, so only the
        // first one lands.
        client.send(attack_message(1, 1, sequence++, attack_dx, attack_dy));
        client.send(attack_message(1, 1, sequence++, attack_dx, attack_dy));
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        const auto struck = snapshot_now(client, 1);
        check(struck.has_value(), "the engine answers after the attack");
        if (struck) {
            const Json* target = actor_at((*struck)["entities"], target_id);
            const int expected = target_hp - 5; // blade 3 plus the keen_edge passive
            check((target == nullptr && expected <= 0) ||
                      (target != nullptr && (*target)["hp"].get<int>() == expected),
                  "a melee attack through the host deals the weapon damage plus keen_edge once");
            check((*struck)["ack"] == sequence - 1,
                  "both attacks are acknowledged even when one is refused by the cadence");
        }

        client.send(weapon_message(1, 1, sequence++, 1));
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const auto with_wand = snapshot_now(client, 1);
        check(with_wand.has_value() && (*with_wand)["activeWeaponSlot"] == 1,
              "the weapon switch is published by the real engine");

        if (with_wand) {
            const Json* before_target = actor_at((*with_wand)["entities"], target_id);
            const int before_target_hp = before_target ? (*before_target)["hp"].get<int>() : 0;
            const int before_health = (*with_wand)["playerHealth"].get<int>();
            const Json* before_player =
                actor_at((*with_wand)["entities"], (*with_wand)["playerId"].get<long long>());
            int before_x = 0;
            int before_y = 0;
            if (before_player) {
                before_x = (*before_player)["x"].get<int>();
                before_y = (*before_player)["y"].get<int>();
            }

            TestClient replacement;
            check(replacement.connect(port), "a reconnection is accepted during the expedition");
            replacement.send(hello_v2());
            const auto second = replacement.receive(3000);
            check(second.has_value() && (*second)["session"] == 2 &&
                      (*second)["runId"] == 1 && (*second)["phase"] == "running",
                  "the reconnection opens session 2 and keeps the run");
            if (second) {
                check((*second)["activeWeaponSlot"] == 1 &&
                          (*second)["playerHealth"].get<int>() <= before_health,
                      "the reconnection keeps the loadout and does not heal the player");
                check((*second)["floorId"] == (*with_wand)["floorId"],
                      "the reconnection keeps the floor");
                const Json* after_target = actor_at((*second)["entities"], target_id);
                const int after_target_hp = after_target ? (*after_target)["hp"].get<int>() : 0;
                check(after_target_hp == before_target_hp,
                      "the reconnection keeps the damage dealt to the enemies");
                const Json* after_player =
                    actor_at((*second)["entities"], (*second)["playerId"].get<long long>());
                check(after_player && (*after_player)["x"] == before_x &&
                          (*after_player)["y"] == before_y,
                      "the new baseline shows the same position");
            }

            // No fresh input: the held direction was discarded with the old session.
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
            const auto settled = snapshot_now(replacement, 2);
            if (settled) {
                const Json* player =
                    actor_at((*settled)["entities"], (*settled)["playerId"].get<long long>());
                check(player && (*player)["x"] == before_x && (*player)["y"] == before_y,
                      "the reconnected session stays stationary until fresh input");
            }

            // The floor transition with the real engine: defeat the generated boss, then take
            // the exit the engine opens.
            dcdc::Id sequence_two = 1;
            long long highest_floor_one_id = 1;
            for (const Json& actor : (*with_wand)["entities"]) {
                if (actor["id"] == (*with_wand)["playerId"]) continue;
                highest_floor_one_id =
                    std::max(highest_floor_one_id, actor["id"].get<long long>());
            }
            // Back to the blade for both floor fights: it deals more damage per tick than the
            // wand the switch check left active, and every tick spent fighting costs health.
            replacement.send(weapon_message(2, 1, sequence_two++, 0));
            std::this_thread::sleep_for(std::chrono::milliseconds(120));
            const std::optional<Json> floor_one_cleared = fight_until(
                replacement, 2, sequence_two,
                [](const Json& view) { return view["exitAvailable"] == true; });
            check(floor_one_cleared.has_value(),
                  "the real engine opens the exit after the generated boss dies");
            if (floor_one_cleared) {
                const int health_before_exit = (*floor_one_cleared)["playerHealth"].get<int>();
                replacement.send(advance_message(2, 1, sequence_two++));
                const auto floor_two = replacement.receive_matching(
                    [](const Json& message) { return message["floorId"] == 2; }, 4000);
                check(floor_two.has_value() && (*floor_two)["type"] == "snapshot",
                      "taking the exit publishes the floor-two snapshot");
                if (floor_two) {
                    check((*floor_two)["runId"] == 1 && (*floor_two)["session"] == 2 &&
                              (*floor_two)["playerId"] == (*with_wand)["playerId"],
                          "the floor change keeps the run, the session and the player");
                    // The blade selected before the exit is still the active slot.
                    check((*floor_two)["activeWeaponSlot"] == 0 &&
                              (*floor_two)["weapons"] == (*with_wand)["weapons"],
                          "the loadout and the selected slot survive the floor change");
                    check((*floor_two)["playerHealth"].get<int>() <= health_before_exit &&
                              (*floor_two)["playerHealth"].get<int>() > 0,
                          "the floor change keeps the player at its wounded health");
                    check((*floor_two)["exitAvailable"] == false,
                          "the second floor starts sealed");
                    check(has_boss_flag((*floor_two)["entities"]),
                          "the second floor publishes its own boss");
                    const Json* previous_target = actor_at((*floor_two)["entities"], target_id);
                    check(previous_target == nullptr,
                          "no actor of the previous floor survives the change");
                    bool ids_continue = true;
                    for (const Json& actor : (*floor_two)["entities"]) {
                        if (actor["id"] == (*floor_two)["playerId"]) continue;
                        if (actor["id"].get<long long>() <= highest_floor_one_id) {
                            ids_continue = false;
                        }
                    }
                    check(ids_continue,
                          "the second floor allocates ids above the first floor's");

                    // The second boss ends the run: the engine publishes victory on the tick it
                    // dies, so the last floor never takes an exit command.
                    const std::optional<Json> victory = fight_until(
                        replacement, 2, sequence_two,
                        [](const Json& view) { return view["phase"] == "victory"; });
                    check(victory.has_value(),
                          "the real engine ends the run in victory on the second boss");
                    if (victory) {
                        check((*victory)["runId"] == 1 && (*victory)["floorId"] == 2,
                              "victory keeps the run and the floor");
                        const Json* survivor = actor_at(
                            (*victory)["entities"], (*victory)["playerId"].get<long long>());
                        check(survivor != nullptr && (*survivor)["hp"].get<int>() > 0,
                              "the victory view keeps the player that finished the run");
                        check(!has_boss_flag((*victory)["entities"]),
                              "the defeated second boss leaves the victory view");
                    }
                }
            }
            replacement.close();
        }
    }

    client.close();
    return g_failures - failures_before;
}

// ---------------------------------------------------------------------------------------
// Final encounter through the real host and its SQLite restart
// ---------------------------------------------------------------------------------------

// Four one-hit sentinel bosses and a fifth floor whose Warden stands next to the entry. The
// check's host session begins there with that Warden one blade hit from falling, so the
// transition is observed without a full expedition.
std::vector<dcdc::Floor> finale_arena() {
    const std::vector<std::string> rows{"#####", "#...#", "#####"};
    std::vector<dcdc::Floor> floors;
    for (int floor = 1; floor <= 4; ++floor) {
        dcdc::Floor arena;
        arena.grid.rows = rows;
        arena.entry = {1, 1};
        arena.boss = {3, 1};
        arena.spawns = {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}, true}};
        floors.push_back(arena);
    }
    dcdc::Floor final_floor;
    final_floor.grid.rows = rows;
    final_floor.entry = {1, 1};
    final_floor.boss = {3, 1};
    final_floor.spawns = {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}};
    floors.push_back(final_floor);
    return floors;
}

// The reopened profile session: a Vanguard next to a full-health Warden, so one blade hit
// measures the committed Vigor point against the catalogue blade's base damage.
std::vector<dcdc::Floor> vanguard_arena() {
    const std::vector<std::string> rows{"#####", "#...#", "#####"};
    dcdc::Floor first;
    first.grid.rows = rows;
    first.entry = {1, 1};
    first.boss = {3, 1};
    first.spawns = {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}};
    dcdc::Floor second = first;
    second.spawns = {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}, true}};
    return {first, second};
}

void remove_profile_files(const std::string& path) {
    std::remove(path.c_str());
    std::remove((path + "-journal").c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
}

const Json* published_actor(const Json& view, const std::string& definition) {
    if (!view.contains("entities") || !view["entities"].is_array()) return nullptr;
    for (const Json& actor : view["entities"]) {
        if (actor["definition"] == definition) return &actor;
    }
    return nullptr;
}

const Json* published_boss(const Json& view) {
    if (!view.contains("entities") || !view["entities"].is_array()) return nullptr;
    for (const Json& actor : view["entities"]) {
        if (actor["boss"] == true) return &actor;
    }
    return nullptr;
}

// The real loopback host: the fifth Warden falls on the first swing, the Ascendant replaces it
// while the run keeps running, and only the Ascendant's death publishes victory.
std::optional<Json> run_finale_host(dcdc::Simulation& simulation) {
    dcdc::HostOptions options;
    options.port = pick_free_port();
    options.scenario = dcdc::Scenario::expedition;
    RunningHost host(simulation, options);

    TestClient client;
    check(client.connect(host.port()),
          "the real host accepts the finale client on ws://127.0.0.1:" +
              std::to_string(host.port()) + "/");
    client.send(hello_v2());
    const auto initial = client.receive_matching(
        [](const Json& message) {
            return message["type"] == "snapshot" && message["phase"] == "running";
        },
        4000);
    if (!initial) {
        check(false, "the host publishes the running floor five");
        return std::nullopt;
    }
    const Json* warden = published_actor(*initial, "warden");
    check((*initial)["floorId"] == 5 && (*initial)["runId"] == 1,
          "the host session keeps run 1 on floor five");
    check(warden != nullptr && (*warden)["boss"] == true && (*warden)["hp"] == 1,
          "the host publishes the fifth Warden one hit from falling");
    if (warden == nullptr) return std::nullopt;

    const long long warden_id = (*warden)["id"].get<long long>();
    client.send(attack_message(1, 1, 1, 1, 0));
    std::optional<Json> transition;
    for (int attempt = 0; attempt < 20 && !transition; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        client.send(resync_message(1));
        const auto state = client.receive_matching(
            [](const Json& message) { return message["type"] == "snapshot"; }, 2000);
        if (!state) continue;
        if ((*state)["phase"] == "running" &&
            published_actor(*state, "warden_ascendant") != nullptr) {
            transition = state;
        }
    }
    check(transition.has_value(),
          "the Warden's death keeps the run running and publishes the Ascendant");
    if (!transition) return std::nullopt;

    const Json& arrival = *transition;
    const Json* ascendant = published_actor(arrival, "warden_ascendant");
    check(arrival["phase"] == "running" && arrival["exitAvailable"] == false,
          "the replacement stays on floor five in the running phase with the exit shut");
    check(actor_at(arrival["entities"], static_cast<dcdc::Id>(warden_id)) == nullptr,
          "the replaced Warden leaves the published view");
    check(ascendant != nullptr && (*ascendant)["boss"] == true &&
              (*ascendant)["id"].get<long long>() > warden_id,
          "the Ascendant is a distinct boss entity above the Warden's id");
    check(ascendant != nullptr && (*ascendant)["hp"] == 14,
          "the Ascendant publishes its own catalogue health");

    bool premature_victory = false;
    for (int sample = 0; sample < 3; ++sample) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        client.send(resync_message(1));
        const auto state = client.receive_matching(
            [](const Json& message) { return message["type"] == "snapshot"; }, 2000);
        if (!state) break;
        if ((*state)["phase"] != "running") premature_victory = true;
    }
    check(!premature_victory, "no publication reports victory while the Ascendant lives");

    dcdc::Id sequence = 2;
    bool victory_with_ascendant = false;
    const auto won = fight_until(
        client, 1, sequence,
        [](const Json& view) { return view["phase"] == "victory"; },
        [&](const Json& view) {
            if (view["phase"] == "victory" &&
                published_actor(view, "warden_ascendant") != nullptr) {
                victory_with_ascendant = true;
            }
        });
    check(won.has_value(), "the Ascendant's death publishes victory through the host");
    check(!victory_with_ascendant,
          "victory is published only after the Ascendant leaves the view");
    if (!won) return std::nullopt;
    check((*won)["runId"] == 1 && (*won)["floorId"] == 5 &&
              (*won)["exitAvailable"] == false && published_boss(*won) == nullptr,
          "victory keeps run 1 on floor five with no boss and no exit");
    return won;
}

// The reopened host on the same SQLite file: the unlock publishes the Vanguard, and the
// committed Vigor level removes exactly one more health from the Warden than the blade's base.
void run_vanguard_restart(dcdc::Simulation& simulation) {
    dcdc::HostOptions options;
    options.port = pick_free_port();
    options.scenario = dcdc::Scenario::expedition;
    RunningHost host(simulation, options);

    TestClient client;
    check(client.connect(host.port()), "a fresh host session reopens on the same profile");
    client.send(hello_v2());
    const auto selection = client.receive_matching(
        [](const Json& message) {
            return message["type"] == "snapshot" && message["phase"] == "selection";
        },
        4000);
    bool vanguard_listed = false;
    if (selection) {
        for (const Json& character : (*selection)["characters"]) {
            if (character == "vanguard") vanguard_listed = true;
        }
    }
    check(vanguard_listed, "the reopened selection publishes the unlocked vanguard");
    client.send(select_message(1, 1, "vanguard"));
    const auto running = client.receive_matching(
        [](const Json& message) {
            return message["type"] == "snapshot" && message["phase"] == "running";
        },
        4000);
    check(running.has_value() && (*running)["playerHealth"] == 14,
          "the reopened host starts the vanguard at its catalogue health");
    if (!running) return;
    const Json* boss = published_boss(*running);
    check((*running)["weapons"].size() == 1 &&
              (*running)["weapons"][0]["definition"] == "blade" &&
              (*running)["weapons"][0]["damage"] == 3,
          "the vanguard publishes the single blade at its base damage");
    check(boss != nullptr && (*boss)["definition"] == "warden" && (*boss)["hp"] == 16,
          "the reopened floor publishes the Warden at full health");
    if (boss == nullptr) return;

    client.send(attack_message(1, 1, 2, 1, 0));
    std::optional<Json> struck;
    for (int attempt = 0; attempt < 20 && !struck; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        client.send(resync_message(1));
        const auto state = client.receive_matching(
            [](const Json& message) { return message["type"] == "snapshot"; }, 2000);
        if (!state) continue;
        const Json* after = published_boss(*state);
        if (after != nullptr && (*after)["hp"] == 12) struck = state;
    }
    check(struck.has_value(),
          "the committed vigor adds exactly one to the vanguard's blade (16 -> 12)");
}

int run_engine_finale_checks(const std::string& content_directory) {
    std::cout << "final encounter host and SQLite over loopback (" << content_directory << ")\n";
    const int failures_before = g_failures;
    const std::string profile_path =
        "dcdc_host_finale_" + std::to_string(Clock::now().time_since_epoch().count()) + ".sqlite";
    remove_profile_files(profile_path);

    dcdc::SimulationConfig config;
    config.content_directory = content_directory;
    config.seed = 21;
    config.scenario = dcdc::Scenario::expedition;
    config.floors = 5;
    config.profile_path = profile_path;

    std::unique_ptr<dcdc::Simulation> simulation;
    try {
        simulation = dcdc::make_arena_simulation(config, finale_arena());
    } catch (const std::exception& error) {
        check(false, std::string("the finale arena loads: ") + error.what());
        remove_profile_files(profile_path);
        return g_failures - failures_before;
    }

    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    check(simulation->view().run_key == std::string("run-1"),
          "the temporary profile allocates run-1 to the first run");
    for (int floor = 1; floor <= 4; ++floor) {
        simulation->step({dcdc::AttackAt{1, 0}});
        check(simulation->view().exit_available,
              "floor " + std::to_string(floor) + " opens its exit after its one-hit boss");
        simulation->step({dcdc::AdvanceFloor{}});
    }
    for (int hit = 0; hit < 3; ++hit) {
        simulation->step({dcdc::AttackAt{1, 0}});
        for (int tick = 0; tick < 11; ++tick) simulation->step({});
    }
    const dcdc::GameView prepared = simulation->view();
    const dcdc::ActorView* prepared_boss = nullptr;
    for (const dcdc::ActorView& actor : prepared.entities) {
        if (actor.boss) prepared_boss = &actor;
    }
    check(prepared.phase == dcdc::Phase::running &&
              prepared.floor_id.value_or(0) == dcdc::Id{5} &&
              prepared_boss != nullptr && prepared_boss->definition == "warden" &&
              prepared_boss->hp == 1,
          "the host session begins with the fifth Warden one hit from falling");

    const std::optional<Json> won = run_finale_host(*simulation);
    if (!won) {
        remove_profile_files(profile_path);
        return g_failures - failures_before;
    }

    const dcdc::Profile earned = dcdc::load_profile(profile_path);
    check(earned.upgrades.count("vigor") == 1 && earned.upgrades.at("vigor") == 1,
          "the victory commits exactly one durable vigor level");
    check(earned.unlocks.count("vanguard") == 1,
          "the victory commits the vanguard unlock on the same database");

    dcdc::SimulationConfig review_config = config;
    review_config.floors = 2;
    std::unique_ptr<dcdc::Simulation> review;
    try {
        review = dcdc::make_arena_simulation(review_config, vanguard_arena());
    } catch (const std::exception& error) {
        check(false, std::string("the reopened arena loads: ") + error.what());
        remove_profile_files(profile_path);
        return g_failures - failures_before;
    }
    run_vanguard_restart(*review);

    remove_profile_files(profile_path);
    return g_failures - failures_before;
}
#endif

} // namespace

int main(int argc, char* argv[]) {
    lws_set_log_level(LLL_ERR, nullptr);

#ifdef DCDC_HAVE_CORE
    if (argc >= 3) {
        const std::string mode = argv[1];
        if (mode == "--engine") {
            const int failures = run_engine_checks(argv[2]);
            return failures == 0 ? 0 : 1;
        }
        if (mode == "--engine-expedition") {
            const int failures = run_engine_expedition_checks(argv[2]);
            return failures == 0 ? 0 : 1;
        }
        if (mode == "--engine-finale") {
            const int failures = run_engine_finale_checks(argv[2]);
            return failures == 0 ? 0 : 1;
        }
    }
#endif
    (void)argc;
    (void)argv;

    const Json fixture = parse(read_file(DCDC_FIXTURE_PATH));
    if (fixture.is_discarded() || !fixture.is_object()) {
        std::cerr << "cannot read the shared fixture at " << DCDC_FIXTURE_PATH << "\n";
        return 1;
    }
    const Json expedition_fixture = parse(read_file(DCDC_EXPEDITION_FIXTURE_PATH));
    if (expedition_fixture.is_discarded() || !expedition_fixture.is_object()) {
        std::cerr << "cannot read the expedition fixture at " << DCDC_EXPEDITION_FIXTURE_PATH
                  << "\n";
        return 1;
    }

    run_codec_tests(fixture);
    run_live_tests();
    run_v2_codec_tests(expedition_fixture);
    run_v2_live_tests(expedition_fixture);

    if (g_failures == 0) {
        std::cout << "all host checks passed\n";
        return 0;
    }
    std::cout << g_failures << " host check(s) failed\n";
    return 1;
}
