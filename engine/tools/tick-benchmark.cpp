// Reproducible tick-cost harness for the DCDC simulation.
//
// It builds a fixed expedition arena through the engine's internal `make_arena_simulation`
// factory and drives the real `Simulation::step` with one identical command stream for every
// configuration. The measured region contains the command-batch lookup and Simulation::step: catalogue loading, arena setup,
// warmup, views and output stay outside the timed loop.
//
// Scope: this tool owns no gameplay logic. It is not part of the host or the core library; it
// links `dcdc_core` and includes the internal arena header, exactly like the native test target.
//
// Usage:
//   dcdc_tick_benchmark [--content <dir>] [--out-dir <dir>] [--ticks <n>] [--warmup <n>]
//                       [--repetitions <n>] [--participants 1,2,4]
//
// Outputs, under the ignored build path:
//   <out-dir>/summary.json      environment, fixture work, equivalence and latency summary
//   <out-dir>/tick-samples.csv  every measured per-tick steady_clock duration
//
// The fixture is an open room with a solid border. One player and 99 ordinary enemies occupy
// it: 100 live actors in total. Eight enemies start beside the player and fight immediately;
// the other 91 walk in from Chebyshev rings 60..174 tiles away, so movement and decisions stay
// real for the whole measured window instead of decaying into a jammed scrum. A catalogue
// variant with a very high `initial_hp` for the player and the enemy keeps the actor count
// stable while the damage still lands. The variant and how to derive it from the real
// catalogue are recorded in docs/performance.md.

#include "dungeon.hpp"
#include "simulation.hpp"
#include "test_arena.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_MSC_VER)
#include <intrin.h>
#elif defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
#include <cpuid.h>
#endif

#ifndef DCDC_BENCHMARK_DEFAULT_CONTENT
#define DCDC_BENCHMARK_DEFAULT_CONTENT "data"
#endif
#ifndef DCDC_BENCHMARK_DEFAULT_OUTPUT
#define DCDC_BENCHMARK_DEFAULT_OUTPUT "benchmark-results"
#endif
#ifndef DCDC_BENCHMARK_BUILD_TYPE
#define DCDC_BENCHMARK_BUILD_TYPE "unknown"
#endif
#ifndef DCDC_BENCHMARK_COMPILER
#define DCDC_BENCHMARK_COMPILER __VERSION__
#endif

