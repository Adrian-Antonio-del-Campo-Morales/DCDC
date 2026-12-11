#include <nlohmann/json.hpp>
#include <sstream>
#include "combat.hpp"
#include "content.hpp"
#include "effects.hpp"
#include "enemies.hpp"
#include "metaprogression.hpp"
#include "movement.hpp"
#include "projectiles.hpp"
#include "run.hpp"
#include "simulation.hpp"
#include "brood_recording.hpp"
#include "test_arena.hpp"

#include <algorithm>
#include <chrono>
#include <charconv>
#include <future>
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
struct PendingAttack { int dx = 0; int dy = 0; int slot = -1; Id cause = 0; };
struct BroodTape {
    struct Tick {
        std::vector<Command> commands;
        bool clear_input = false;
    };
    Run start;
    Id tick;
    std::optional<SetMovement> held;
    std::vector<Tick> inputs;
    std::string original;
    std::string arena;
    int profile_damage;
    std::vector<std::string> frames;
    Id last_event = 0;
    std::shared_ptr<const Catalogue> definitions;
};

struct OpenedBroodArchive {
    std::optional<BroodTape> tape;
    std::string file, notice;
    std::vector<BroodRoomRecording> history;
    std::vector<BroodTape> tapes;
    std::vector<std::optional<BroodArchive>> archives;
};

