#include "combat.hpp"
#include "content.hpp"
#include "effects.hpp"
#include "enemies.hpp"
#include "metaprogression.hpp"
#include "movement.hpp"
#include "projectiles.hpp"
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
// One magic cast adds at most one arc root: the nearest other live enemy within this many
// Manhattan tiles of the primary. Walls are ignored, like the ability area effect.
constexpr int kMagicChainRadius = 2;
// An expedition victory grants this catalogue upgrade, once per run, under grant ordinal 1.
constexpr const char* kVictoryUpgrade = "vigor";
constexpr Id kVictoryGrantOrdinal = 1;
// A victory also unlocks the one character gated behind a profile unlock, under ordinal 2.
// The content ID is the same one that character declares in its catalogue `unlock` field.
constexpr const char* kVictoryUnlock = "vanguard";
constexpr Id kVictoryUnlockOrdinal = 2;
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
class FixedStepSimulation final : public Simulation {
public:
    FixedStepSimulation(const SimulationConfig& config, std::vector<Floor> arena_floors)
        : catalogue_(load_catalogue(config.content_directory)),
          scenario_(config.scenario),
          seed_(config.seed),
          floors_(config.floors),
          participants_(config.participants <= 1 ? 1u : std::min(config.participants, 4u)),
          // The fixture keeps its first-delivery behavior and never opens the profile.
          profile_path_(config.scenario == Scenario::expedition ? config.profile_path : std::string()),
          arena_floors_(std::move(arena_floors)) {
        bool has_player = false;
        for (const auto& entry : catalogue_.actors) {
            if (entry.second.kind == ActorKind::player) has_player = true;
        }
        if (!has_player) {
            throw std::runtime_error("simulation: the catalogue defines no selectable player character");
        }
        // Read the profile before character selection; an unusable database warns and play goes on.
        // The published character list is derived from that profile, so it is built here too.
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
        ability_requested_ = false;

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
            } else if (std::holds_alternative<UseAbility>(command)) {
                // Independent of the weapon cadence. The request is queued for the combat
                // phase, where readiness is checked after that tick's decrement exactly like
                // the weapon cadence; a request still cooling down is consumed there for good.
                ability_requested_ = true;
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
            } else if (std::holds_alternative<PickUpLoot>(command)) {
                // The engine decides reach, the character restriction and duplicates; a refused
                // pickup is a consumed no-op that leaves the drop in the world.
                collect_loot(*run_, catalogue_);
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

    // Test-only observation of the committed tick: the live run plus the private input state
    // the published view omits. Not on the Simulation interface, so nothing in the host or the
    // production path can call it.
    TestLiveState live_state() const {
        TestLiveState state;
        state.phase = phase_;
        state.tick = tick_;
        state.run = run_ ? &*run_ : nullptr;
        state.input.has_held = held_.has_value();
        if (held_) {
            state.input.held_dx = held_->dx;
            state.input.held_dy = held_->dy;
        }
        for (const PendingAttack& attack : pending_attacks_) {
            state.input.pending_attacks.push_back(TestPendingAttack{attack.dx, attack.dy, attack.slot});
        }
        state.input.request_exit = request_exit_;
        state.input.ability_requested = ability_requested_;
        state.pending_rewards = pending_rewards_.size();
        state.next_run_id = next_run_id_;
        state.passive_damage_bonus = passive_damage_bonus_;
        state.characters = characters_;
        return state;
    }

private:
    void select_character(const std::string& definition_id) {
        if (phase_ != Phase::selection) return;
        // Re-read the profile so a reward committed since the last read is visible now.
        refresh_profile();

        const auto definition = catalogue_.actors.find(definition_id);
        if (definition == catalogue_.actors.end()) return;
        if (definition->second.kind != ActorKind::player) return;
        // A character that declares an unlock is selectable only once the profile holds it.
        if (!definition->second.unlock.empty() &&
            profile_.unlocks.find(definition->second.unlock) == profile_.unlocks.end()) {
            return;
        }

        Floor floor;
        if (!arena_floors_.empty()) {
            floor = arena_floors_.front();
        } else if (scenario_ == Scenario::fixture) {
            floor = make_fixture_floor();
        } else {
            floor = generate_floor(floor_seed(seed_, 1), 1);
        }

        run_ = start_run(next_run_id_++, seed_, definition->second, catalogue_, std::move(floor),
                         floors_);
        effect_error_.clear();
        passive_damage_bonus_ = 0;
        for (const std::string& passive : definition->second.passives) {
            const auto found = catalogue_.passives.find(passive);
            if (found != catalogue_.passives.end()) passive_damage_bonus_ += found->second.damage_bonus;
        }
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
        if (run.player_ability_cooldown > 0) --run.player_ability_cooldown;
        for (auto& entry : run.world.entities) {
            if (entry.second.cooldown_remaining > 0) --entry.second.cooldown_remaining;
        }

        // 2. Decisions: every enemy reads the same frozen tick-start state.
        const std::vector<EnemyIntent> intents = decide_enemy_moves(run);
        // 3. Movement: player first (ID 1), then enemies in ascending ID.
        if (tick_ % kMovementCadence == 0 && held_) move_player(run, *held_);
        apply_enemy_movement(run, intents);
        // 4. Combat: player intentions in order, then enemy attacks by actor ID.
        resolve_player_attacks(run);
        if (!effect_error_.empty()) {
            abort_effects();
            return;
        }
        resolve_player_ability(run);
        if (!effect_error_.empty()) {
            abort_effects();
            return;
        }
        // Travelling shots advance before the enemy attacks resolve their intents, including
        // the shot an enemy fires this tick. A shot started now still spends its telegraph.
        resolve_projectiles(run);
        if (!effect_error_.empty()) {
            abort_effects();
            return;
        }
        resolve_enemy_attacks(run, intents);
        if (!effect_error_.empty()) {
            abort_effects();
            return;
        }
        // 5. Finalize: removals, run transitions and the exit decision.
        finalize(run);
    }

    std::vector<EnemyIntent> decide_enemy_moves(const Run& run) const {
        std::vector<const Entity*> enemies;
        for (const auto& entry : run.world.entities) {
            if (entry.second.kind != ActorKind::enemy) continue;
            if (entry.second.hp <= 0) continue;
            enemies.push_back(&entry.second);
        }

        std::vector<EnemyIntent> moves(enemies.size());
        if (enemies.empty()) return moves;

        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end()) return moves;
        const Id decision_tick = tick_;
        const World& world = run.world;

        if (participants_ <= 1 || enemies.size() < 2) {
            evaluate_partition(world, enemies, run.player_id, decision_tick, 0, enemies.size(), moves);
            return moves;
        }

        const std::size_t chunk = (enemies.size() + participants_ - 1) / participants_;
        std::vector<std::thread> workers;
        workers.reserve(participants_ - 1);
        for (unsigned worker = 1; worker < participants_; ++worker) {
            const std::size_t begin = std::min(enemies.size(), static_cast<std::size_t>(worker) * chunk);
            const std::size_t end = std::min(enemies.size(), begin + chunk);
            if (begin >= end) continue;
            workers.emplace_back([&world, &enemies, &moves, player = run.player_id, decision_tick, begin, end] {
                evaluate_partition(world, enemies, player, decision_tick, begin, end, moves);
            });
        }
        evaluate_partition(world, enemies, run.player_id, decision_tick, 0, std::min(chunk, enemies.size()), moves);
        for (std::thread& worker : workers) worker.join();
        return moves;
    }