namespace {

using dcdc::Id;
using Clock = std::chrono::steady_clock;

constexpr const char* kPlayerDefinition = "wanderer";
constexpr const char* kEnemyDefinition = "sentinel";
constexpr std::uint64_t kSeed = 20261128;
// One player plus 99 enemies: the verification target of approximately 100 entities.
constexpr int kEnemyCount = 99;
// Eight enemies fight at the centre; the rest walk in from far rings for the whole measurement.
constexpr int kNearEnemies = 8;
constexpr int kArenaWidth = 361;
constexpr int kArenaHeight = 361;
constexpr int kFarRingBase = 60;
constexpr int kFarRingStep = 6;
constexpr int kFarRings = 20;
// Movement cadence the expedition applies to the player and to enemies.
constexpr Id kMovementCadence = 6;

struct Options {
    std::string content = DCDC_BENCHMARK_DEFAULT_CONTENT;
    std::string out_dir = DCDC_BENCHMARK_DEFAULT_OUTPUT;
    int ticks = 1000;
    int warmup = 120;
    int repetitions = 3;
    std::vector<unsigned> participants{1, 2, 4};
};

void print_usage(std::ostream& stream) {
    stream << "usage: dcdc_tick_benchmark [--content <dir>] [--out-dir <dir>] [--ticks <n>]\n"
              "                          [--warmup <n>] [--repetitions <n>]\n"
              "                          [--participants 1,2,4]\n";
}

bool parse_int(const std::string& text, int& value) {
    try {
        std::size_t consumed = 0;
        const int parsed = std::stoi(text, &consumed);
        if (consumed != text.size()) return false;
        value = parsed;
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::vector<unsigned> parse_participants(const std::string& text) {
    std::vector<unsigned> values;
    std::stringstream stream(text);
    std::string item;
    while (std::getline(stream, item, ',')) {
        int value = 0;
        if (!parse_int(item, value) || value < 1 || value > 4) return {};
        const unsigned participants = static_cast<unsigned>(value);
        if (std::find(values.begin(), values.end(), participants) == values.end()) {
            values.push_back(participants);
        }
    }
    return values;
}

std::optional<Options> parse_options(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string flag = argv[index];
        const bool has_value = index + 1 < argc;
        if (flag == "--help" || flag == "-h") {
            print_usage(std::cout);
            return std::nullopt;
        }
        if (!has_value) {
            std::cerr << "dcdc_tick_benchmark: " << flag << " needs a value\n";
            return std::nullopt;
        }
        const std::string value = argv[++index];
        if (flag == "--content") {
            options.content = value;
        } else if (flag == "--out-dir") {
            options.out_dir = value;
        } else if (flag == "--participants") {
            options.participants = parse_participants(value);
            if (options.participants.empty()) {
                std::cerr << "dcdc_tick_benchmark: --participants takes 1..4 values, e.g. 1,2,4\n";
                return std::nullopt;
            }
        } else if (flag == "--ticks" || flag == "--warmup" || flag == "--repetitions") {
            int parsed = 0;
            if (!parse_int(value, parsed) || parsed < 0) {
                std::cerr << "dcdc_tick_benchmark: " << flag << " needs a non-negative integer\n";
                return std::nullopt;
            }
            if (flag == "--ticks") options.ticks = parsed;
            else if (flag == "--warmup") options.warmup = parsed;
            else options.repetitions = parsed;
        } else {
            std::cerr << "dcdc_tick_benchmark: unknown option " << flag << "\n";
            return std::nullopt;
        }
    }
    if (options.ticks <= 0 || options.repetitions <= 0) {
        std::cerr << "dcdc_tick_benchmark: --ticks and --repetitions must be positive\n";
        return std::nullopt;
    }
    return options;
}

// One tile on the perimeter of the Chebyshev square of the given radius around the centre.
dcdc::Tile ring_tile(dcdc::Tile centre, int radius, int index) {
    if (index < 2 * radius) return dcdc::Tile{centre.x - radius + index, centre.y - radius};
    if (index < 4 * radius) return dcdc::Tile{centre.x + radius, centre.y - radius + (index - 2 * radius)};
    if (index < 6 * radius) return dcdc::Tile{centre.x + radius - (index - 4 * radius), centre.y + radius};
    return dcdc::Tile{centre.x - radius, centre.y + radius - (index - 6 * radius)};
}

// The fixture floor: a solid border around one open room. The player stands in the middle.
// Eight enemies fill the adjacent and distance-two tiles, which is the combat scrum the player
// attacks into. The remaining 91 spawn on Chebyshev rings 60..174: at one tile every six ticks
// they need 360..1044 ticks to arrive, so most of them move for the entire measured window.
dcdc::Floor combat_arena() {
    dcdc::Floor floor;
    floor.grid.rows.assign(static_cast<std::size_t>(kArenaHeight),
                           std::string(static_cast<std::size_t>(kArenaWidth), '#'));
    for (int y = 1; y < kArenaHeight - 1; ++y) {
        for (int x = 1; x < kArenaWidth - 1; ++x) {
            floor.grid.rows[static_cast<std::size_t>(y)][static_cast<std::size_t>(x)] = '.';
        }
    }
    floor.entry = dcdc::Tile{kArenaWidth / 2, kArenaHeight / 2};
    // The exit tile exists but is never used: the fixture has no boss and no floor transition.
    floor.boss = dcdc::Tile{kArenaWidth - 2, kArenaHeight - 2};
    floor.mandatory.push_back(floor.entry);
    floor.mandatory.push_back(floor.boss);

    // Adjacent and distance-two enemies. The east neighbour receives the player's attacks.
    const dcdc::Tile near_offsets[kNearEnemies] = {
        {1, 0}, {-1, 0}, {0, 1}, {0, -1}, {2, 0}, {-2, 0}, {0, 2}, {0, -2}};
    for (const dcdc::Tile& offset : near_offsets) {
        floor.spawns.push_back(dcdc::Spawn{
            kEnemyDefinition, dcdc::Tile{floor.entry.x + offset.x, floor.entry.y + offset.y}});
    }

    // Deterministic far ring positions, then an even selection of the required count.
    struct RingPosition {
        int x;
        int y;
    };
    std::vector<RingPosition> ring_positions;
    for (int ring = 0; ring < kFarRings; ++ring) {
        const int radius = kFarRingBase + ring * kFarRingStep;
        for (int slot = 0; slot < 5; ++slot) {
            const dcdc::Tile tile = ring_tile(floor.entry, radius, (slot * 8 * radius) / 5);
            ring_positions.push_back(RingPosition{tile.x, tile.y});
        }
    }

    const std::size_t wanted = static_cast<std::size_t>(kEnemyCount - kNearEnemies);
    for (std::size_t index = 0; index < wanted; ++index) {
        const std::size_t slot = (index * ring_positions.size()) / wanted;
        floor.spawns.push_back(
            dcdc::Spawn{kEnemyDefinition, dcdc::Tile{ring_positions[slot].x, ring_positions[slot].y}});
    }
    return floor;
}

// The command stream is identical for every participant count, repetition and comparison pass.
// Batches are built once; each sample includes their lookup followed by Simulation::step.
// Tick 1 is the selection tick; the first running tick is 2.
constexpr Id kPlayerAttackCooldownTicks = 12; // the "blade" cadence in the content variant

class CommandScript {
public:
    CommandScript() {
        attacks_[0].push_back(dcdc::AttackAt{1, 0});
        attacks_[1].push_back(dcdc::AttackAt{0, 1});
        attacks_[2].push_back(dcdc::AttackAt{-1, 0});
        attacks_[3].push_back(dcdc::AttackAt{0, -1});
        // The opening tick also sends a stationary movement command: the step check still runs
        // once per movement cadence without changing any position.
        opening_ = attacks_[0];
        opening_.insert(opening_.begin(), dcdc::SetMovement{0, 0});
    }

    const std::vector<dcdc::Command>& for_tick(Id tick) const {
        if (tick == 2) return opening_;
        // Rotate the direction per accepted attack. The blade cadence is 12 ticks, so changing
        // the direction every 12 ticks spreads damage over all four adjacent enemies instead of
        // always hitting the same one.
        const std::size_t index =
            static_cast<std::size_t>((tick / kPlayerAttackCooldownTicks) % 4);
        return attacks_[index];
    }

private:
    std::vector<dcdc::Command> opening_;
    std::array<std::vector<dcdc::Command>, 4> attacks_;
};

dcdc::SimulationConfig simulation_config(const Options& options, unsigned participants) {
    dcdc::SimulationConfig config;
    config.content_directory = options.content;
    config.seed = kSeed;
    config.scenario = dcdc::Scenario::expedition;
    config.participants = participants;
    // No profile path: no SQLite file is opened and the run stays deterministic.
    return config;
}

// Custom historical 64-bit hash: XOR/multiply with seed 1469598103934665603.
// Numeric state fields mix whole words; string/file contents mix bytes.
std::uint64_t custom64_bytes(const void* data, std::size_t size, std::uint64_t hash) {
    const auto* bytes = static_cast<const unsigned char*>(data);
    for (std::size_t index = 0; index < size; ++index) {
        hash ^= bytes[index];
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::uint64_t custom64_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return 0;
    std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    return custom64_bytes(bytes.data(), bytes.size(), 1469598103934665603ULL);
}

void mix(std::uint64_t& hash, std::uint64_t value) {
    hash ^= value;
    hash *= 1099511628211ULL;
}

void mix(std::uint64_t& hash, const std::string& text) {
    mix(hash, static_cast<std::uint64_t>(text.size()));
    hash = custom64_bytes(text.data(), text.size(), hash);
}

void mix_number(std::uint64_t& hash, long long value) {
    mix(hash, static_cast<std::uint64_t>(value));
}

// A stable hash of the client-visible state. Public GameView only: internal cooldowns, held
// input and pending intents are not exposed, so this is not a canonical-state hash.
std::uint64_t hash_view(const dcdc::GameView& view) {
    std::uint64_t hash = 1469598103934665603ULL;
    mix_number(hash, static_cast<long long>(view.phase));
    mix_number(hash, static_cast<long long>(view.tick));
    mix_number(hash, view.run_id.has_value() ? static_cast<long long>(*view.run_id) : -1);
    mix_number(hash, view.floor_id.has_value() ? static_cast<long long>(*view.floor_id) : -1);
    mix_number(hash, view.player_id.has_value() ? static_cast<long long>(*view.player_id) : -1);
    mix_number(hash, view.player_health);
    mix_number(hash, view.active_weapon_slot);
    mix_number(hash, static_cast<long long>(view.ticks_until_attack));
    mix_number(hash, view.exit_available ? 1 : 0);
    mix_number(hash, static_cast<long long>(view.coins));
    mix(hash, view.run_key);
    for (const std::string& character : view.characters) mix(hash, character);
    if (view.floor.has_value()) {
        for (const std::string& row : view.floor->rows) mix(hash, row);
    }
    for (const dcdc::ActorView& actor : view.entities) {
        mix_number(hash, static_cast<long long>(actor.id));
        mix_number(hash, static_cast<long long>(actor.kind));
        mix(hash, actor.definition);
        mix_number(hash, actor.x);
        mix_number(hash, actor.y);
        mix_number(hash, actor.hp);
        mix_number(hash, actor.boss ? 1 : 0);
    }
    for (const dcdc::WeaponView& weapon : view.weapons) {
        mix_number(hash, static_cast<long long>(weapon.slot));
        mix(hash, weapon.definition);
        mix_number(hash, static_cast<long long>(weapon.kind));
        mix_number(hash, weapon.damage);
        mix_number(hash, weapon.range);
        mix_number(hash, static_cast<long long>(weapon.cooldown_ticks));
    }
    for (const dcdc::ShopOfferView& offer : view.shop_offers) {
        mix(hash, offer.id);
        mix_number(hash, static_cast<long long>(offer.price));
    }
    return hash;
}

// Empty when both public views are identical; otherwise the first field that differs.
std::string compare_views(const dcdc::GameView& left, const dcdc::GameView& right) {
    std::ostringstream out;
    if (left.phase != right.phase) return "phase";
    if (left.tick != right.tick) return "tick";
    if (left.run_id != right.run_id) return "run_id";
    if (left.floor_id != right.floor_id) return "floor_id";
    if (left.player_id != right.player_id) return "player_id";
    if (left.player_health != right.player_health) return "player_health";
    if (left.active_weapon_slot != right.active_weapon_slot) return "active_weapon_slot";
    if (left.ticks_until_attack != right.ticks_until_attack) return "ticks_until_attack";
    if (left.exit_available != right.exit_available) return "exit_available";
    if (left.coins != right.coins) return "coins";
    if (left.run_key != right.run_key) return "run_key";
    if (left.characters != right.characters) return "characters";
    if (left.floor.has_value() != right.floor.has_value()) return "floor presence";
    if (left.floor.has_value() && left.floor->rows != right.floor->rows) return "floor rows";
    if (left.entities.size() != right.entities.size()) {
        out << "entity count " << left.entities.size() << " vs " << right.entities.size();
        return out.str();
    }
    for (std::size_t index = 0; index < left.entities.size(); ++index) {
        const dcdc::ActorView& a = left.entities[index];
        const dcdc::ActorView& b = right.entities[index];
        if (a.id != b.id) { out << "entity id at " << index; return out.str(); }
        if (a.kind != b.kind) { out << "entity " << a.id << " kind"; return out.str(); }
        if (a.definition != b.definition) { out << "entity " << a.id << " definition"; return out.str(); }
        if (a.x != b.x) { out << "entity " << a.id << " x " << a.x << " vs " << b.x; return out.str(); }
        if (a.y != b.y) { out << "entity " << a.id << " y " << a.y << " vs " << b.y; return out.str(); }
        if (a.hp != b.hp) { out << "entity " << a.id << " hp " << a.hp << " vs " << b.hp; return out.str(); }
        if (a.boss != b.boss) { out << "entity " << a.id << " boss"; return out.str(); }
    }
    if (left.weapons.size() != right.weapons.size()) return "weapon count";
    for (std::size_t index = 0; index < left.weapons.size(); ++index) {
        const dcdc::WeaponView& a = left.weapons[index];
        const dcdc::WeaponView& b = right.weapons[index];
        if (a.slot != b.slot) return "weapon slot";
        if (a.definition != b.definition) return "weapon definition";
        if (a.kind != b.kind) return "weapon kind";
        if (a.damage != b.damage) return "weapon damage";
        if (a.range != b.range) return "weapon range";
        if (a.cooldown_ticks != b.cooldown_ticks) return "weapon cooldown";
    }
    if (left.shop_offers.size() != right.shop_offers.size()) return "shop offer count";
    for (std::size_t index = 0; index < left.shop_offers.size(); ++index) {
        if (left.shop_offers[index].id != right.shop_offers[index].id) return "shop offer id";
        if (left.shop_offers[index].price != right.shop_offers[index].price) return "shop offer price";
    }
    return std::string();
}

struct ActorSample {
    int x = 0;
    int y = 0;
    int hp = 0;
};

std::map<Id, ActorSample> index_actors(const dcdc::GameView& view) {
    std::map<Id, ActorSample> actors;
    for (const dcdc::ActorView& actor : view.entities) {
        actors.emplace(actor.id, ActorSample{actor.x, actor.y, actor.hp});
    }
    return actors;
}

struct WorkStats {
    int actors_start = 0;
    int actors_end = 0;
    int actors_min = 0;
    int actors_max = 0;
    long long moved_actor_ticks = 0;
    long long damaged_actor_ticks = 0;
    long long damage_total = 0;
    long long player_hits_taken = 0;
    long long enemy_hits_taken = 0;
    long long actors_appeared = 0;
    long long actors_removed = 0;
    long long distinct_actors_moved = 0;
    long long distinct_actors_damaged = 0;
    // Movement distribution over the measured window, so "active" is not just a total.
    long long movement_ticks = 0;
    long long last_movement_measured_tick = -1;
    long long moves_last_100_ticks = 0;
};

struct VerifyOutcome {
    bool equivalent = true;
    Id compared_ticks = 0;
    std::string first_mismatch;
    std::vector<std::uint64_t> final_hashes;
    WorkStats work;
};

// Drive every configuration through the same stream and compare public views tick by tick.
// Untimed: this pass is evidence of equivalence and of the work the timed pass performs.
VerifyOutcome verify_equivalence(const Options& options, const dcdc::Floor& arena,
                                 const CommandScript& script) {
    const std::size_t configs = options.participants.size();
    std::vector<std::unique_ptr<dcdc::Simulation>> sims;
    sims.reserve(configs);
    for (const unsigned participants : options.participants) {
        sims.push_back(dcdc::make_arena_simulation(simulation_config(options, participants),
                                                   std::vector<dcdc::Floor>{arena}));
    }

    VerifyOutcome outcome;
    outcome.final_hashes.assign(configs, 0);

    for (auto& simulation : sims) simulation->step({dcdc::SelectCharacter{kPlayerDefinition}});

    std::vector<dcdc::GameView> previous;
    previous.reserve(configs);
    for (const auto& simulation : sims) previous.push_back(simulation->view());

    std::set<Id> distinct_moved;
    std::set<Id> distinct_damaged;

    const int total_ticks = 1 + options.warmup + options.ticks;
    for (int tick = 2; tick <= total_ticks; ++tick) {
        for (auto& simulation : sims) simulation->step(script.for_tick(static_cast<Id>(tick)));

        std::vector<dcdc::GameView> current;
        current.reserve(configs);
        for (const auto& simulation : sims) current.push_back(simulation->view());

        if (outcome.equivalent) {
            for (std::size_t index = 1; index < configs; ++index) {
                const std::string mismatch = compare_views(current[0], current[index]);
                if (!mismatch.empty()) {
                    outcome.equivalent = false;
                    std::ostringstream text;
                    text << "tick " << tick << " participants " << options.participants[0] << " vs "
                         << options.participants[index] << ": " << mismatch;
                    outcome.first_mismatch = text.str();
                    break;
                }
            }
        }
        ++outcome.compared_ticks;

        const bool measured = tick > options.warmup + 1;
        if (measured) {
            const int count = static_cast<int>(current[0].entities.size());
            if (outcome.work.actors_start == 0) outcome.work.actors_start = count;
            outcome.work.actors_end = count;
            if (outcome.work.actors_min == 0 || count < outcome.work.actors_min) outcome.work.actors_min = count;
            if (count > outcome.work.actors_max) outcome.work.actors_max = count;

            const std::map<Id, ActorSample> before = index_actors(previous[0]);
            const std::map<Id, ActorSample> after = index_actors(current[0]);
            long long tick_moves = 0;
            for (const auto& entry : after) {
                const auto found = before.find(entry.first);
                if (found == before.end()) {
                    ++outcome.work.actors_appeared;
                    continue;
                }
                if (found->second.x != entry.second.x || found->second.y != entry.second.y) {
                    ++tick_moves;
                    distinct_moved.insert(entry.first);
                }
                if (entry.second.hp < found->second.hp) {
                    ++outcome.work.damaged_actor_ticks;
                    const long long damage = static_cast<long long>(found->second.hp) - entry.second.hp;
                    outcome.work.damage_total += damage;
                    if (current[0].player_id.has_value() && entry.first == *current[0].player_id) {
                        ++outcome.work.player_hits_taken;
                    } else {
                        ++outcome.work.enemy_hits_taken;
                    }
                    distinct_damaged.insert(entry.first);
                }
            }
            outcome.work.moved_actor_ticks += tick_moves;
            if (tick_moves > 0) {
                ++outcome.work.movement_ticks;
                const long long measured_index =
                    static_cast<long long>(tick) - (options.warmup + 2);
                outcome.work.last_movement_measured_tick = measured_index;
                if (measured_index >= options.ticks - 100) {
                    outcome.work.moves_last_100_ticks += tick_moves;
                }
            }
            for (const auto& entry : before) {
                if (after.find(entry.first) == after.end()) ++outcome.work.actors_removed;
            }
        }

        if (tick == total_ticks) {
            for (std::size_t index = 0; index < configs; ++index) {
                outcome.final_hashes[index] = hash_view(current[index]);
            }
        }
        previous = std::move(current);
    }

    outcome.work.distinct_actors_moved = static_cast<long long>(distinct_moved.size());
    outcome.work.distinct_actors_damaged = static_cast<long long>(distinct_damaged.size());
    return outcome;
}

struct RepResult {
    int measured_ticks = 0;
    long long total_ns = 0;
    std::vector<long long> samples_ns;
    int actors_start = 0;
    int actors_end = 0;
    dcdc::Phase phase = dcdc::Phase::selection;
    std::uint64_t final_hash = 0;
};

// Each sample times the prebuilt command-batch lookup plus Simulation::step.
// The outer wall timer also includes sample recording and loop/clock overhead.
// Warmup, setup and view() calls are outside both timers.
RepResult measure_rep(const Options& options, const dcdc::Floor& arena, unsigned participants,
                      const CommandScript& script) {
    const auto simulation = dcdc::make_arena_simulation(simulation_config(options, participants),
                                                        std::vector<dcdc::Floor>{arena});
    simulation->step({dcdc::SelectCharacter{kPlayerDefinition}});
    for (int tick = 2; tick <= options.warmup + 1; ++tick) {
        simulation->step(script.for_tick(static_cast<Id>(tick)));
    }

    const dcdc::GameView start = simulation->view();
    RepResult result;
    result.measured_ticks = options.ticks;
    result.actors_start = static_cast<int>(start.entities.size());
    result.samples_ns.reserve(static_cast<std::size_t>(options.ticks));

    const auto begin = Clock::now();
    for (int index = 0; index < options.ticks; ++index) {
        const Id tick = static_cast<Id>(options.warmup + 2 + index);
        const auto before = Clock::now();
        simulation->step(script.for_tick(tick));
        const auto after = Clock::now();
        result.samples_ns.push_back(
            std::chrono::duration_cast<std::chrono::nanoseconds>(after - before).count());
    }
    const auto end = Clock::now();
    result.total_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count();

    const dcdc::GameView finish = simulation->view();
    result.actors_end = static_cast<int>(finish.entities.size());
    result.phase = finish.phase;
    result.final_hash = hash_view(finish);
    return result;
}

long long percentile_nearest_rank(const std::vector<long long>& sorted, double fraction) {
    if (sorted.empty()) return 0;
    const double rank = fraction * static_cast<double>(sorted.size());
    std::size_t index = static_cast<std::size_t>(std::ceil(rank));
    if (index == 0) index = 1;
    if (index > sorted.size()) index = sorted.size();
    return sorted[index - 1];
}

double mean(const std::vector<long long>& values) {
    if (values.empty()) return 0.0;
    long double total = 0.0L;
    for (const long long value : values) total += static_cast<long double>(value);
    return static_cast<double>(total / static_cast<long double>(values.size()));
}

std::string hex64(std::uint64_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

std::string os_name() {
#if defined(_WIN32)
    return "windows";
#elif defined(__linux__)
    return "linux";
#elif defined(__APPLE__)
    return "macos";
#else
    return "unknown";
#endif
}

std::string cpu_brand() {
#if defined(_MSC_VER)
    int regs[4] = {0, 0, 0, 0};
    char brand[49] = {};
    for (int leaf = 0x80000002; leaf <= 0x80000004; ++leaf) {
        __cpuid(regs, leaf);
        std::memcpy(brand + (leaf - 0x80000002) * 16, regs, 16);
    }
#elif defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
    char brand[49] = {};
    for (unsigned leaf = 0x80000002u; leaf <= 0x80000004u; ++leaf) {
        unsigned regs[4] = {0, 0, 0, 0};
        __cpuid(leaf, regs[0], regs[1], regs[2], regs[3]);
        std::memcpy(brand + (leaf - 0x80000002u) * 16, regs, 16);
    }
#else
    return "unknown";
#endif
    std::string text(brand);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\0' || text.back() == '\t')) {
        text.pop_back();
    }
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return "unknown";
    return text.substr(first);
}

std::string utc_timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    gmtime_s(&parts, &now);
#else
    gmtime_r(&now, &parts);
#endif
    char buffer[32] = {};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &parts);
    return buffer;
}

bool write_text_file(const std::string& path, const std::string& contents) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) return false;
    file << contents;
    return static_cast<bool>(file);
}

} // namespace