// The browser already runs its simulation in a dedicated worker.
template <class Work>
auto launch_brood(Work work) {
#ifdef DCDC_WASM
    std::promise<decltype(work())> result;
    result.set_value(work());
    return result.get_future().share();
#else
    return std::async(std::launch::async, std::move(work)).share();
#endif
}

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
          arena_floors_(std::move(arena_floors)), brood_arena_(config.brood_arena) {
        if (config.brood_warren && scenario_ == Scenario::expedition) {
            catalogue_.brood = std::make_shared<BroodContent>(
                load_brood(config.content_directory + "/brood-warren.json", catalogue_));
            if (!brood_arena_.empty() && catalogue_.brood->encounters.count(brood_arena_) == 0) {
                throw std::runtime_error("Unknown Brood Warren encounter: " + brood_arena_);
            }
        }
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
        if (brood_open_job_.valid() &&
            brood_open_job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            auto result = brood_open_job_.get();
            brood_open_job_ = {};
            brood_notice_ = std::move(result.notice);
            if (result.tape) {
                finished_brood_ = std::move(result.tape);
                brood_export_ = std::move(result.file);
                brood_history_ = std::move(result.history);
                brood_history_tapes_ = std::move(result.tapes);
                brood_history_archives_ = std::move(result.archives);
                brood_history_selected_ = brood_history_.empty() ? 0 : brood_history_.size() - 1;
                finished_brood_archive_ = brood_history_archives_.empty() ? std::nullopt : brood_history_archives_.back();
                brood_comparison_ = brood_comparison_result(finished_brood_->original, finished_brood_->original, "",
                    0, &finished_brood_->start, finished_brood_->frames, finished_brood_->frames);
            }
        }
        if (brood_study_job_.valid() &&
            brood_study_job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                brood_study_ = brood_study_job_.get();
            } catch (const std::exception& error) {
                brood_notice_ = error.what();
            }
            brood_study_job_ = {};
        }
        for (const Command& command : commands) {
            if (const auto* action = std::get_if<BroodAction>(&command);
                action && action->action == "compare" && finished_brood_) {
                compare_brood(action->id);
            } else if (action && action->action == "pin" && finished_brood_) {
                pinned_brood_ = std::make_shared<BroodTape>(*finished_brood_);
                brood_notice_ = "Comparison baseline pinned.";
            } else if (action && action->action == "comparePinned" && pinned_brood_ && finished_brood_) {
                brood_comparison_ = compare_brood_tapes(*pinned_brood_, *finished_brood_, "Current recording");
            } else if (action && action->action == "variant" && finished_brood_) {
                compare_brood("setup:" + action->id);
            } else if (action && action->action == "replayStudy" && finished_brood_ && !brood_study_job_.valid()) {
                study_brood_replay(action->id);
            } else if (action && (action->action == "history" || action->action == "compareHistory")) {
                const auto& input = action->id;
                std::size_t slot = 0;
                const auto parsed = std::from_chars(input.data(), input.data() + input.size(), slot);
                if (parsed.ec == std::errc{} && parsed.ptr == input.data() + input.size() &&
                    slot < brood_history_.size()) {
                    if (action->action == "compareHistory" && finished_brood_) {
                        const auto& other = brood_history_tapes_.at(slot);
                        brood_comparison_ = compare_brood_tapes(*finished_brood_, other,
                            "Recorded floor " + std::to_string(brood_history_[slot].floor) +
                            ", room " + std::to_string(brood_history_[slot].room));
                        continue;
                    }
                    brood_history_selected_ = slot;
                    finished_brood_ = brood_history_tapes_.at(slot);
                    finished_brood_archive_ = brood_history_archives_.at(slot);
                    brood_export_.clear();
                    brood_notice_.clear();
                    compare_brood("");
                }
            } else if (action && action->action == "branch" && finished_brood_) {
                const auto split = action->id.find(':');
                if (split != std::string::npos) {
                    Id at = 0;
                    const char* first = action->id.data();
                    const auto parsed = std::from_chars(first, first + split, at);
                    if (parsed.ec == std::errc{} && parsed.ptr == first + split) {
                        compare_brood(action->id.substr(split + 1), at);
                    }
                }
            } else if (action && catalogue_.brood && !brood_study_job_.valid() &&
                       (action->action == "study" || action->action == "ablation" || action->action == "matrix" ||
                        action->action == "studyMode")) {
                if (action->action == "study") study_brood(action->id);
                else if (action->action == "ablation") study_brood("", action->id);
                else if (action->action == "matrix") study_brood("", "", true);
                else {
                    const auto separator = action->id.find(':');
                    if (separator != std::string::npos) {
                        const auto mode = action->id.substr(0, separator);
                        const auto tail = action->id.substr(separator + 1);
                        const auto split = tail.find(':');
                        const auto number = tail.substr(0, split);
                        unsigned seeds = 0;
                        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), seeds);
                        if (parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size() &&
                            seeds >= 1 && seeds <= 64 &&
                            (mode == "rooms" || mode == "portals" || mode == "characters" ||
                             mode == "expedition" || mode == "parts")) {
                            study_brood("", split == std::string::npos ? "" : tail.substr(split + 1),
                                        mode != "characters" && mode != "expedition", mode, seeds);
                        }
                    }
                }
            } else if (action && action->action == "preview" && run_ && run_->brood && run_->brood->cleared) {
                const auto split = action->id.find(':');
                if (split != std::string::npos) {
                    const auto kind = action->id.substr(0, split);
                    if (kind == "equip" || kind == "unequip" || kind == "replace") {
                        Run trial = *run_;
                        if (brood_action(trial, catalogue_, kind, action->id.substr(split + 1))) {
                            brood_preview_ = brood_stat_sheet(trial, catalogue_, tick_);
                        }
                    }
                }
            } else if (action && catalogue_.brood) {
                handle_brood_archive(*action);
            }
        }
        if (run_ && run_->brood && phase_ == Phase::running) {
            for (const auto& command : commands) {
                const auto* action = std::get_if<BroodAction>(&command);
                if (!action) continue;
                if (action->action == "pause") { brood_paused_ = true; clear_input(); }
                else if (action->action == "resume") brood_paused_ = false;
                else if (action->action == "stop") {
                    brood_paused_ = false;
                    brood_stopped_ = true;
                    clear_input();
                }
            }
            if (brood_paused_) return;
        }
        advance_tick(commands);
        if (catalogue_.brood) {
            const auto gameplay = brood_gameplay_commands(commands);
            record_archive_input(gameplay);
            record_brood_tick(gameplay);
        }
        // A victory queues its reward; a failed commit stays pending for a later retry.
        flush_pending_rewards();
    }

    bool brood_bot_step() {
        if (phase_ != Phase::running || !run_ || !run_->brood || brood_paused_) return false;
        step(tick_ % 3 == 1 ? brood_bot_input(*run_, catalogue_) : std::vector<Command>{});
        return true;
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
                } else if (const auto* action = std::get_if<BroodAction>(&command);
                           action && catalogue_.brood && action->action == "arena" && profile_path_.empty() &&
                           (action->id.empty() || catalogue_.brood->encounters.count(action->id))) {
                    brood_arena_ = action->id;
                } else if (action && catalogue_.brood && action->action == "setup") {
                    brood_setup_ = action->id;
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

        if (run_->brood && std::any_of(commands.begin(), commands.end(), [](const auto& command) {
                const auto* action = std::get_if<BroodAction>(&command);
                return action && action->action == "stop";
            })) {
            brood_stopped_ = true;
            phase_ = Phase::defeat;
            held_.reset();
            run_->world.projectiles.clear();
            run_->brood->windups.clear();
            run_->brood->swing.reset();
            brood_log(*run_, tick_, "stopped", "Expedition ended");
            return;
        }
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
                if (run_->brood && run_->brood->rules >= 3 && run_->player_attack_cooldown > 0 &&
                    weapon_at(run_->loadout, weapon->slot)) run_->brood->queued_weapon = static_cast<int>(weapon->slot);
                else switch_weapon(run_->loadout, weapon->slot);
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
            } else if (const auto* action = std::get_if<BroodAction>(&command); action && run_->brood) {
                brood_action(*run_, catalogue_, action->action, action->id);
            }
        }

        if (scenario_ == Scenario::fixture) {
            // The fixture scenario stays the movement sandbox of the first delivery.
            if (tick_ % kMovementCadence == 0 && held_) move_player(*run_, *held_);
            return;
        }
        expedition_tick(*run_);
    }

    void clear_input() override {
        held_.reset();
        if (recording_brood_) cleared_brood_input_ = true;
        if (brood_archive_) archive_release_ = true;
        brood_upload_.reset();
    }

    GameView view() const override {
        const BroodTools tools{finished_brood_ ? &finished_brood_->start : nullptr,
                               brood_comparison_, brood_study_, brood_export_, brood_notice_,
                               brood_study_job_.valid(), finished_brood_archive_.has_value() || !brood_export_.empty(),
                               brood_open_job_.valid(), tick_, brood_paused_, brood_stopped_, brood_history_,
                               brood_history_selected_, brood_preview_, pinned_brood_ != nullptr};
        if (run_ && phase_ != Phase::selection) {
            auto result = describe_run(*run_, catalogue_, tick_, characters_, phase_);
            if (run_->brood) result.brood_view = describe_brood(*run_, catalogue_, tools);
            return result;
        }

        GameView view;
        view.phase = Phase::selection;
        view.tick = tick_;
        view.characters = characters_;
        if (catalogue_.brood) view.brood_view = describe_brood_selection(*catalogue_.brood, brood_arena_, tools);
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
    Id trace_brood_state(Id hash) const {
        const auto add = [&](Id value) { hash = (hash ^ value) * 1099511628211ULL; };
        const auto text = [&](const std::string& value) {
            add(value.size());
            for (const unsigned char byte : value) add(byte);
        };
        add(tick_); add(static_cast<Id>(phase_));
        add(held_ ? 1 : 0);
        if (held_) { add(held_->dx); add(held_->dy); }
        if (!run_ || !run_->brood) return hash;
        const auto& run = *run_;
        const auto& room = *run.brood;
        add(run.floor_id); add(run.floor_cleared); add(run.next_entity_id); add(run.next_item_id);
        add(run.player_attack_cooldown); add(run.player_ability_cooldown);
        add(room.room); add(room.entered); add(room.active); add(room.cleared);
        add(room.xp); add(room.level); add(room.points); add(room.attack_key);
        add(room.next_event); add(room.queued_weapon); add(room.dealt); add(room.taken); add(room.healing); add(room.wasted);
        add(run.loadout.active_slot);
        for (const auto& slot : run.loadout.weapons) { add(slot ? slot->id : 0); if (slot) text(slot->definition); }
        for (const auto& id : room.inventory) text(id);
        for (const auto& id : room.worn) text(id);
        for (const auto& [id, level] : room.skills) { text(id); add(level); }
        for (const auto slot : room.visited) add(slot);
        for (const auto slot : room.completed) add(slot);
        for (const auto id : room.rewards) add(id);
        for (const auto& wave : room.pending) { text(wave.enemy); add(wave.tick); add(wave.count); }
        for (const auto& [id, actor] : run.world.entities) {
            add(id); text(actor.definition); add(actor.position.x); add(actor.position.y);
            add(actor.hp); add(actor.cooldown_remaining);
        }
        for (const auto& [id, shot] : run.world.projectiles) {
            add(id); add(shot.owner); add(shot.position.x); add(shot.position.y); add(shot.dx); add(shot.dy);
            add(shot.damage); add(shot.lifetime_ticks); add(shot.telegraph_ticks);
        }
        for (const auto& [id, prep] : room.windups) {
            add(id); add(prep.from.x); add(prep.from.y); add(prep.dx); add(prep.dy); add(prep.reach); add(prep.due);
        }
        for (const auto& [id, statuses] : room.statuses) {
            add(id);
            for (const auto& status : statuses) {
                text(status.status); add(status.source); add(status.until); add(status.next); add(status.count);
            }
        }
        if (const auto& swing = room.swing; swing) {
            add(swing->from.x); add(swing->from.y); add(swing->dx); add(swing->dy); add(swing->slot); add(swing->due);
        }
        for (const auto& jump : room.jumps) { add(jump.due); add(jump.target); text(jump.status); add(jump.count); }
        return hash;
    }

    void record_archive_input(const std::vector<Command>& commands) {
        if (!brood_archive_ || tick_ <= brood_archive_->start) return;
        auto& archive = *brood_archive_;
        archive.duration = tick_ - archive.start;
        if (archive.rules >= 3) archive.trace = trace_brood_state(archive.trace);
        if (archive.duration > kBroodArchiveTicks || archive.inputs.size() >= 40000 || commands.size() > 256) {
            brood_archive_.reset();
            archive_release_ = false;
            return;
        }
        if (archive_release_ || !commands.empty()) archive.inputs.push_back({archive.duration, archive_release_, commands});
        archive_release_ = false;
    }

    void handle_brood_archive(const BroodAction& action) {
        if (action.action == "save") {
            if (!finished_brood_archive_) return;
            auto file = write_brood_archive(*finished_brood_archive_);
            if (file.size() > kBroodArchiveBytes) brood_notice_ = "This recording exceeds the 2 MiB limit.";
            else {
                brood_export_ = std::move(file);
                brood_notice_ = "Recording ready to download.";
            }
        } else if (action.action == "openStart" && !brood_open_job_.valid()) {
            brood_upload_.emplace();
        } else if (action.action == "openPart" && brood_upload_) {
            if (brood_upload_->size() + action.id.size() > kBroodArchiveBytes) {
                brood_upload_.reset();
                brood_notice_ = "This recording exceeds the 2 MiB limit.";
            } else {
                *brood_upload_ += action.id;
            }
        } else if (action.action == "openFinish" && brood_upload_ && !brood_open_job_.valid()) {
            std::string source = std::move(*brood_upload_);
            brood_upload_.reset();
            FixedStepSimulation replay(*this);
            brood_open_job_ = launch_brood(
                [replay = std::move(replay), source = std::move(source)]() mutable {
                    try {
                        const auto archive = read_brood_archive(source);
                        if (!archive.definition_source.empty() && archive.catalogue != replay.catalogue_.brood->fingerprint) {
                            const auto old = replay.catalogue_.brood;
                            for (const auto& item : old->items) if (item.second.slot == "weapon") replay.catalogue_.weapons.erase(item.first);
                            for (const auto& actor : old->characters) replay.catalogue_.actors.erase(actor.first);
                            for (const auto& actor : old->enemies) replay.catalogue_.actors.erase(actor.first);
                            std::istringstream definitions(archive.definition_source);
                            replay.catalogue_.brood = std::make_shared<BroodContent>(parse_brood(definitions, replay.catalogue_));
                        }
                        if (archive.catalogue != replay.catalogue_.brood->fingerprint ||
                            replay.catalogue_.brood->characters.count(archive.character) == 0 ||
                            (!archive.arena.empty() && replay.catalogue_.brood->encounters.count(archive.arena) == 0)) {
                            throw std::runtime_error("The recording uses different campaign definitions");
                        }
                        replay.profile_path_.clear();
                        replay.pending_rewards_.clear();
                        replay.finished_brood_.reset();
                        replay.recording_brood_.reset();
                        replay.participants_ = 1;
                        replay.seed_ = archive.seed;
                        replay.brood_rules_ = archive.rules;
                        replay.brood_arena_ = archive.arena;
                        replay.run_.reset();
                        replay.phase_ = Phase::selection;
                        replay.tick_ = archive.start - 1;
                        replay.next_run_id_ = 1;
                        replay.brood_setup_ = archive.setup;
                        replay.advance_tick({SelectCharacter{archive.character}});
                        replay.profile_damage_bonus_ = archive.profile_damage;
                        if (!replay.run_) throw std::runtime_error("Cannot initialize the recorded character");
                        auto captured = std::make_shared<Catalogue>(replay.catalogue_);
                        std::size_t next = 0;
                        const std::vector<Command> empty;
                        for (Id offset = 1; offset <= archive.duration; ++offset) {
                            const bool frame = next < archive.inputs.size() && archive.inputs[next].offset == offset;
                            if (frame && archive.inputs[next].released) replay.clear_input();
                            const auto& commands = frame ? archive.inputs[next++].commands : empty;
                            replay.advance_tick(commands);
                            replay.record_archive_input(commands);
                            replay.record_brood_tick(commands);
                        }
                        if (archive.trace != 0 && (!replay.brood_archive_ || replay.brood_archive_->trace != archive.trace)) {
                            throw std::runtime_error("The recording state trace differs when replayed");
                        }
                        if (!replay.finished_brood_ ||
                            brood_fingerprint(replay.finished_brood_->original) != archive.expected) {
                            throw std::runtime_error("The recording differs when replayed on this engine");
                        }
                        replay.finished_brood_->definitions = captured;
                        for (auto& tape : replay.brood_history_tapes_) tape.definitions = captured;
                        return OpenedBroodArchive{std::move(replay.finished_brood_), std::move(source),
                            archive.trace ? "Recording opened and tick trace verified." : "Recording opened and verified.",
                            std::move(replay.brood_history_), std::move(replay.brood_history_tapes_),
                            std::move(replay.brood_history_archives_)};
                    } catch (const std::exception& error) {
                        return OpenedBroodArchive{std::nullopt, {}, error.what()};
                    }
                });
        }
    }

    void record_brood_tick(const std::vector<Command>& commands) {
        if (!run_ || !run_->brood) return;
        const auto& room = *run_->brood;
        if (recording_brood_) {
            auto& tape = *recording_brood_;
            if (tape.inputs.size() >= 18000) {
                recording_brood_.reset();
                return;
            }
            tape.inputs.push_back({commands, cleared_brood_input_});
            cleared_brood_input_ = false;
            const bool finished = room.cleared || phase_ != Phase::running;
            if (finished || room.next_event != tape.last_event || (tick_ - tape.tick) % 12 == 0) {
                tape.frames.push_back(brood_frame(*run_, catalogue_, tick_, tape.tick));
                tape.last_event = room.next_event;
            }
            if (finished) complete_brood_room();
        } else if (room.active && room.entered == tick_ &&
                   (!room.cleared || room.rooms.at(room.room).treasure)) {
            recording_brood_ = BroodTape{*run_, tick_, held_, {}, {}, brood_arena_, profile_damage_bonus_,
                                       {brood_frame(*run_, catalogue_, tick_, tick_)}, room.next_event};
            if (room.cleared || phase_ != Phase::running) complete_brood_room();
        }
    }

    void complete_brood_room() {
        auto& tape = *recording_brood_;
        tape.original = brood_report(*run_, phase_, tape.tick);
        finished_brood_ = std::move(recording_brood_);
        recording_brood_.reset();
        brood_comparison_.clear();
        brood_export_.clear();
        brood_notice_.clear();
        finished_brood_archive_ = brood_archive_;
        if (finished_brood_archive_) {
            finished_brood_archive_->expected = brood_fingerprint(finished_brood_->original);
        }
        const auto& start = finished_brood_->start;
        const auto& place = *start.brood;
        const auto& room = place.rooms.at(place.room);
        brood_history_.push_back({start.floor_id, place.room + 1,
            room.treasure ? "Treasure room" : catalogue_.brood->encounters.at(room.encounter).name});
        brood_history_tapes_.push_back(*finished_brood_);
        brood_history_archives_.push_back(finished_brood_archive_);
        brood_history_selected_ = brood_history_.size() - 1;
    }

    static std::string compare_brood_tapes(const BroodTape& a, const BroodTape& b, const std::string& label) {
        return brood_comparison_result(a.original, b.original, label, 0, &a.start, a.frames, b.frames, &b.start);
    }

    void compare_brood(const std::string& omitted, Id branch = 0) {
        auto comparison = evaluate_brood(omitted, branch, 0, true, false);
        if (!comparison.empty()) brood_comparison_ = std::move(comparison);
        else brood_notice_ = "This change cannot be applied to the recorded build.";
    }

    std::string evaluate_brood(const std::string& omitted, Id branch, Id salt, bool scenes, bool restore) const {
        const auto& tape = *finished_brood_;
        const auto& initial = *tape.start.brood;
        const bool preset = omitted.compare(0, 6, "build:") == 0;
        const bool weapon = omitted == "weapon:0" || omitted == "weapon:1";
        const bool replacement = omitted.compare(0, 8, "replace:") == 0;
        const bool custom = omitted.compare(0, 6, "setup:") == 0;
        if (branch >= tape.inputs.size() && branch != 0) return {};
        if (!preset && !weapon && !custom && !replacement && !omitted.empty() && initial.inventory.count(omitted) == 0 &&
            initial.skills.count(omitted) == 0) return {};
        FixedStepSimulation replay(*this);
        replay.profile_path_.clear();
        replay.pending_rewards_.clear();
        replay.finished_brood_.reset();
        replay.recording_brood_.reset();
        replay.participants_ = 1;
        replay.brood_arena_ = tape.arena;
        replay.profile_damage_bonus_ = tape.profile_damage;
        if (tape.definitions) replay.catalogue_ = *tape.definitions;
        replay.run_ = tape.start;
        replay.run_->brood->dice_salt = salt;
        replay.tick_ = tape.tick;
        replay.held_ = tape.held;
        replay.phase_ = Phase::running;
        replay.effect_error_.clear();
        std::optional<FixedStepSimulation> baseline;
        if (restore) baseline.emplace(replay);
        const auto apply_change = [&]() {
            if (omitted.empty()) return true;
            auto& run = *replay.run_;
            if (custom) {
                if (!configure_brood_build(run, replay.catalogue_, omitted.substr(6), false)) {
                    return false;
                }
            } else if (replacement) {
                const auto split = omitted.find(':', 8);
                if (split == std::string::npos) return false;
                const auto candidate = omitted.substr(split + 1);
                run.brood->inventory.insert(candidate);
                if (!brood_action(run, replay.catalogue_, "replace", omitted.substr(8), true)) return false;
            } else if (preset) {
                if (!prepare_brood_build(run, replay.catalogue_, omitted.substr(6))) return false;
            } else if (weapon) {
                if (!switch_weapon(run.loadout, omitted.back() - '0')) return false;
            } else if (initial.skills.count(omitted)) run.brood->skills.erase(omitted);
            else run.brood->omitted_item = omitted;
            auto& player = run.world.entities.at(run.player_id);
            player.hp = std::min(player.hp, brood_max_health(run, replay.catalogue_));
            return true;
        };
        if ((branch == 0 || restore) && !apply_change()) return {};
        std::vector<std::string> frames;
        if (scenes) frames.push_back(brood_frame(*replay.run_, replay.catalogue_, replay.tick_, tape.tick));
        Id last_event = replay.run_->brood->next_event;
        for (const auto& entry : tape.inputs) {
            if (baseline && baseline->phase_ == Phase::running && !baseline->run_->brood->cleared) {
                if (entry.clear_input) baseline->clear_input();
                baseline->advance_tick(entry.commands);
            }
            if (entry.clear_input) replay.clear_input();
            replay.advance_tick(entry.commands);
            const Id offset = replay.tick_ - tape.tick;
            const bool finished = replay.phase_ != Phase::running || replay.run_->brood->cleared;
            if (!finished && offset == branch) {
                if (restore) {
                    const auto& original_run = *baseline->run_;
                    replay.run_->loadout = original_run.loadout;
                    auto& active = *replay.run_->brood;
                    active.worn = original_run.brood->worn;
                    active.skills = original_run.brood->skills;
                    active.omitted_item.clear();
                    auto& player = replay.run_->world.entities.at(replay.run_->player_id);
                    player.hp = std::min(player.hp, brood_max_health(*replay.run_, replay.catalogue_));
                    baseline.reset();
                } else if (!apply_change()) return {};
            }
            if (scenes && (finished || offset == branch || offset % 12 == 0 || offset == tape.inputs.size() ||
                           replay.run_->brood->next_event != last_event)) {
                frames.push_back(brood_frame(*replay.run_, replay.catalogue_, replay.tick_, tape.tick));
                last_event = replay.run_->brood->next_event;
            }
            if (finished) break;
        }
        if (!scenes) {
            const auto& run = *replay.run_;
            const bool won = replay.phase_ == Phase::victory ||
                             (replay.phase_ == Phase::running && run.brood->cleared);
            const auto player = run.world.entities.find(run.player_id);
            return nlohmann::json{{"hp", player == run.world.entities.end() ? 0 : player->second.hp},
                                  {"won", won}, {"dealt", run.brood->dealt}, {"taken", run.brood->taken},
                                  {"healing", run.brood->healing}, {"ticks", replay.tick_ - tape.tick}}.dump();
        }
        return brood_comparison_result(tape.original, brood_report(*replay.run_, replay.phase_, tape.tick),
            custom ? "build:Custom loadout" : omitted, branch, &tape.start, tape.frames, frames);
    }

    void study_brood_replay(const std::string& request) {
        const auto split = request.find(':');
        const auto mode = request.substr(0, split);
        const auto part = split == std::string::npos ? std::string{} : request.substr(split + 1);
        if (mode != "luck" && mode != "turns" && mode != "replacements") return;
        auto analysis = *this;
        if (analysis.finished_brood_->definitions) analysis.catalogue_ = *analysis.finished_brood_->definitions;
        brood_study_job_ = launch_brood([analysis = std::move(analysis), mode, part]() mutable {
            using Json = nlohmann::json;
            const auto& tape = *analysis.finished_brood_;
            const auto& catalog = *analysis.catalogue_.brood;
            const int max_hp = brood_max_health(tape.start, analysis.catalogue_);
            std::vector<BroodTrial> trials;
            const auto evaluate = [&](std::string label, const std::string& change, Id at, Id salt, bool restore) {
                const auto value = analysis.evaluate_brood(change, at, salt, false, restore);
                if (value.empty()) return;
                const auto row = Json::parse(value);
                trials.push_back({std::move(label), row["hp"], row["dealt"], row["taken"], row["ticks"],
                                  row["won"], row["healing"], max_hp});
            };
            evaluate("Recorded build", "", 0, 0, false);
            if (mode == "luck") {
                for (Id salt = 1; salt <= 32; ++salt) evaluate("Different combat rolls", "", 0, salt, false);
            } else if (mode == "turns" && !part.empty()) {
                evaluate("Without this piece throughout", part, 0, 0, false);
                const auto events = Json::parse(tape.original).at("events");
                std::set<Id> moments;
                for (const auto& event : events) {
                    const Id tick = event.at("tick");
                    if (tick > 0 && tick < tape.inputs.size()) moments.insert(tick);
                }
                std::size_t n = 0;
                const auto stride = std::max<std::size_t>(1, (moments.size() + 63) / 64);
                for (const auto tick : moments) {
                    if (n++ % stride == 0) evaluate("Restore at tick " + std::to_string(tick), part, tick, 0, true);
                }
                if (trials.size() > 2) {
                    const auto baseline = trials[1];
                    const auto same_outcome = [&](const auto& row) {
                        return row.won == baseline.won && row.hp == baseline.hp && row.dealt == baseline.dealt &&
                               row.taken == baseline.taken && row.healed == baseline.healed && row.ticks == baseline.ticks;
                    };
                    trials.erase(std::remove_if(trials.begin() + 2, trials.end(), same_outcome), trials.end());
                }
            } else if (mode == "replacements") {
                const auto current = catalog.items.find(part);
                if (current != catalog.items.end()) {
                    for (const auto& [id, item] : catalog.items) {
                        if (id != part && item.slot == current->second.slot) {
                            evaluate(item.name, "replace:" + part + ":" + id, 0, 0, false);
                        }
                    }
                }
            }
            const auto title = mode == "luck" ? "Luck: same inputs, different combat rolls" :
                               mode == "turns" ? "Turning points: restore the original build" :
                               "What-if: replacements for the selected slot";
            auto study = Json::parse(brood_study_result(catalog, "", trials, ""));
            study["encounter"] = title;
            return study.dump();
        });
    }

    void study_brood(std::string encounter, const std::string& preset = {}, bool matrix = false,
                     const std::string& mode = "", unsigned seeds = 8) {
        if (encounter.empty()) {
            encounter = brood_arena_.empty() ? "three-goblins" : brood_arena_;
            if (finished_brood_) {
                const auto& room = *finished_brood_->start.brood;
                encounter = room.rooms.at(room.room).encounter;
            }
        }
        if (!catalogue_.brood->encounters.count(encounter)) return;
        const auto& content = *catalogue_.brood;
        if (!preset.empty() && std::none_of(content.builds.begin(), content.builds.end(),
                                           [&](const auto& build) { return build.name == preset; })) return;
        FixedStepSimulation study(*this);
        study.profile_path_.clear();
        study.pending_rewards_.clear();
        study.finished_brood_.reset();
        study.recording_brood_.reset();
        study.participants_ = 1;
        study.brood_arena_ = encounter;
        brood_study_job_ = launch_brood(
            [study = std::move(study), encounter, preset, matrix, mode, seeds]() mutable {
                const auto& content = *study.catalogue_.brood;
                struct Variant { std::string label, character, omitted, build; };
                std::vector<Variant> variants;
                for (const auto& build : content.builds) {
                    if (preset.empty()) {
                        if (mode == "characters") {
                            for (const auto& [id, character] : content.characters) {
                                variants.push_back({build.name + " / " + character.name, id, "", build.name});
                            }
                        } else variants.push_back({build.name, build.character, "", build.name});
                    } else if (build.name == preset) {
                        variants.push_back({"Full " + build.name, build.character, "", build.name});
                        for (const auto& item : build.items) {
                            variants.push_back({"Without " + content.items.at(item).name, build.character, item, build.name});
                        }
                        for (const auto& [id, level] : build.skills) {
                            if (level > 0) variants.push_back({"Without " + content.skills.at(id).name, build.character, id, build.name});
                        }
                    }
                }
                const auto run_encounter = [&](const std::string& id) {
                    std::vector<BroodTrial> results;
                    study.brood_arena_ = id;
                    for (const auto& variant : variants) {
                        for (Id seed = 1; seed <= seeds; ++seed) {
                        study.run_.reset();
                        study.phase_ = Phase::selection;
                        study.tick_ = 0;
                        study.seed_ = seed;
                        study.advance_tick({SelectCharacter{variant.character}});
                        if (!study.run_) continue;
                        if (mode == "characters") {
                            prepare_brood_build(*study.run_, study.catalogue_, variant.build);
                            study.run_->world.entities.at(study.run_->player_id).definition = variant.character;
                        }
                        if (mode == "rooms") {
                            auto& progress = *study.run_->brood;
                            const auto floor = std::find_if(content.floors.begin(), content.floors.end(), [&](const auto& f) {
                                return std::find(f.encounters.begin(), f.encounters.end(), id) != f.encounters.end();
                            });
                            const auto index = static_cast<std::size_t>(floor - content.floors.begin());
                            if (index < 2) {
                                if (progress.worn.size() > 2 * (index + 1)) progress.worn.resize(2 * (index + 1));
                                int points = 3 * static_cast<int>(index + 1);
                                for (auto& [_, level] : progress.skills) {
                                    level = std::min(level, points);
                                    points -= level;
                                }
                                auto& hero = study.run_->world.entities.at(study.run_->player_id);
                                hero.hp = std::min(hero.hp, brood_max_health(*study.run_, study.catalogue_));
                            }
                        }
                        if (!variant.omitted.empty()) {
                            auto& run = *study.run_;
                            if (!run.brood->skills.erase(variant.omitted)) run.brood->omitted_item = variant.omitted;
                            auto& hero = run.world.entities.at(run.player_id);
                            hero.hp = std::min(hero.hp, brood_max_health(run, study.catalogue_));
                        }
                        for (Id tick = 0; tick < (id.empty() ? 72000u : 9000u) && study.phase_ == Phase::running; ++tick) {
                            const auto input = tick % 3 == 0 ? brood_bot_input(*study.run_, study.catalogue_)
                                                            : std::vector<Command>{};
                            study.advance_tick(input);
                        }
                        const auto& run = *study.run_;
                        const auto hero = run.world.entities.find(run.player_id);
                        results.push_back({variant.label, hero == run.world.entities.end() ? 0 : hero->second.hp,
                                           id.empty() ? run.brood->expedition_dealt : run.brood->dealt,
                                           id.empty() ? run.brood->expedition_taken : run.brood->taken, study.tick_,
                                           study.phase_ == Phase::victory,
                                           id.empty() ? run.brood->expedition_healing : run.brood->healing,
                                           brood_max_health(run, study.catalogue_), seed, run.floor_id,
                                           run.brood->encounters_cleared});
                        }
                    }
                    return brood_study_result(content, id, results, preset);
                };
                if (!matrix) return run_encounter(mode == "expedition" ? "" : encounter);
                std::vector<std::string> reports;
                for (const auto& [id, definition] : content.encounters) {
                    const bool portal = std::any_of(definition.waves.begin(), definition.waves.end(),
                                                   [](const auto& wave) { return wave.interval > 0; });
                    if ((mode == "portals" && !portal) || (mode == "rooms" && portal)) continue;
                    reports.push_back(run_encounter(id));
                }
                return brood_study_matrix(reports);
            });
    }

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
        std::vector<BroodRoom> brood_rooms;
        if (catalogue_.brood) {
            auto layout = brood_arena_.empty() ? make_brood_floor(*catalogue_.brood, seed_, 0, brood_rules_)
                                               : make_brood_arena(*catalogue_.brood, brood_arena_, seed_);
            floor = std::move(layout.floor);
            brood_rooms = std::move(layout.rooms);
        } else if (!arena_floors_.empty()) {
            floor = arena_floors_.front();
        } else if (scenario_ == Scenario::fixture) {
            floor = make_fixture_floor();
        } else {
            floor = generate_floor(floor_seed(seed_, 1), 1);
        }

        run_ = start_run(next_run_id_++, seed_, definition->second, catalogue_, std::move(floor),
                         catalogue_.brood ? static_cast<Id>(catalogue_.brood->floors.size()) : floors_);
        if (catalogue_.brood) {
            enter_brood_floor(*run_, catalogue_, std::move(brood_rooms));
            run_->brood->rules = brood_rules_;
            run_->brood->windups_enabled = brood_rules_ >= 2;
            if (!brood_arena_.empty()) {
                prepare_brood_build(*run_, catalogue_);
                if (!brood_setup_.empty() && !configure_brood_build(*run_, catalogue_, brood_setup_, true)) {
                    brood_setup_.clear();
                }
            }
        }
        effect_error_.clear();
        recording_brood_.reset();
        finished_brood_.reset();
        cleared_brood_input_ = false;
        brood_comparison_.clear();
        finished_brood_archive_.reset();
        brood_history_.clear();
        brood_history_tapes_.clear();
        brood_history_archives_.clear();
        brood_history_selected_ = 0;
        brood_paused_ = brood_stopped_ = false;
        brood_preview_.clear();
        brood_export_.clear();
        brood_notice_.clear();
        archive_release_ = false;
        if (run_->brood) {
            brood_archive_ = BroodArchive{seed_, tick_, 0, profile_damage_bonus_, brood_rules_, definition_id,
                                         brood_arena_, catalogue_.brood->fingerprint, {}, brood_arena_.empty() ? "" : brood_setup_, {},
                                         catalogue_.brood};
        }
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
        if (run.brood) brood_tick(run, catalogue_, tick_);
        if (run.player_attack_cooldown > 0) --run.player_attack_cooldown;
        if (run.brood && run.player_attack_cooldown == 0 && run.brood->queued_weapon >= 0) {
            switch_weapon(run.loadout, static_cast<unsigned>(run.brood->queued_weapon));
            run.brood->queued_weapon = -1;
        }
        if (run.player_ability_cooldown > 0) --run.player_ability_cooldown;
        for (auto& entry : run.world.entities) {
            if (entry.second.cooldown_remaining > 0) --entry.second.cooldown_remaining;
        }

        // 2. Decisions: every enemy reads the same frozen tick-start state.
        const std::vector<EnemyIntent> intents = decide_enemy_moves(run);
        // 3. Movement: player first (ID 1), then enemies in ascending ID.
        const unsigned cadence = run.brood
            ? brood_cadence(run, catalogue_, run.player_id, kMovementCadence, true,
                            active_weapon(run.loadout) ? active_weapon(run.loadout)->definition : "")
            : kMovementCadence;
        if (tick_ % cadence == 0 && held_) move_player(run, *held_);
        if (run.brood) update_brood_room(run, catalogue_, tick_);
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

#ifdef DCDC_WASM
        evaluate_partition(world, enemies, run.player_id, decision_tick, 0, enemies.size(), moves);
        return moves;
#else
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
            workers.emplace_back([this, &world, &enemies, &moves, player = run.player_id, decision_tick, begin, end] {
                evaluate_partition(world, enemies, player, decision_tick, begin, end, moves);
            });
        }
        evaluate_partition(world, enemies, run.player_id, decision_tick, 0, std::min(chunk, enemies.size()), moves);
        for (std::thread& worker : workers) worker.join();
        return moves;