    // Each partition writes its own slots, so results merge in stable ID order without locks.
    static void evaluate_partition(const World& world, const std::vector<const Entity*>& enemies,
                                   Id player, Id tick, std::size_t begin, std::size_t end,
                                   std::vector<EnemyIntent>& moves) {
        for (std::size_t index = begin; index < end; ++index) {
            moves[index] = decide_enemy(world, enemies[index]->id, player, tick);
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

    void apply_enemy_movement(Run& run, const std::vector<EnemyIntent>& moves) {
        const auto player = run.world.entities.find(run.player_id);
        const Tile player_position = player == run.world.entities.end() ? Tile{0, 0} : player->second.position;

        for (const EnemyIntent& move : moves) {
            if (move.attack || (move.movement.dx == 0 && move.movement.dy == 0)) continue;
            const auto enemy = run.world.entities.find(move.actor);
            if (enemy == run.world.entities.end() || enemy->second.hp <= 0) continue;

            if (try_step(run, enemy->second, move.movement)) continue;

            // Fall back to the perpendicular approach when the preferred axis is blocked.
            SetMovement secondary{0, 0};
            if (move.movement.dx != 0) {
                secondary.dy = sign_of(player_position.y - enemy->second.position.y);
            } else {
                secondary.dx = sign_of(player_position.x - enemy->second.position.x);
            }
            if (secondary.dx != 0 || secondary.dy != 0) try_step(run, enemy->second, secondary);
        }
    }

    void resolve_player_attacks(Run& run) {
        if (pending_attacks_.empty()) return;
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end() || player->second.hp <= 0) return;

        for (const PendingAttack& attack : pending_attacks_) {
            if (run.player_attack_cooldown > 0) return; // cadence consumed by an earlier attack
            if (attack.slot < 0) continue;

            const WeaponDefinition* weapon = weapon_definition_at(
                run.loadout, catalogue_, static_cast<unsigned>(attack.slot));
            if (weapon == nullptr) continue;

            std::optional<Hit> hit = resolve_direct_attack(
                run.world, Attack{run.player_id, attack.dx, attack.dy}, *weapon);
            if (!hit) continue; // invalid action: no damage and no cooldown
            hit->definition = weapon->id;

            // Gather this hit's damage context once: the flat sources, then the modifier
            // instances of the active weapon, the actor and its passives. The effects resolver
            // sorts them by instance ID; the gather order never changes a result.
            DamageBuild build;
            build.flat_bonus =
                passive_damage_bonus_ + profile_damage_bonus_ + run.weapon_damage_bonus;
            // Purchased passives join the same one build: their catalogue damage_bonus adds to
            // the innate flat total and their installed instances join the modifier list. The
            // gather happens here once, so every weapon kind (melee, ranged and both magic
            // roots) sees the same contribution and the ability's empty build does not.
            for (const Item& passive : run.loadout.passives) {
                const auto definition = catalogue_.passives.find(passive.definition);
                if (definition != catalogue_.passives.end()) {
                    build.flat_bonus += definition->second.damage_bonus;
                }
                build.modifiers.insert(build.modifiers.end(),
                                       passive.modifier_instances.begin(),
                                       passive.modifier_instances.end());
            }
            if (const Item* item = weapon_at(run.loadout, static_cast<unsigned>(attack.slot))) {
                build.modifiers.insert(build.modifiers.end(), item->modifier_instances.begin(),
                                       item->modifier_instances.end());
            }
            // The equipped body item contributes the instances installed when it entered the run.
            if (const Item* armor = equipped_armor(run.loadout)) {
                build.modifiers.insert(build.modifiers.end(), armor->modifier_instances.begin(),
                                       armor->modifier_instances.end());
            }
            build.modifiers.insert(build.modifiers.end(), player->second.modifiers.begin(),
                                   player->second.modifiers.end());
            build.modifiers.insert(build.modifiers.end(), run.passive_modifiers.begin(),
                                   run.passive_modifiers.end());

            if (weapon->kind == WeaponKind::magic) {
                // The ordered pair [primary, arc], never a global ascending pass: the primary
                // root resolves first, then the arc root while its target is still alive. Both
                // roots share the one gathered build, so triggers, defeat coins, boss clearance
                // and finalize stay on the shared effects path. No primary means no damage and
                // no cadence, which the `if (!hit) continue` above already guarantees.
                const std::vector<Id> chain = chain_targets(
                    run.world, run.player_id, hit->target, kMagicChainRadius);
                if (!apply_hit(run, *hit, build)) return;
                for (std::size_t index = 1; index < chain.size(); ++index) {
                    const Id target = chain[index];
                    // A trigger from the primary root may already have removed the arc.
                    const auto victim = run.world.entities.find(target);
                    if (victim == run.world.entities.end() || victim->second.hp <= 0) continue;
                    const Hit arc{run.player_id, target, weapon->damage, weapon->id};
                    if (!apply_hit(run, arc, build)) return;
                }
                // One cast, one cadence: a missing arc still spends it.
                run.player_attack_cooldown = weapon->cooldown_ticks;
                continue;
            }

            if (!apply_hit(run, *hit, build)) return;
            run.player_attack_cooldown = weapon->cooldown_ticks;
        }
    }

    // The character ability: one fixed-damage root per live enemy around the player, in
    // ascending entity ID. The empty build is deliberate: only the catalogue damage applies,
    // never the weapon, passives, sharpen, profile or armor, while the actor's own triggers and
    // defeat accounting still resolve through the shared effects path.
    void resolve_player_ability(Run& run) {
        if (!ability_requested_) return;
        ability_requested_ = false;
        // Readiness is checked here, after the tick's decrement, so the period is exactly the
        // catalogue cooldown, exactly like the weapon cadence in resolve_player_attacks.
        if (run.player_ability_cooldown > 0) return;
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end() || player->second.hp <= 0) return;
        const auto character = catalogue_.actors.find(player->second.definition);
        if (character == catalogue_.actors.end() || character->second.ability.empty()) return;
        const AbilityDefinition* ability = find_ability(catalogue_, character->second.ability);
        if (ability == nullptr) return;

        const std::vector<Id> targets = ability_targets(run.world, run.player_id, ability->radius);
        for (const Id target : targets) {
            // A trigger from an earlier target may already have removed this one.
            const auto victim = run.world.entities.find(target);
            if (victim == run.world.entities.end() || victim->second.hp <= 0) continue;
            const Hit hit{run.player_id, target, ability->damage, ability->id};
            if (!apply_hit(run, hit, DamageBuild{})) return;
        }
        // The area action fires even with no enemy in radius, so it always spends its cadence.
        run.player_ability_cooldown = ability->cooldown_ticks;
    }

