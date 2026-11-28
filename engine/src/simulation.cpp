#include "content.hpp"
#include "metaprogression.hpp"
#include "movement.hpp"
#include "run.hpp"
#include "simulation.hpp"
#include "test_arena.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace dcdc {
namespace {

constexpr Id kMovementCadence = 6;
// An expedition victory grants this catalogue upgrade, once per run, under grant ordinal 1.
constexpr const char* kVictoryUpgrade = "vigor";
constexpr Id kVictoryGrantOrdinal = 1;
// A failed reward commit stays pending in the live run and is retried about once a second.
constexpr Id kRewardRetryTicks = 60;

// Permanent progression failures are reported and never interrupt play.
void report_profile_error(const std::string& action, const std::exception& error) {
    std::cerr << "dcdc profile: " << action << ": " << error.what() << "\n";
}

std::uint64_t floor_seed(std::uint64_t seed, Id floor) {
    return seed ^ (0x9E3779B97F4A7C15ULL * floor);
}

int sign_of(int value) { return (value > 0) - (value < 0); }

std::vector<ActorView> snapshot_actors(const World& world) {
    std::vector<ActorView> actors;
    actors.reserve(world.entities.size());
    for (const auto& entry : world.entities) actors.push_back(describe_entity(entry.second));
    return actors;
}

// One recorded attack intent; the slot is captured when the command is consumed, so a later
// weapon switch in the same batch cannot rewrite an earlier attack.
struct PendingAttack { int dx = 0; int dy = 0; int slot = -1; };
struct PendingReward {
    Id run_id;
    RewardGrant grant;
};
// One enemy decision. Intentions are computed against the frozen tick-start state and applied
// later, so every enemy sees the same positions and health.
struct EnemyMove { Id id = 0; bool attack = false; int dx = 0; int dy = 0; };

// Enemies act individually: attack when the player is in reach and the cooldown allows it,
// otherwise step toward the player along the dominant axis. The caller passes the frozen
// tick-start position, so every partition decides against the same state.
EnemyMove decide_enemy(Tile player, Id tick, const Entity& enemy) {
    EnemyMove move;
    move.id = enemy.id;
    if (enemy.hp <= 0) return move;

    if (tile_distance(player, enemy.position) <= enemy.attack_range && enemy.cooldown_remaining == 0) {
        move.attack = true;
        return move;
    }
    if (tick % kMovementCadence != 0) return move;
    const int dx = player.x - enemy.position.x;
    const int dy = player.y - enemy.position.y;
    if (std::abs(dx) >= std::abs(dy)) {
        move.dx = sign_of(dx);
    } else {
        move.dy = sign_of(dy);
    }
    return move;
}

class FixedStepSimulation final : public Simulation {
public:
    FixedStepSimulation(const SimulationConfig& config, std::vector<Floor> arena_floors)
        : catalogue_(load_catalogue(config.content_directory)),
          scenario_(config.scenario),
          seed_(config.seed),
          participants_(config.participants <= 1 ? 1u : std::min(config.participants, 4u)),
          // The fixture keeps its first-delivery behavior and never opens the profile.
          profile_path_(config.scenario == Scenario::expedition ? config.profile_path : std::string()),
          arena_floors_(std::move(arena_floors)) {
        for (const auto& entry : catalogue_.actors) {
            if (entry.second.kind == ActorKind::player) characters_.push_back(entry.first);
        }
        if (characters_.empty()) {
            throw std::runtime_error("simulation: the catalogue defines no selectable player character");
        }
        // Read the profile before character selection; an unusable database warns and play goes on.
        refresh_profile();
    }

    void step(const std::vector<Command>& commands) override {
        advance_tick(commands);
        // A victory queues its reward; a failed commit stays pending for a later retry.
        flush_pending_rewards();
    }

