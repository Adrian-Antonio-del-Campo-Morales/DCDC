#pragma once

#include "dungeon.hpp"

#include <iosfwd>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace dcdc {

struct Catalogue;
struct Run;
struct Hit;

struct CampaignOperation {
    std::string type, stat, status;
    std::vector<int> by, count, damage, percent, armor, stack, health, points, critical, others;
    int within = 0;
};

struct CampaignEffect {
    std::string name, when, status;
    std::vector<int> chance;
    std::vector<CampaignOperation> operations;
    int within = 0;
    int at_least = 1;
    bool also_when_killed = false;
};

struct CampaignStatus {
    std::string name, color;
    int damage = 0, every = 0, lasts = 0, limit = 1;
    bool together = false, stops = false;
    std::map<std::string, int> stats;
};

struct CampaignItem {
    std::string name, slot, build;
    std::vector<CampaignEffect> effects;
};

struct CampaignCharacter {
    std::string name, build;
    CampaignEffect trait;
};

struct CampaignEnemy {
    int armor = 0, experience = 0, damage_max = 0;
    unsigned windup = 0;
    int grounded = 0, speed = 180, reach = 1;
    std::vector<std::string> immune;
    struct Form {
        int ticks, armor, damage, damage_max;
        unsigned attack_cooldown, windup;
        int grounded, speed, reach;
        std::string name;
        std::vector<std::string> immune;
    };
    std::vector<Form> forms;
};

struct CampaignWave {
    std::string enemy;
    int tick, count, group, interval;
    int x = -1, y = -1, portal = 0, group_index = 0;
};

struct CampaignEncounter {
    std::string name;
    int size = 12, pillars = 0, strength = 100;
    bool boss = false;
    std::vector<CampaignWave> waves;
    int portal_ticks = 0;
};

struct CampaignFloor {
    std::string name;
    int rooms, treasures, loot;
    std::vector<std::string> encounters;
};

struct CampaignFind {
    std::string item;
    int points = 0, heals = 0;
};

struct CampaignBuild {
    std::string name, character;
    std::map<std::string, int> skills;
    std::vector<std::string> items;
};

struct CampaignContent {
    std::string fingerprint, source;
    std::map<std::string, CampaignStatus> statuses;
    std::map<std::string, CampaignEffect> skills;
    std::map<std::string, CampaignItem> items;
    std::vector<std::string> skill_order, item_order;
    std::map<std::string, CampaignCharacter> characters;
    std::map<std::string, CampaignEnemy> enemies;
    std::map<std::string, CampaignEncounter> encounters;
    std::vector<CampaignFloor> floors;
    std::vector<CampaignFind> finds;
    std::vector<CampaignBuild> builds;
    std::vector<int> levels;
    std::string boss;
    unsigned hero_windup = 0;
    int hero_damage_min = 0, hero_damage_max = 0;
    int start_points = 0, rest = 0, breather = 0, offers = 3;
};

struct CampaignRoom {
    std::string encounter;
    int left = 0, top = 0, size = 0;
    bool treasure = false, loot = false;
    std::vector<std::pair<std::size_t, Tile>> links;
};

struct CampaignLayout {
    Floor floor;
    std::vector<CampaignRoom> rooms;
};

struct CampaignAffliction {
    std::string status;
    Id source = 0;
    Id until = 0, next = 0;
    int count = 1;
    Id event = 0;
};

struct CampaignEventDetail { int base = -1, before = -1, after = -1; };

struct CampaignEvent {
    Id tick = 0, actor = 0, target = 0, id = 0, cause = 0;
    std::string kind, detail;
    int value = 0, player_hp = 0;
    CampaignEventDetail numbers;
};

struct CampaignWindup {
    Tile from;
    int dx, dy, reach;
    Id due, event;
};

struct CampaignProgress {
    std::map<Id, CampaignWindup> windups;
    std::vector<CampaignRoom> rooms;
    std::size_t room = 0;
    std::set<std::size_t> visited, completed;
    std::map<std::size_t, std::vector<std::size_t>> room_rewards;
    Id entered = 0;
    bool active = false;
    bool cleared = true;
    std::vector<CampaignWave> pending;
    std::vector<std::size_t> rewards;
    std::set<std::string> inventory;
    std::vector<std::string> worn;
    std::map<std::string, int> skills;
    std::map<Id, std::vector<CampaignAffliction>> statuses;
    std::map<Id, Id> spawned;
    std::vector<CampaignEvent> events;
    Id next_event = 1;
    std::map<Id, Id> damage_causes;
    int xp = 0, level = 1, points = 0;
    std::map<std::pair<Id, Id>, Id> hits;
    Id attack_key = 0, dice_salt = 0;
    int queued_weapon = -1;
    struct Swing { Tile from; int dx, dy, slot; Id due, event; };
    std::optional<Swing> swing, last_swing;
    struct Jump { Id due, target, key, cause; std::string status; int count; };
    std::vector<Jump> jumps;
    int healing = 0, wasted = 0;
    int dealt = 0, taken = 0;
    int expedition_dealt = 0, expedition_taken = 0, expedition_healing = 0, encounters_cleared = 0;
    std::string omitted_item;
};