    // Advance every live shot in ascending projectile ID. Travel, walls and expiry belong to the
    // projectile helper; only the impact reaches health, and it does so through the same effects
    // resolver as every other hit. The shot's captured modifier instances form its damage build.
    void resolve_projectiles(Run& run) {
        if (run.world.projectiles.empty()) return;
        for (auto entry = run.world.projectiles.begin(); entry != run.world.projectiles.end();) {
            Projectile& projectile = entry->second;
            const ProjectileStep step = advance_projectile(run.world, projectile, run.player_id);
            if (step.hit) {
                DamageBuild build;
                build.modifiers = projectile.modifiers;
                const Hit hit{projectile.owner, step.target, projectile.damage,
                              projectile.definition};
                if (!apply_hit(run, hit, build)) return;
            }
            if (step.remove) {
                entry = run.world.projectiles.erase(entry);
            } else {
                ++entry;
            }
        }
    }

    // Create one shot on the shooter's tile. The direction is fixed from the post-movement
    // positions, so stepping off the line before impact is a real dodge. IDs come from the run's
    // entity allocator, keep the map ordered and are never reused.
    void spawn_projectile(Run& run, const Entity& shooter, const Entity& target) {
        if (!shooter.projectile) return;
        const int dx = sign_of(target.position.x - shooter.position.x);
        const int dy = sign_of(target.position.y - shooter.position.y);
        if ((dx == 0) == (dy == 0)) return; // diagonal or same tile: no cardinal shot

        Projectile projectile;
        projectile.id = run.next_entity_id++;
        projectile.owner = shooter.id;
        projectile.definition = shooter.definition;
        projectile.position = shooter.position;
        projectile.dx = dx;
        projectile.dy = dy;
        projectile.damage = shooter.attack_damage;
        projectile.telegraph_ticks = shooter.projectile->telegraph_ticks;
        projectile.lifetime_ticks = shooter.projectile->lifetime_ticks;
        projectile.modifiers = shooter.modifiers;
        run.world.projectiles.emplace(projectile.id, std::move(projectile));
    }