    void advance_tick(const std::vector<Command>& commands) {
        ++tick_;
        pending_attacks_.clear();
        request_exit_ = false;

        if (phase_ == Phase::selection) {
            for (const Command& command : commands) {
                if (const auto* selection = std::get_if<SelectCharacter>(&command)) {
                    select_character(selection->definition);
                }
            }
            return;
        }
        if (phase_ == Phase::victory || phase_ == Phase::defeat) {
            for (const auto& command : commands) {
                if (std::holds_alternative<ReturnToSelection>(command)) {
                    run_.reset();
                    held_.reset();
                    phase_ = Phase::selection;
                    break;
                }
            }
            return;
        }
        if (phase_ != Phase::running || !run_) return;

        for (const Command& command : commands) {
            if (const auto* movement = std::get_if<SetMovement>(&command)) {
                held_ = *movement;
            } else if (const auto* attack = std::get_if<AttackAt>(&command)) {
                const bool armed = active_weapon(run_->loadout) != nullptr;
                pending_attacks_.push_back(
                    PendingAttack{attack->dx, attack->dy, armed ? static_cast<int>(run_->loadout.active_slot) : -1});
            } else if (const auto* weapon = std::get_if<SelectWeapon>(&command)) {
                switch_weapon(run_->loadout, weapon->slot);
            } else if (std::get_if<AdvanceFloor>(&command) != nullptr) {
                if (exit_available()) request_exit_ = true;
            } else if (const auto* purchase = std::get_if<BuyOffer>(&command)) {
                // Purchases resolve here, in batch order, against the shop window and balance
                // at the start of the tick. AdvanceFloor and this tick's defeats land in phase
                // 5, so an AdvanceFloor earlier in the same batch does not close the shop for a
                // later purchase, and a boss killed in this batch opens it from the next tick.
                buy_offer(*run_, catalogue_, purchase->offer);
            }
        }

        if (scenario_ == Scenario::fixture) {
            // The fixture scenario stays the movement sandbox of the first delivery.
            if (tick_ % kMovementCadence == 0 && held_) move_player(*run_, *held_);
            return;
        }
        expedition_tick(*run_);
    }

    void clear_input() override { held_.reset(); }

    GameView view() const override {
        if (run_ && phase_ != Phase::selection) return describe_run(*run_, catalogue_, tick_, characters_, phase_);

        GameView view;
        view.phase = Phase::selection;
        view.tick = tick_;
        view.characters = characters_;
        return view;
    }

private:
    void select_character(const std::string& definition_id) {
        if (phase_ != Phase::selection) return;
        const auto definition = catalogue_.actors.find(definition_id);
        if (definition == catalogue_.actors.end()) return;
        if (definition->second.kind != ActorKind::player) return;

        Floor floor;
        if (!arena_floors_.empty()) {
            floor = arena_floors_.front();
        } else if (scenario_ == Scenario::fixture) {
            floor = make_fixture_floor();
        } else {
            floor = generate_floor(floor_seed(seed_, 1), 1);
        }

        run_ = start_run(next_run_id_++, seed_, definition->second, catalogue_, std::move(floor));
        passive_damage_bonus_ = 0;
        for (const std::string& passive : definition->second.passives) {
            const auto found = catalogue_.passives.find(passive);
            if (found != catalogue_.passives.end()) passive_damage_bonus_ += found->second.damage_bonus;
        }
        // Read the profile again so a reward committed by the previous run applies right away.
        refresh_profile();
        if (!profile_path_.empty()) {
            try {
                run_->reward_key = allocate_run_key(profile_path_);
            } catch (const std::exception& error) {
                report_profile_error("cannot allocate a run key", error);
            }
        }
        phase_ = Phase::running;
        held_.reset();
    }

    void expedition_tick(Run& run) {
        if (run.player_attack_cooldown > 0) --run.player_attack_cooldown;
        for (auto& entry : run.world.entities) {
            if (entry.second.cooldown_remaining > 0) --entry.second.cooldown_remaining;
        }

        // 2. Decisions: every enemy reads the same frozen tick-start state.
        const std::vector<EnemyMove> intents = decide_enemy_moves(run);
        // 3. Movement: player first (ID 1), then enemies in ascending ID.
        if (tick_ % kMovementCadence == 0 && held_) move_player(run, *held_);
        apply_enemy_movement(run, intents);
        // 4. Combat: player intentions in order, then enemy attacks by actor ID.
        resolve_player_attacks(run);
        resolve_enemy_attacks(run, intents);
        // 5. Finalize: removals, run transitions and the exit decision.
        finalize(run);
    }