int main(int argc, char** argv) {
    const std::optional<Options> parsed = parse_options(argc, argv);
    if (!parsed.has_value()) return 2;
    const Options options = *parsed;

    const std::string catalogue_path = options.content + "/catalogue.json";
    const std::uint64_t catalogue_hash = custom64_file(catalogue_path);

    const dcdc::Floor arena = combat_arena();
    const CommandScript script;
    std::cout << "dcdc tick benchmark\n"
              << "  content:      " << options.content << " (catalogue custom64 " << hex64(catalogue_hash) << ")\n"
              << "  fixture:      " << (kEnemyCount + 1) << " live actors (1 player + " << kEnemyCount
              << " enemies), " << kArenaWidth << "x" << kArenaHeight << " open room\n"
              << "  measured:     " << options.ticks << " ticks x " << options.repetitions
              << " repetitions after " << options.warmup << " warmup ticks\n"
              << "  participants: ";
    for (std::size_t index = 0; index < options.participants.size(); ++index) {
        if (index != 0) std::cout << ", ";
        std::cout << options.participants[index];
    }
    std::cout << "\n";

    const VerifyOutcome verification = verify_equivalence(options, arena, script);
    std::cout << "  equivalence:  " << (verification.equivalent ? "public views equal" : "MISMATCH")
              << " over " << verification.compared_ticks << " ticks"
              << " (public GameView only; internal state not exposed)\n";
    if (!verification.equivalent) std::cout << "  first diff:   " << verification.first_mismatch << "\n";
    std::cout << "  work:         actors " << verification.work.actors_min << ".."
              << verification.work.actors_max << ", " << verification.work.moved_actor_ticks
              << " actor moves, " << verification.work.damaged_actor_ticks << " damage events ("
              << verification.work.damage_total << " hp)\n";

    nlohmann::json summary;
    summary["harness"] = "dcdc_tick_benchmark";
    summary["mode"] = "measure-and-verify";
    summary["hash_algorithm"] = "custom64: seed 1469598103934665603; XOR then multiply by 1099511628211; byte-mixed catalogue/strings, word-mixed numeric state";
    summary["generated_at_utc"] = utc_timestamp();
    summary["environment"] = {
        {"os", os_name()},
        {"cpu", cpu_brand()},
        {"hardware_concurrency", std::thread::hardware_concurrency()},
        {"pointer_bits", static_cast<unsigned>(sizeof(void*) * 8)},
        {"compiler", DCDC_BENCHMARK_COMPILER},
        {"build_type", DCDC_BENCHMARK_BUILD_TYPE},
        {"cxx_standard", static_cast<long>(__cplusplus)},
        {"clock", "std::chrono::steady_clock"},
    };
    summary["fixture"] = {
        {"description", "open arena with a solid border; player centred; 8 enemies at Manhattan distance 1..2 and 91 walking in from Chebyshev rings 60..174"},
        {"arena_width", kArenaWidth},
        {"arena_height", kArenaHeight},
        {"ring_spawns", {
            {"near_enemies", kNearEnemies},
            {"walking_enemies", kEnemyCount - kNearEnemies},
            {"first_ring", kFarRingBase},
            {"last_ring", kFarRingBase + (kFarRings - 1) * kFarRingStep},
            {"arrival_ticks_first_ring", 6 * kFarRingBase},
            {"arrival_ticks_last_ring", 6 * (kFarRingBase + (kFarRings - 1) * kFarRingStep)},
        }},
        {"content_directory", options.content},
        {"catalogue_custom64", hex64(catalogue_hash)},
        {"seed", kSeed},
        {"player_definition", kPlayerDefinition},
        {"enemy_definition", kEnemyDefinition},
        {"enemies", kEnemyCount},
        {"actors", kEnemyCount + 1},
        {"commands", "SelectCharacter{wanderer}; SetMovement{0,0} on the first running tick; one AttackAt per tick, direction rotating per accepted 12-tick blade attack (east, south, west, north)"},
        {"movement_cadence_ticks", kMovementCadence},
        {"warmup_ticks", options.warmup},
        {"measured_ticks", options.ticks},
        {"repetitions", options.repetitions},
        {"work", {
            {"actors_start", verification.work.actors_start},
            {"actors_end", verification.work.actors_end},
            {"actors_min", verification.work.actors_min},
            {"actors_max", verification.work.actors_max},
            {"actors_stable", verification.work.actors_min == verification.work.actors_max &&
                              verification.work.actors_min == kEnemyCount + 1},
            {"moved_actor_ticks", verification.work.moved_actor_ticks},
            {"damaged_actor_ticks", verification.work.damaged_actor_ticks},
            {"damage_total", verification.work.damage_total},
            {"player_hits_taken", verification.work.player_hits_taken},
            {"enemy_hits_taken", verification.work.enemy_hits_taken},
            {"actors_appeared", verification.work.actors_appeared},
            {"actors_removed", verification.work.actors_removed},
            {"distinct_actors_moved", verification.work.distinct_actors_moved},
            {"distinct_actors_damaged", verification.work.distinct_actors_damaged},
            {"movement_ticks", verification.work.movement_ticks},
            {"last_movement_measured_tick", verification.work.last_movement_measured_tick},
            {"moves_last_100_ticks", verification.work.moves_last_100_ticks},
        }},
    };
    nlohmann::json equivalence = {
        {"compared_ticks", verification.compared_ticks},
        {"equal", verification.equivalent},
        {"first_mismatch", verification.first_mismatch},
        {"scope", "public GameView only (phase, tick, ids, floor, actors, loadout, health, cadence, coins); "
                  "internal cooldowns, held input, pending intents and random streams are not exposed and were not compared"},
    };
    nlohmann::json hashes = nlohmann::json::object();
    for (std::size_t index = 0; index < options.participants.size(); ++index) {
        hashes[std::to_string(options.participants[index])] = hex64(verification.final_hashes[index]);
    }
    equivalence["final_public_state_hash"] = hashes;
    summary["equivalence"] = equivalence;

    std::ostringstream csv;
    csv << "participants,repetition,tick,latency_ns\n";

    nlohmann::json configurations = nlohmann::json::array();
    std::cout << "\n  participants   p50 us   p95 us   mean us   ticks/s   actors start/end\n";
    for (std::size_t config_index = 0; config_index < options.participants.size(); ++config_index) {
        const unsigned participants = options.participants[config_index];
        nlohmann::json configuration;
        configuration["participants"] = participants;

        std::vector<long long> all_samples;
        all_samples.reserve(static_cast<std::size_t>(options.ticks * options.repetitions));
        nlohmann::json reps = nlohmann::json::array();
        long long total_ns_all = 0;
        int actors_start = 0;
        int actors_end = 0;
        bool phases_running = true;

        for (int repetition = 1; repetition <= options.repetitions; ++repetition) {
            const RepResult rep = measure_rep(options, arena, participants, script);
            // Validate timed runs after timing; a matching untimed pass alone is insufficient.
            if (rep.final_hash != verification.final_hashes[config_index] ||
                rep.actors_start != kEnemyCount + 1 || rep.actors_end != verification.work.actors_end ||
                rep.phase != dcdc::Phase::running) {
                std::cerr << "dcdc_tick_benchmark: timed repetition " << repetition
                          << " participants " << participants << " disagrees with the untimed public reference\n";
                return 1;
            }
            total_ns_all += rep.total_ns;
            actors_start = rep.actors_start;
            actors_end = rep.actors_end;
            if (rep.phase != dcdc::Phase::running) phases_running = false;

            std::vector<long long> sorted = rep.samples_ns;
            std::sort(sorted.begin(), sorted.end());
            const double total_ms = static_cast<double>(rep.total_ns) / 1.0e6;
            const double ticks_per_second = rep.total_ns == 0
                                                ? 0.0
                                                : static_cast<double>(rep.measured_ticks) * 1.0e9 /
                                                      static_cast<double>(rep.total_ns);
            reps.push_back({
                {"repetition", repetition},
                {"measured_ticks", rep.measured_ticks},
                {"total_ms", total_ms},
                {"p50_ns", percentile_nearest_rank(sorted, 0.50)},
                {"p95_ns", percentile_nearest_rank(sorted, 0.95)},
                {"mean_ns", mean(rep.samples_ns)},
                {"ticks_per_second", ticks_per_second},
                {"actors_start", rep.actors_start},
                {"actors_end", rep.actors_end},
                {"phase", static_cast<int>(rep.phase)},
                {"final_public_state_hash", hex64(rep.final_hash)},
            });

            for (int index = 0; index < rep.measured_ticks; ++index) {
                csv << participants << ',' << repetition << ',' << index << ','
                    << rep.samples_ns[static_cast<std::size_t>(index)] << '\n';
            }
            all_samples.insert(all_samples.end(), rep.samples_ns.begin(), rep.samples_ns.end());
        }

        std::sort(all_samples.begin(), all_samples.end());
        const double total_seconds = static_cast<double>(total_ns_all) / 1.0e9;
        const double aggregate_ticks_per_second =
            total_seconds == 0.0 ? 0.0 : static_cast<double>(all_samples.size()) / total_seconds;

        configuration["repetitions"] = reps;
        configuration["aggregate"] = {
            {"samples", all_samples.size()},
            {"p50_ns", percentile_nearest_rank(all_samples, 0.50)},
            {"p95_ns", percentile_nearest_rank(all_samples, 0.95)},
            {"mean_ns", mean(all_samples)},
            {"min_ns", all_samples.empty() ? 0 : all_samples.front()},
            {"max_ns", all_samples.empty() ? 0 : all_samples.back()},
            {"total_ms", static_cast<double>(total_ns_all) / 1.0e6},
            {"ticks_per_second", aggregate_ticks_per_second},
        };
        configuration["actors_start"] = actors_start;
        configuration["actors_end"] = actors_end;
        configuration["actors_stable"] = actors_start == actors_end && actors_start == kEnemyCount + 1;
        configuration["phases_running"] = phases_running;
        configurations.push_back(configuration);

        std::cout << "  " << std::setw(12) << participants << "   " << std::setw(7) << std::fixed
                  << std::setprecision(2)
                  << static_cast<double>(percentile_nearest_rank(all_samples, 0.50)) / 1000.0 << "   "
                  << std::setw(7)
                  << static_cast<double>(percentile_nearest_rank(all_samples, 0.95)) / 1000.0 << "   "
                  << std::setw(7) << mean(all_samples) / 1000.0 << "   " << std::setw(7)
                  << static_cast<long long>(aggregate_ticks_per_second) << "   " << actors_start << "/"
                  << actors_end << (phases_running ? "" : " (PHASE CHANGED)") << "\n";
    }
    summary["configurations"] = configurations;

    std::ostringstream summary_text;
    summary_text << std::setw(2) << summary << '\n';

    std::error_code directory_error;
    std::filesystem::create_directories(options.out_dir, directory_error);
    if (directory_error) {
        std::cerr << "dcdc_tick_benchmark: cannot create " << options.out_dir << ": "
                  << directory_error.message() << "\n";
        return 1;
    }

    const std::string summary_path = options.out_dir + "/summary.json";
    const std::string samples_path = options.out_dir + "/tick-samples.csv";
    std::string error;
    if (!write_text_file(summary_path, summary_text.str())) error = "cannot write " + summary_path;
    else if (!write_text_file(samples_path, csv.str())) error = "cannot write " + samples_path;
    if (!error.empty()) {
        std::cerr << "dcdc_tick_benchmark: " << error << "\n";
        return 1;
    }
    std::cout << "\n  wrote: " << summary_path << "\n         " << samples_path << "\n";

    if (!verification.equivalent || verification.work.actors_min != kEnemyCount + 1 ||
        verification.work.actors_max != kEnemyCount + 1) {
        std::cerr << "dcdc_tick_benchmark: fixture was not equivalent or not stable; results are not a "
                     "valid baseline\n";
        return 1;
    }
    return 0;
}