CampaignContent parse_campaign(std::istream& source, Catalogue& catalogue);
CampaignContent load_campaign(const std::string& path, Catalogue& catalogue);
CampaignLayout make_campaign_floor(const CampaignContent& content, Id seed, std::size_t floor);
CampaignLayout make_campaign_arena(const CampaignContent& content, const std::string& encounter, Id seed);
void enter_campaign_floor(Run& run, const Catalogue& catalogue, std::vector<CampaignRoom> rooms);
void update_campaign_room(Run& run, const Catalogue& catalogue, Id tick);
bool campaign_action(Run& run, const Catalogue& catalogue, const std::string& action, const std::string& id, bool replay = false);
bool campaign_stopped(const Run& run, const Catalogue& catalogue, Id actor);
unsigned campaign_cadence(const Run& run, const Catalogue& catalogue, Id actor,
                       unsigned base, bool movement, const std::string& weapon = {}, Id tick = 0);
int campaign_max_health(const Run& run, const Catalogue& catalogue);
void campaign_tick(Run& run, const Catalogue& catalogue, Id tick);
bool campaign_prepare_hit(Run& run, const Catalogue& catalogue, Hit& hit, Id tick, Id parent, int& rolled_damage);
void campaign_after_hit(Run& run, const Catalogue& catalogue, const Hit& hit, Id tick, int applied,
                     bool critical, Id cause, CampaignEventDetail numbers);
void campaign_defeated(Run& run, const Catalogue& catalogue, Id actor, Id tick);
struct CampaignTrial {
    std::string label;
    int hp = 0, dealt = 0, taken = 0;
    Id ticks = 0;
    bool won = false;
    int healed = 0, max_hp = 0;
    Id seed = 0, floor = 0;
    int rooms = 0;
};

std::vector<Command> campaign_bot_input(const Run& run, const Catalogue& catalogue);
// Advance a DCDC simulation using the same controller as balance studies.
bool campaign_bot_step(Simulation& simulation);
std::string campaign_study_matrix(const std::vector<std::string>& reports);
std::string campaign_study_result(const CampaignContent& content, const std::string& encounter,
                               const std::vector<CampaignTrial>& trials, const std::string& preset);
struct CampaignRoomRecording {
    Id floor;
    std::size_t room;
    std::string name;
};

struct CampaignTools {
    const Run* baseline;
    const std::string& comparison;
    const std::string& study;
    const std::string& recording;
    const std::string& notice;
    bool studying, can_save, opening;
    Id tick;
    bool paused, stopped;
    const std::vector<CampaignRoomRecording>& history;
    std::size_t selected;
    const std::string& preview;
    bool pinned;
};

std::string describe_campaign_selection(const CampaignContent& content, const std::string& arena,
                                     const CampaignTools& tools);
bool configure_campaign_build(Run& run, const Catalogue& catalogue, const std::string& spec, bool opening);
bool prepare_campaign_build(Run& run, const Catalogue& catalogue, const std::string& name = {});
std::string campaign_stat_sheet(const Run& run, const Catalogue& catalogue, Id tick);
std::string describe_campaign(const Run& run, const Catalogue& catalogue, const CampaignTools& tools);
std::string campaign_report(const Run& run, Phase phase, Id from);
std::string campaign_frame(const Run& run, const Catalogue& catalogue, Id tick);
std::string campaign_comparison_result(const std::string& original, const std::string& alternative,
                                    const std::string& omitted, Id branch = 0,
                                    const Run* start = nullptr,
                                    const std::vector<std::string>& original_frames = {},
                                    const std::vector<std::string>& replay_frames = {},
                                    const Run* other = nullptr);
unsigned campaign_windup_ticks(const Run& run, const Catalogue& catalogue, Id actor, Id tick);
Id campaign_log(Run& run, Id tick, std::string kind, std::string detail,
               Id actor = 0, Id target = 0, int value = 0, Id cause = 0, CampaignEventDetail numbers = {});

} // namespace dcdc