    std::vector<EnemyMove> decide_enemy_moves(const Run& run) const {
        std::vector<const Entity*> enemies;
        for (const auto& entry : run.world.entities) {
            if (entry.second.kind != ActorKind::enemy) continue;
            if (entry.second.hp <= 0) continue;
            enemies.push_back(&entry.second);
        }

        std::vector<EnemyMove> moves(enemies.size());
        if (enemies.empty()) return moves;

        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end()) return moves;
        const Tile player_position = player->second.position;
        const Id decision_tick = tick_;

        if (participants_ <= 1 || enemies.size() < 2) {
            evaluate_partition(enemies, player_position, decision_tick, 0, enemies.size(), moves);
            return moves;
        }

        const std::size_t chunk = (enemies.size() + participants_ - 1) / participants_;
        std::vector<std::thread> workers;
        workers.reserve(participants_ - 1);
        for (unsigned worker = 1; worker < participants_; ++worker) {
            const std::size_t begin = std::min(enemies.size(), static_cast<std::size_t>(worker) * chunk);
            const std::size_t end = std::min(enemies.size(), begin + chunk);
            if (begin >= end) continue;
            workers.emplace_back([&enemies, &moves, player_position, decision_tick, begin, end] {
                evaluate_partition(enemies, player_position, decision_tick, begin, end, moves);
            });
        }
        evaluate_partition(enemies, player_position, decision_tick, 0, std::min(chunk, enemies.size()), moves);
        for (std::thread& worker : workers) worker.join();
        return moves;
    }

    // Each partition writes its own slots, so results merge in stable ID order without locks.
    static void evaluate_partition(const std::vector<const Entity*>& enemies, Tile player, Id tick,
                                   std::size_t begin, std::size_t end, std::vector<EnemyMove>& moves) {
        for (std::size_t index = begin; index < end; ++index) {
            moves[index] = decide_enemy(player, tick, *enemies[index]);
        }
    }

    // Attempt one step for a live actor against the current occupancy.
    bool try_step(Run& run, Entity& entity, SetMovement direction) {
        if (entity.hp <= 0) return false;
        const std::vector<ActorView> actors = snapshot_actors(run.world);
        const ActorView mover = describe_entity(entity);
        if (!can_enter(run.world.floor.grid, actors, mover, direction)) return false;
        entity.position.x += direction.dx;
        entity.position.y += direction.dy;
        return true;
    }