#endif
    }

    // Each partition writes its own slots, so results merge in stable ID order without locks.
    void evaluate_partition(const World& world, const std::vector<const Entity*>& enemies,
                                   Id player, Id tick, std::size_t begin, std::size_t end,
                                   std::vector<EnemyIntent>& moves) const {
        for (std::size_t index = begin; index < end; ++index) {
            const Id actor = enemies[index]->id;
            const Id cadence = run_ ? brood_cadence(*run_, catalogue_, actor, kEnemyMovementCadence, true, {}, tick_)
                                   : kEnemyMovementCadence;
            moves[index] = decide_enemy(world, actor, player, tick, cadence);
        }
    }

    // Attempt one step for a live actor against the current occupancy.
    bool try_step(Run& run, Entity& entity, SetMovement direction) {
        if (entity.hp <= 0 || brood_stopped(run, catalogue_, entity.id)) return false;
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
            if (enemy == run.world.entities.end() || enemy->second.hp <= 0 ||
                (run.brood && run.brood->windups.count(move.actor))) continue;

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
        const bool timed = run.brood && run.brood->rules >= 3;
        const bool stunned = brood_stopped(run, catalogue_, run.player_id);
        if (stunned) {
            if (timed) run.brood->swing.reset();
            return;
        }
        if (pending_attacks_.empty() && (!timed || !run.brood->swing)) return;
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end() || player->second.hp <= 0) return;

        std::vector<PendingAttack> released;
        if (timed) {
            auto& progress = *run.brood;
            if (!progress.swing) {
                if (progress.cleared || run.player_attack_cooldown > 0) return;
                const PendingAttack* chosen = nullptr;
                const WeaponDefinition* definition = nullptr;
                for (const auto& intent : pending_attacks_) {
                    if (std::abs(intent.dx) + std::abs(intent.dy) != 1 || intent.slot < 0) continue;
                    const auto* weapon = weapon_definition_at(run.loadout, catalogue_, static_cast<unsigned>(intent.slot));
                    if (!weapon || weapon->id == progress.omitted_item) continue;
                    if (!chosen) { chosen = &intent; definition = weapon; }
                    if (resolve_direct_attack(run.world, {run.player_id, intent.dx, intent.dy}, *weapon)) {
                        chosen = &intent;
                        definition = weapon;
                        break;
                    }
                }
                if (!chosen) return;
                const auto cadence = brood_cadence(run, catalogue_, run.player_id, definition->cooldown_ticks, false, definition->id);
                const auto windup = std::min(catalogue_.brood->hero_windup, cadence);
                const Id event = brood_log(run, tick_, "attack", definition->id, run.player_id);
                progress.swing = BroodProgress::Swing{player->second.position, chosen->dx, chosen->dy, chosen->slot,
                                                     tick_ + windup, event};
                run.player_attack_cooldown = cadence + 1;
            }
            if (progress.swing->due > tick_) return;
            auto swing = *progress.swing;
            progress.swing.reset();
            swing.from = player->second.position;
            progress.last_swing = swing;
            released.push_back({swing.dx, swing.dy, swing.slot, swing.event});
        }
        for (const PendingAttack& attack : timed ? released : pending_attacks_) {
            if (!timed && run.player_attack_cooldown > 0) return; // cadence consumed by an earlier attack
            if (attack.slot < 0) continue;

            const WeaponDefinition* weapon = weapon_definition_at(
                run.loadout, catalogue_, static_cast<unsigned>(attack.slot));
            if (weapon == nullptr || (run.brood && weapon->id == run.brood->omitted_item)) continue;

            std::optional<Hit> hit = resolve_direct_attack(
                run.world, Attack{run.player_id, attack.dx, attack.dy}, *weapon);
            if (!hit) {
                if (timed) brood_log(run, tick_, "miss", weapon->id, run.player_id, 0, 0, attack.cause);
                continue;
            }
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
                if (!apply_hit(run, *hit, build, attack.cause)) return;
                for (std::size_t index = 1; index < chain.size(); ++index) {
                    const Id target = chain[index];
                    // A trigger from the primary root may already have removed the arc.
                    const auto victim = run.world.entities.find(target);
                    if (victim == run.world.entities.end() || victim->second.hp <= 0) continue;
                    const Hit arc{run.player_id, target, weapon->damage, weapon->id};
                    if (!apply_hit(run, arc, build, attack.cause)) return;
                }
                // One cast, one cadence: a missing arc still spends it.
                if (!timed) run.player_attack_cooldown = brood_cadence(run, catalogue_, run.player_id, weapon->cooldown_ticks,
                                                              false, weapon->id);
                continue;
            }

            if (!apply_hit(run, *hit, build, attack.cause)) return;
            if (!timed) run.player_attack_cooldown = brood_cadence(run, catalogue_, run.player_id, weapon->cooldown_ticks,
                                                          false, weapon->id);
        }
    }

    // The character ability: one fixed-damage root per live enemy around the player, in
    // ascending entity ID. The empty build is deliberate: only the catalogue damage applies,
    // never the weapon, passives, sharpen, profile or armor, while the actor's own triggers and
    // defeat accounting still resolve through the shared effects path.
    void resolve_player_ability(Run& run) {
        if (!ability_requested_ || brood_stopped(run, catalogue_, run.player_id)) return;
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

    bool resolve_brood_windups(Run& run, const Entity& player) {
        auto& pending = run.brood->windups;
        for (auto entry = pending.begin(); entry != pending.end();) {
            const Id actor = entry->first;
            const auto preparation = entry->second;
            if (preparation.due > tick_) {
                ++entry;
                continue;
            }
            entry = pending.erase(entry);
            const auto enemy = run.world.entities.find(actor);
            if (enemy == run.world.entities.end() || enemy->second.hp <= 0 ||
                brood_stopped(run, catalogue_, actor)) continue;
            const int dx = player.position.x - preparation.from.x;
            const int dy = player.position.y - preparation.from.y;
            const int distance = std::abs(dx) + std::abs(dy);
            const bool on_ray = distance > 0 && distance <= preparation.reach &&
                dx == preparation.dx * distance && dy == preparation.dy * distance;
            if (!on_ray || !enemy_can_strike(run.world, actor, run.player_id)) {
                brood_log(run, tick_, "dodge", enemy->second.definition, actor, run.player_id, 0,
                          preparation.event);
                continue;
            }
            DamageBuild build;
            build.modifiers = enemy->second.modifiers;
            if (!apply_hit(run, {actor, player.id, enemy->second.attack_damage, enemy->second.definition},
                           build, preparation.event)) return false;
            if (player.hp <= 0) return true;
        }
        return true;
    }

    void resolve_enemy_attacks(Run& run, const std::vector<EnemyIntent>& moves) {
        const auto player = run.world.entities.find(run.player_id);
        if (player == run.world.entities.end() || player->second.hp <= 0) return;

        if (run.brood && !resolve_brood_windups(run, player->second)) return;
        if (player->second.hp <= 0) return;

        for (const EnemyIntent& move : moves) {
            if (!move.attack && !move.fire) continue;
            if (run.brood && run.brood->windups.count(move.actor)) continue;
            const auto enemy = run.world.entities.find(move.actor);
            if (enemy == run.world.entities.end() || enemy->second.hp <= 0) continue;
            if (enemy->second.cooldown_remaining > 0 || brood_stopped(run, catalogue_, move.actor)) continue;

            // The player may have moved since the decision, so the whole ray is re-checked:
            // the strike or shot stands only while it is cardinal, in range and clear now.
            if (!enemy_can_strike(run.world, move.actor, run.player_id)) continue;

            if (move.fire) {
                spawn_projectile(run, enemy->second, player->second);
                enemy->second.cooldown_remaining = brood_cadence(run, catalogue_, move.actor,
                                                                  enemy->second.attack_cooldown, false);
                continue;
            }

            if (const unsigned windup = brood_windup_ticks(run, catalogue_, move.actor, tick_)) {
                const Tile from = enemy->second.position;
                const Tile to = player->second.position;
                const auto cadence = brood_cadence(run, catalogue_, move.actor, windup, false);
                const Id event = brood_log(run, tick_, "windup", enemy->second.definition, move.actor, run.player_id);
                run.brood->windups.emplace(move.actor, BroodWindup{
                    from, sign_of(to.x - from.x), sign_of(to.y - from.y), enemy->second.attack_range,
                    tick_ + cadence, event
                });
                enemy->second.cooldown_remaining = std::max(cadence + 1,
                    brood_cadence(run, catalogue_, move.actor, enemy->second.attack_cooldown, false));
                continue;
            }
            DamageBuild build;
            build.modifiers = enemy->second.modifiers;
            const Hit hit{move.actor, run.player_id, enemy->second.attack_damage,
                          enemy->second.definition};
            if (!apply_hit(run, hit, build)) return;
            enemy->second.cooldown_remaining = brood_cadence(run, catalogue_, hit.source,
                                                              enemy->second.attack_cooldown, false);
        }
    }

    // Every hit reaches health through the effects resolver; there is no second damage path.
    // A content failure (arithmetic overflow or the 256-operation root limit) is recorded and
    // ends the run instead of continuing with truncated work.
    bool apply_hit(Run& run, Hit hit, const DamageBuild& build, Id cause = 0) {
        const bool critical = brood_prepare_hit(run, catalogue_, hit, tick_);
        const EffectResolution resolution = resolve_effects(run.world, hit, build);
        if (resolution.ok) {
            if (run.brood && !resolution.log.empty()) {
                brood_after_hit(run, catalogue_, hit, tick_, static_cast<int>(resolution.log.front().applied), critical, cause);
            }
            return true;
        }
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
            if (run.brood) brood_defeated(run, catalogue_, entry->first, tick_);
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
        if (run.brood) {
            update_brood_room(run, catalogue_, tick_);
            if (boss_defeated || (run.floor_cleared && (!brood_arena_.empty() || run.floor_id == run.floor_count))) {
                phase_ = Phase::victory;
                run.world.projectiles.clear();
                held_.reset();
                if (brood_arena_.empty()) queue_victory_reward(run);
                return;
            }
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
        if (run.brood) {
            auto layout = make_brood_floor(*catalogue_.brood, run.seed, next_floor - 1, run.brood->rules);
            advance_floor(run, catalogue_, std::move(layout.floor));
            enter_brood_floor(run, catalogue_, std::move(layout.rooms));
            held_.reset();
            return;
        }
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
            if (catalogue_.brood && catalogue_.brood->characters.count(entry.first) == 0) continue;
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
    std::string brood_arena_;
    std::optional<BroodTape> recording_brood_, finished_brood_;
    std::shared_ptr<const BroodTape> pinned_brood_;
    bool cleared_brood_input_ = false;
    std::string brood_comparison_;
    std::shared_future<std::string> brood_study_job_;
    std::string brood_study_;
    std::optional<BroodArchive> brood_archive_, finished_brood_archive_;
    bool archive_release_ = false;
    unsigned brood_rules_ = 3;
    bool brood_paused_ = false, brood_stopped_ = false;
    std::string brood_setup_, brood_preview_;
    std::vector<BroodRoomRecording> brood_history_;
    std::vector<BroodTape> brood_history_tapes_;
    std::vector<std::optional<BroodArchive>> brood_history_archives_;
    std::size_t brood_history_selected_ = 0;
    std::optional<std::string> brood_upload_;
    std::shared_future<OpenedBroodArchive> brood_open_job_;
    std::string brood_export_, brood_notice_;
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

bool brood_bot_step(Simulation& simulation) {
    auto* fixed = dynamic_cast<FixedStepSimulation*>(&simulation);
    return fixed && fixed->brood_bot_step();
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