    void resolve_enemy_attacks(Run& run, const std::vector<EnemyIntent>& moves) {
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end() || player->second.hp <= 0) return;

        for (const EnemyIntent& move : moves) {
            if (!move.attack && !move.fire) continue;
            const auto enemy = run.world.entities.find(move.actor);
            if (enemy == run.world.entities.end() || enemy->second.hp <= 0) continue;
            if (enemy->second.cooldown_remaining > 0) continue;

            // The player may have moved since the decision, so the whole ray is re-checked:
            // the strike or shot stands only while it is cardinal, in range and clear now.
            if (!enemy_can_strike(run.world, move.actor, run.player_id)) continue;

            if (move.fire) {
                spawn_projectile(run, enemy->second, player->second);
                enemy->second.cooldown_remaining = enemy->second.attack_cooldown;
                continue;
            }

            DamageBuild build;
            build.modifiers = enemy->second.modifiers;
            const Hit hit{move.actor, run.player_id, enemy->second.attack_damage,
                          enemy->second.definition};
            if (!apply_hit(run, hit, build)) return;
            enemy->second.cooldown_remaining = enemy->second.attack_cooldown;
        }
    }

    // Every hit reaches health through the effects resolver; there is no second damage path.
    // A content failure (arithmetic overflow or the 256-operation root limit) is recorded and
    // ends the run instead of continuing with truncated work.
    bool apply_hit(Run& run, const Hit& hit, const DamageBuild& build) {
        const EffectResolution resolution = resolve_effects(run.world, hit, build);
        if (resolution.ok) return true;
        effect_error_ = resolution.error;
        return false;
    }

    // Abort the run with the resolver's provenance. Later steps behave like any defeated run:
    // only ReturnToSelection is accepted, and the next selection starts a clean run.
    void abort_effects() {
        std::cerr << "dcdc effects: " << effect_error_ << "\n";
        phase_ = Phase::defeat;
        // A terminal run publishes no live shots; the next run builds a fresh world.
        if (run_) run_->world.projectiles.clear();
        held_.reset();
    }

    void finalize(Run& run) {
        bool boss_defeated = false;
        bool final_boss_defeated = false;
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
                if (entry->second.boss) {
                    // The extra encounter's own boss ends the run. The floor boss before it only
                    // summons that encounter on the configured five-floor expedition.
                    if (run.final_boss_id != 0 && entry->first == run.final_boss_id) {
                        final_boss_defeated = true;
                    } else {
                        boss_defeated = true;
                    }
                }
            }
            entry = run.world.entities.erase(entry);
        }

        // Defeat takes precedence: a player and boss that die in one resolving effect chain
        // still end the run as a defeat, the extra encounter included.
        if (player_died) {
            phase_ = Phase::defeat;
            run.world.projectiles.clear();
            held_.reset();
            return;
        }
        if (final_boss_defeated) {
            phase_ = Phase::victory;
            run.world.projectiles.clear();
            held_.reset();
            queue_victory_reward(run);
            return;
        }
        if (boss_defeated) {
            // The five-floor expedition summons one distinct final boss on its last floor when
            // that floor's boss falls. Victory, its boss coins and its profile grants stay gated
            // on the final boss's death; two-, three- and four-floor runs keep winning here, and
            // an unavailable encounter falls back to the same rule.
            if (run.floor_id >= run.floor_count && run.floor_count >= kFinalEncounterFloor &&
                spawn_final_boss(run, catalogue_)) {
                return;
            }
            // The final configured floor's boss ends the run; every earlier floor opens its
            // exit and shop, so the count (not a global constant) decides.
            if (run.floor_id >= run.floor_count) {
                phase_ = Phase::victory;
                run.world.projectiles.clear();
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

    // A victory is worth one permanent upgrade and one character unlock. Both grants use the
    // run identity plus their ordinal, so replaying the delivery after a restart is harmless.
    void queue_victory_reward(const Run& run) {
        if (profile_path_.empty()) return;
        pending_rewards_.push_back({run.id, {run.reward_key, kVictoryGrantOrdinal,
                                             RewardKind::upgrade, kVictoryUpgrade}});
        pending_rewards_.push_back({run.id, {run.reward_key, kVictoryUnlockOrdinal,
                                             RewardKind::unlock, kVictoryUnlock}});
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
                    // Every grant of one victory shares the run identity just allocated.
                    for (PendingReward& sibling : pending_rewards_) {
                        if (sibling.run_id == reward.run_id && sibling.grant.run_key.empty()) {
                            sibling.grant.run_key = grant.run_key;
                        }
                    }
                }
                commit_reward(profile_path_, grant);
                // A committed unlock becomes selectable at once, in this phase or the next.
                // The permanent damage bonus stays fixed for a live run.
                if (grant.kind == RewardKind::unlock) {
                    profile_.unlocks.insert(grant.content_id);
                    refresh_characters();
                }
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
        if (!profile_path_.empty()) {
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
        refresh_characters();
    }

    // Publish only the player characters this profile may select: an actor without an unlock
    // is always listed, one with an unlock only when the loaded profile contains it. Catalogue
    // map order is stable, and no profile leaves the list unchanged from earlier milestones.
    void refresh_characters() {
        characters_.clear();
        for (const auto& entry : catalogue_.actors) {
            if (entry.second.kind != ActorKind::player) continue;
            if (!entry.second.unlock.empty() &&
                profile_.unlocks.find(entry.second.unlock) == profile_.unlocks.end()) {
                continue;
            }
            characters_.push_back(entry.first);
        }
    }

    Catalogue catalogue_;
    std::vector<std::string> characters_;
    Scenario scenario_ = Scenario::fixture;
    std::uint64_t seed_ = 1;
    // Configured expedition length. Arena simulations use it too, so a five-floor arena is an
    // explicit configuration and the default two floors keep the shipped arena suites.
    unsigned floors_ = kExpeditionFloors;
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
    // One remembered UseAbility per tick; repeats collapse and it resolves after movement.
    bool ability_requested_ = false;
    int passive_damage_bonus_ = 0;
    // Permanent progression read at construction and at every run start, plus a flat bonus.
    Profile profile_;
    int profile_damage_bonus_ = 0;
    // Rewards that could not be committed yet; retried without blocking the simulation.
    std::vector<PendingReward> pending_rewards_;
    Id reward_retry_tick_ = 0;
    // Set when the effects resolver reports a content failure; the run is then aborted.
    std::string effect_error_;
};

} // namespace

std::unique_ptr<Simulation> make_simulation(const SimulationConfig& config) {
    validate_floor_count(config.floors);
    return std::unique_ptr<Simulation>(new FixedStepSimulation(config, {}));
}

std::unique_ptr<Simulation> make_arena_simulation(const SimulationConfig& config, std::vector<Floor> floors) {
    if (floors.empty()) throw std::invalid_argument("arena: at least one floor is required");
    validate_floor_count(config.floors);
    return std::unique_ptr<Simulation>(new FixedStepSimulation(config, std::move(floors)));
}

// Internal test seam: resolve the concrete simulation here, where its type is visible, so no
// public interface, wire field or production caller gains a way to observe the live run.
TestLiveState live_state(const Simulation& simulation) {
    const auto* fixed = dynamic_cast<const FixedStepSimulation*>(&simulation);
    if (fixed == nullptr) throw std::invalid_argument("live_state: not a fixed-step simulation");
    return fixed->live_state();
}

} // namespace dcdc