    void move_player(Run& run, SetMovement direction) {
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end()) return;
        try_step(run, player->second, direction);
    }

    void apply_enemy_movement(Run& run, const std::vector<EnemyMove>& moves) {
        const auto player = run.world.entities.find(run.player_id);
        const Tile player_position = player == run.world.entities.end() ? Tile{0, 0} : player->second.position;

        for (const EnemyMove& move : moves) {
            if (move.attack || (move.dx == 0 && move.dy == 0)) continue;
            const auto enemy = run.world.entities.find(move.id);
            if (enemy == run.world.entities.end() || enemy->second.hp <= 0) continue;

            if (try_step(run, enemy->second, SetMovement{move.dx, move.dy})) continue;

            // Fall back to the perpendicular approach when the preferred axis is blocked.
            SetMovement secondary{0, 0};
            if (move.dx != 0) {
                secondary.dy = sign_of(player_position.y - enemy->second.position.y);
            } else {
                secondary.dx = sign_of(player_position.x - enemy->second.position.x);
            }
            if (secondary.dx != 0 || secondary.dy != 0) try_step(run, enemy->second, secondary);
        }
    }

    Entity* enemy_at(Run& run, Tile tile) {
        for (auto& entry : run.world.entities) {
            if (entry.second.kind != ActorKind::enemy) continue;
            if (entry.second.hp <= 0) continue;
            if (same_tile(entry.second.position, tile)) return &entry.second;
        }
        return nullptr;
    }

    Entity* find_attack_target(Run& run, Tile origin, AttackAt direction, const WeaponDefinition& weapon) {
        // Content validates melee range to exactly 1, so one ray serves both weapon kinds.
        const int reach = weapon.kind == WeaponKind::melee ? 1 : weapon.range;
        for (int step = 1; step <= reach; ++step) {
            const Tile tile{origin.x + direction.dx * step, origin.y + direction.dy * step};
            if (is_solid(run.world.floor.grid, tile)) return nullptr;
            if (Entity* target = enemy_at(run, tile)) return target;
        }
        return nullptr;
    }

    void resolve_player_attacks(Run& run) {
        if (pending_attacks_.empty()) return;
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end() || player->second.hp <= 0) return;

        for (const PendingAttack& attack : pending_attacks_) {
            if (run.player_attack_cooldown > 0) return; // cadence consumed by an earlier attack
            if (attack.slot < 0) continue;

            const Item* item = weapon_at(run.loadout, static_cast<unsigned>(attack.slot));
            if (item == nullptr) continue;
            const WeaponDefinition* weapon = find_weapon(catalogue_, item->definition);
            if (weapon == nullptr) continue;
            if (!is_cardinal_step(attack.dx, attack.dy)) continue;

            Entity* target = find_attack_target(run, player->second.position, AttackAt{attack.dx, attack.dy}, *weapon);
            if (target == nullptr) continue; // invalid action: no damage and no cooldown

            target->hp -= weapon->damage + passive_damage_bonus_ + profile_damage_bonus_ +
                          run.weapon_damage_bonus;
            run.player_attack_cooldown = weapon->cooldown_ticks;
        }
    }

    void resolve_enemy_attacks(Run& run, const std::vector<EnemyMove>& moves) {
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end() || player->second.hp <= 0) return;

        for (const EnemyMove& move : moves) {
            if (!move.attack) continue;
            const auto enemy = run.world.entities.find(move.id);
            if (enemy == run.world.entities.end() || enemy->second.hp <= 0) continue;
            if (enemy->second.cooldown_remaining > 0) continue;

            if (tile_distance(enemy->second.position, player->second.position) > enemy->second.attack_range) {
                continue; // moved out of reach since deciding
            }

            player->second.hp -= enemy->second.attack_damage;
            enemy->second.cooldown_remaining = enemy->second.attack_cooldown;
        }
    }

    void finalize(Run& run) {
        bool boss_defeated = false;
        bool player_died = false;
        for (auto entry = run.world.entities.begin(); entry != run.world.entities.end();) {
            if (entry->second.hp > 0) {
                ++entry;
                continue;
            }
            if (entry->first == run.player_id) {
                player_died = true;
            } else {
                // One award per defeated entity: it leaves the world in this same pass, so a
                // defeat can never pay out twice.
                award_defeat_coins(run, entry->second.boss);
                if (entry->second.boss) boss_defeated = true;
            }
            entry = run.world.entities.erase(entry);
        }

        if (player_died) {
            phase_ = Phase::defeat;
            held_.reset();
            return;
        }
        if (boss_defeated) {
            if (run.floor_id >= kExpeditionFloors) {
                phase_ = Phase::victory;
                held_.reset();
                queue_victory_reward(run);
                return;
            }
            run.floor_cleared = true;
        }
        if (request_exit_) advance_floor_step(run);
    }

    void advance_floor_step(Run& run) {
        const Id next_floor = run.floor_id + 1;
        Floor next;
        if (!arena_floors_.empty()) {
            const std::size_t index = static_cast<std::size_t>(run.floor_id);
            if (index >= arena_floors_.size()) {
                throw std::runtime_error("arena: the supplied floors are exhausted");
            }
            next = arena_floors_[index];
        } else {
            next = generate_floor(floor_seed(run.seed, next_floor), static_cast<unsigned>(next_floor));
        }
        advance_floor(run, catalogue_, std::move(next));
        held_.reset();
    }

    bool exit_available() const { return run_ && phase_ == Phase::running && exit_unlocked(*run_); }

    // A victory is worth one permanent upgrade. The grant key is the run identity plus ordinal 1,
    // so replaying the delivery after a restart leaves the profile unchanged.
    void queue_victory_reward(const Run& run) {
        if (profile_path_.empty()) return;
        pending_rewards_.push_back({run.id, {run.reward_key, kVictoryGrantOrdinal,
                                             RewardKind::upgrade, kVictoryUpgrade}});
        reward_retry_tick_ = tick_; // Try at once, then once a second until it commits.
    }

    void flush_pending_rewards() {
        if (pending_rewards_.empty() || tick_ < reward_retry_tick_) return;

        bool failed = false;
        for (std::size_t index = 0; index < pending_rewards_.size();) {
            PendingReward& reward = pending_rewards_[index];
            RewardGrant& grant = reward.grant;
            try {
                if (grant.run_key.empty()) {
                    grant.run_key = allocate_run_key(profile_path_);
                    if (run_ && run_->id == reward.run_id) run_->reward_key = grant.run_key;
                }
                commit_reward(profile_path_, grant);
                pending_rewards_.erase(pending_rewards_.begin() + static_cast<std::ptrdiff_t>(index));
            } catch (const std::exception& error) {
                report_profile_error("cannot record the reward for run " + std::to_string(reward.run_id), error);
                ++index;
                failed = true;
            }
        }
        if (failed) reward_retry_tick_ = tick_ + kRewardRetryTicks;
    }

    // Load the profile and sum the permanent attack bonus of the upgrades it holds. A read
    // failure keeps the last profile seen in this process and never stops the run.
    void refresh_profile() {
        profile_damage_bonus_ = 0;
        if (profile_path_.empty()) return;
        try {
            profile_ = load_profile(profile_path_);
        } catch (const std::exception& error) {
            report_profile_error("cannot read the profile", error);
        }
        for (const auto& entry : profile_.upgrades) {
            const auto upgrade = catalogue_.upgrades.find(entry.first);
            if (upgrade == catalogue_.upgrades.end() || entry.second <= 0) continue;
            profile_damage_bonus_ += upgrade->second.damage_bonus_per_level * entry.second;
        }
    }

    Catalogue catalogue_;
    std::vector<std::string> characters_;
    Scenario scenario_ = Scenario::fixture;
    std::uint64_t seed_ = 1;
    unsigned participants_ = 1;
    std::string profile_path_;
    std::vector<Floor> arena_floors_;
    Id next_run_id_ = 1;
    Id tick_ = 0;
    Phase phase_ = Phase::selection;
    std::optional<Run> run_;
    std::optional<SetMovement> held_;
    std::vector<PendingAttack> pending_attacks_;
    bool request_exit_ = false;
    int passive_damage_bonus_ = 0;
    // Permanent progression read at construction and at every run start, plus a flat bonus.
    Profile profile_;
    int profile_damage_bonus_ = 0;
    // Rewards that could not be committed yet; retried without blocking the simulation.
    std::vector<PendingReward> pending_rewards_;
    Id reward_retry_tick_ = 0;
};

} // namespace

std::unique_ptr<Simulation> make_simulation(const SimulationConfig& config) {
    return std::unique_ptr<Simulation>(new FixedStepSimulation(config, {}));
}

std::unique_ptr<Simulation> make_arena_simulation(const SimulationConfig& config, std::vector<Floor> floors) {
    if (floors.empty()) throw std::invalid_argument("arena: at least one floor is required");
    return std::unique_ptr<Simulation>(new FixedStepSimulation(config, std::move(floors)));
}

} // namespace dcdc
