#include "campaign.hpp"
#include "combat.hpp"
#include "run.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <map>
#include <queue>

namespace dcdc {

std::vector<Command> campaign_bot_input(const Run& run, const Catalogue& catalogue) {
    const auto player = run.world.entities.find(run.player_id);
    if (player == run.world.entities.end()) return {};
    const auto& hero = player->second;
    const auto* weapon = weapon_definition_at(run.loadout, catalogue, run.loadout.active_slot);
    if (!weapon) {
        const unsigned other = 1 - run.loadout.active_slot;
        return weapon_definition_at(run.loadout, catalogue, other) ? std::vector<Command>{SelectWeapon{other}}
                                                                  : std::vector<Command>{};
    }
    if (weapon->id == run.campaign->omitted_item) {
        const unsigned other = 1 - run.loadout.active_slot;
        if (weapon_definition_at(run.loadout, catalogue, other)) {
            return {SetMovement{0, 0}, SelectWeapon{other}};
        }
        return {SetMovement{0, 0}};
    }
    constexpr std::array<Tile, 4> directions{{{1, 0}, {0, 1}, {-1, 0}, {0, -1}}};
    using Point = std::pair<int, int>;
    std::set<Point> threatened;
    for (const auto& [_, windup] : run.campaign->windups) {
        for (int offset = 1; offset <= windup.reach; ++offset) {
            Tile tile{windup.from.x + offset * windup.dx, windup.from.y + offset * windup.dy};
            if (is_solid(run.world.floor.grid, tile)) break;
            threatened.emplace(tile.x, tile.y);
        }
    }
    if (threatened.count({hero.position.x, hero.position.y})) {
        for (const auto& direction : directions) {
            const Tile next{hero.position.x + direction.x, hero.position.y + direction.y};
            if (is_solid(run.world.floor.grid, next) || threatened.count({next.x, next.y})) continue;
            const auto occupied = std::any_of(run.world.entities.begin(), run.world.entities.end(), [&](const auto& entry) {
                return entry.second.hp > 0 && same_tile(entry.second.position, next);
            });
            if (!occupied) return {SetMovement{direction.x, direction.y}};
        }
    }
    for (const auto& direction : directions) {
        if (resolve_direct_attack(run.world, {hero.id, direction.x, direction.y}, *weapon)) {
            return {SetMovement{0, 0}, AttackAt{direction.x, direction.y}};
        }
    }

    // Find a reachable square next to a live enemy using the same walls and occupancy as play.
    // The bot's policy is deliberately shared by every build and never reads its own health.
    std::map<Point, bool> occupied;
    for (const auto& [id, enemy] : run.world.entities) {
        if (id != hero.id && enemy.hp > 0) occupied[{enemy.position.x, enemy.position.y}] = true;
    }
    std::set<Point> goals;
    if (occupied.empty() && run.campaign->cleared && run.campaign->rooms.size() > 1) {
        const auto& progress = *run.campaign;
        if (progress.points > 0) {
            const auto build = std::find_if(catalogue.campaign->builds.begin(), catalogue.campaign->builds.end(),
                [&](const auto& preset) { return preset.character == hero.definition; });
            if (build != catalogue.campaign->builds.end()) {
                for (const auto& [id, wanted] : build->skills) {
                    const auto level = progress.skills.find(id);
                    if (level == progress.skills.end() || level->second < wanted) {
                        return {SetMovement{0, 0}, CampaignAction{"skill", id}};
                    }
                }
            }
        }
        const auto& room = progress.rooms.at(progress.room);
        const Tile centre{room.left + room.size / 2, room.top + room.size / 2};
        if (!progress.rewards.empty()) {
            if (tile_distance(hero.position, centre) <= 1) {
                const auto reward = progress.rewards.front();
                return {SetMovement{0, 0}, CampaignAction{"reward", std::to_string(reward)}};
            }
            goals.emplace(centre.x, centre.y);
        } else if (exit_unlocked(run)) {
            return {SetMovement{0, 0}, AdvanceFloor{}};
        } else {
            for (std::size_t i = 0; i < progress.rooms.size(); ++i) {
                if (progress.completed.count(i)) continue;
                const auto& target = progress.rooms[i];
                goals.emplace(target.left + target.size / 2, target.top + target.size / 2);
            }
        }
    }
    if (occupied.empty() && goals.empty()) return {SetMovement{0, 0}};
    struct Step { Tile tile; SetMovement first; };
    std::set<Point> seen{{hero.position.x, hero.position.y}};
    std::queue<Step> pending;
    pending.push({hero.position, {0, 0}});
    while (!pending.empty()) {
        const auto step = pending.front();
        pending.pop();
        if (goals.count({step.tile.x, step.tile.y})) return {step.first};
        for (const auto& direction : directions) {
            const Tile next{step.tile.x + direction.x, step.tile.y + direction.y};
            const Point point{next.x, next.y};
            if (occupied.count(point)) return {step.first};
            if (is_solid(run.world.floor.grid, next) || !seen.insert(point).second) continue;
            const auto first = same_tile(step.tile, hero.position) ? SetMovement{direction.x, direction.y}
                                                                   : step.first;
            pending.push({next, first});
        }
    }
    return {SetMovement{0, 0}};
}

std::string campaign_study_matrix(const std::vector<std::string>& reports) {
    nlohmann::json matrix = nlohmann::json::array();
    for (const auto& report : reports) matrix.push_back(nlohmann::json::parse(report));
    return nlohmann::json{{"encounter", "All encounters"}, {"preset", ""},
                          {"rows", nlohmann::json::array()}, {"matrix", matrix}}.dump();
}

std::string campaign_study_result(const CampaignContent& content, const std::string& encounter,
                               const std::vector<CampaignTrial>& trials, const std::string& preset) {
    using Json = nlohmann::json;
    Json rows = Json::array();
    std::vector<std::string> labels;
    for (const auto& trial : trials) {
        if (std::find(labels.begin(), labels.end(), trial.label) == labels.end()) labels.push_back(trial.label);
    }
    for (const auto& label : labels) {
        int count = 0, wins = 0, hp = 0, dealt = 0, taken = 0, healed = 0, percent = 0;
        Id ticks = 0, floor = 0;
        int rooms = 0, min_hp = 0, max_hp = 0;
        Json seeds = Json::array();
        for (const auto& trial : trials) {
            if (trial.label != label) continue;
            min_hp = count ? std::min(min_hp, trial.hp) : trial.hp;
            max_hp = std::max(max_hp, trial.hp);
            if (trial.seed) seeds.push_back(std::to_string(trial.seed));
            floor += trial.floor;
            rooms += trial.rooms;
            ++count;
            wins += trial.won;
            hp += trial.hp;
            dealt += trial.dealt;
            taken += trial.taken;
            healed += trial.healed;
            percent += trial.max_hp ? 100 * trial.hp / trial.max_hp : 0;
            ticks += trial.ticks;
        }
        if (count) rows.push_back({{"name", label}, {"runs", count}, {"wins", wins},
                                   {"hp", hp / count}, {"hpPercent", percent / count}, {"dealt", dealt / count},
                                   {"taken", taken / count}, {"healed", healed / count},
                                   {"ticks", ticks / count}, {"minHp", min_hp}, {"maxHp", max_hp},
                                   {"floor", floor / count}, {"rooms", rooms / count}, {"seeds", seeds}});
    }
    return Json{{"encounter", encounter.empty() ? "Complete expedition" : content.encounters.at(encounter).name}, {"preset", preset}, {"rows", rows}}.dump();
}

} // namespace dcdc
