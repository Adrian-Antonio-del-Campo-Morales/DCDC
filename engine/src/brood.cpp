#include "brood.hpp"
#include "brood_recording.hpp"

#include "combat.hpp"
#include "run.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <tuple>

namespace dcdc {
namespace {

using Json = nlohmann::json;

std::vector<int> numbers(const Json& entry, const char* field, int fallback = 0) {
    const auto value = entry.find(field);
    if (value == entry.end()) return {fallback};
    if (value->is_array()) {
        auto result = value->get<std::vector<int>>();
        if (!result.empty()) return result;
        throw std::runtime_error(std::string("Brood Warren: empty levels for ") + field);
    }
    return {value->get<int>()};
}

int at(const std::vector<int>& values, int level) {
    return values[std::min(static_cast<std::size_t>(level - 1), values.size() - 1)];
}

BroodEffect read_effect(const Json& entry) {
    BroodEffect effect;
    effect.name = entry.at("name").get<std::string>();
    effect.when = entry.at("when").get<std::string>();
    static const std::set<std::string> triggers{"again", "always", "crit", "death", "defend", "hit", "struck"};
    if (!triggers.count(effect.when)) throw std::runtime_error("Brood Warren: unknown trigger " + effect.when);
    effect.status = entry.value("has", "");
    effect.chance = numbers(entry, "chance", 100);
    effect.within = entry.value("within", 0);
    effect.at_least = entry.value("atLeast", 1);
    effect.also_when_killed = entry.value("alsoWhenKilled", false);
    for (const auto& operation : entry.at("do")) {
        const auto type = operation.at("type").get<std::string>();
        static const std::set<std::string> operations{"alterDamage", "apply", "change", "critChance", "critical",
            "gain", "heal", "jump", "stackDamage", "strike"};
        if (!operations.count(type)) throw std::runtime_error("Brood Warren: unknown operation " + type);
        effect.operations.push_back({
            type, operation.value("stat", ""), operation.value("status", ""),
            numbers(operation, "by"), numbers(operation, "count", 1), numbers(operation, "damage"),
            numbers(operation, "percent"), numbers(operation, "percentOfArmor"),
            numbers(operation, "percentOfStack"), numbers(operation, "percentOfHealth"),
            numbers(operation, "points"), numbers(operation, "damagePercent", 200), numbers(operation, "others"),
            operation.value("within", 0),
        });
    }
    return effect;
}

int scaled_health(int value) { return std::max(1, (value + 4) / 5); }
int scaled_damage(int value) { return std::max(1, (value + 2) / 3); }
int tiles(int hundredths) { return (hundredths + 50) / 100; }

} // namespace

BroodContent load_brood(const std::string& path, Catalogue& catalogue) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("Brood Warren: cannot open " + path);
    return parse_brood(input, catalogue);
}

BroodContent parse_brood(std::istream& source, Catalogue& catalogue) {
    Json root;
    source >> root;
    BroodContent content;
    content.source = root.dump();
    content.fingerprint = brood_fingerprint(content.source);
    for (const auto& entry : root.at("statuses")) {
        content.statuses.emplace(entry.at("id").get<std::string>(), BroodStatus{
            entry.at("name").get<std::string>(), entry.at("color").get<std::string>(),
            entry.value("damage", 0), entry.value("everyTicks", 0), entry.at("lastsTicks").get<int>(),
            entry.at("stacks").get<int>(), entry.value("together", false), entry.value("stops", false),
            entry.value("each", std::map<std::string, int>{}),
        });
    }
    for (const auto& entry : root.at("effects")) {
        const auto id = entry.at("id").get<std::string>();
        if (!content.skills.emplace(id, read_effect(entry)).second) throw std::runtime_error("Brood Warren: duplicate skill " + id);
        content.skill_order.push_back(id);
    }
    if (!content.skills.count("critical-hits")) throw std::runtime_error("Brood Warren: missing base critical hits");
    const auto& hero = root.at("hero");
    content.hero_windup = hero.at("windupTicks").get<unsigned>();
    content.hero_damage_min = hero.at("damageMin").get<int>();
    content.hero_damage_max = hero.at("damageMax").get<int>();
    if (content.hero_damage_min < 0 || content.hero_damage_max < content.hero_damage_min ||
        content.hero_damage_max > 10000) throw std::runtime_error("Brood Warren: invalid hero damage range");
    content.levels = hero.at("experienceForLevel").get<std::vector<int>>();
    for (const auto& entry : root.at("items")) {
        const auto id = entry.at("id").get<std::string>();
        BroodItem item{entry.at("name").get<std::string>(), entry.at("slot").get<std::string>(),
                       entry.at("build").get<std::string>(), {}};
        for (const auto& skill : entry.at("skills")) item.effects.push_back(read_effect(skill));
        if (item.slot == "weapon") {
            WeaponDefinition weapon;
            weapon.id = id;
            weapon.damage = scaled_damage((hero.at("damageMin").get<int>() + hero.at("damageMax").get<int>()) / 2);
            weapon.range = 1;
            weapon.cooldown_ticks = hero.at("windupTicks").get<unsigned>() + hero.at("recoverTicks").get<unsigned>();
            catalogue.weapons.emplace(id, std::move(weapon));
        }
        if (!content.items.emplace(id, std::move(item)).second) throw std::runtime_error("Brood Warren: duplicate item " + id);
        content.item_order.push_back(id);
    }
    for (const auto& entry : root.at("characters")) {
        const auto id = entry.at("id").get<std::string>();
        const auto& trait = entry.at("trait");
        content.characters.emplace(id, BroodCharacter{entry.at("name").get<std::string>(),
                                                       trait.at("build").get<std::string>(), read_effect(trait)});
        ActorDefinition player{};
        player.id = id;
        player.kind = ActorKind::player;
        player.initial_hp = scaled_health(hero.at("health").get<int>());
        player.weapons = entry.at("items").get<std::vector<std::string>>();
        catalogue.actors.emplace(id, std::move(player));
    }
    for (const auto& entry : root.at("enemies")) {
        const auto id = entry.at("id").get<std::string>();
        ActorDefinition enemy{};
        enemy.id = id;
        enemy.kind = ActorKind::enemy;
        enemy.initial_hp = scaled_health(entry.at("health").get<int>());
        enemy.attack_damage = scaled_damage(entry.at("damageMin").get<int>());
        enemy.attack_range = std::max(1, tiles(entry.at("reach").get<int>()));
        enemy.attack_cooldown_ticks = entry.at("windupTicks").get<unsigned>() + entry.at("recoverTicks").get<unsigned>();
        if (entry.value("look", "") == "spitter") enemy.projectile = ProjectileDefinition{24, 8};
        BroodEnemy details{entry.value("armor", 0), entry.value("experience", 0),
                           scaled_damage(entry.at("damageMax").get<int>()),
                           entry.at("windupTicks").get<unsigned>(), entry.value("grounded", 0),
                           entry.value("speed", 180), enemy.attack_range,
                           entry.value("immune", std::vector<std::string>{}), {}};
        if (entry.contains("forms")) {
            for (const auto& form : entry.at("forms")) {
                details.forms.push_back({
                    form.at("ticks").get<int>(), form.value("armor", details.armor),
                    scaled_damage(form.value("damageMin", entry.at("damageMin").get<int>())),
                    scaled_damage(form.value("damageMax", entry.at("damageMax").get<int>())),
                    form.value("windupTicks", entry.at("windupTicks").get<unsigned>()) +
                    form.value("recoverTicks", entry.at("recoverTicks").get<unsigned>()),
                    form.value("windupTicks", entry.at("windupTicks").get<unsigned>()),
                    form.value("grounded", details.grounded), form.value("speed", details.speed),
                    std::max(1, tiles(form.value("reach", entry.at("reach").get<int>()))),
                    form.at("name").get<std::string>(), form.value("immune", details.immune),
                });
            }
        }
        content.enemies.emplace(id, std::move(details));
        catalogue.actors.emplace(id, std::move(enemy));
    }
    for (const auto& entry : root.at("encounters")) {
        BroodEncounter encounter{entry.at("name").get<std::string>(), entry.value("size", 12),
                                 entry.value("pillars", 0), entry.value("strength", 100),
                                 entry.value("boss", false), {}};
        for (const auto& spawn : entry.value("start", Json::array())) {
            encounter.waves.push_back({spawn.at("enemy").get<std::string>(), 0, 1, 1, 0,
                spawn.value("x", -1), spawn.value("y", -1)});
        }
        for (const auto& wave : entry.value("waves", Json::array())) {
            const int count = wave.at("count").get<int>();
            encounter.waves.push_back({wave.at("enemy").get<std::string>(), wave.value("atTick", 0),
                                       count, wave.value("group", count), 0});
        }
        if (entry.contains("portal")) {
            const auto& portal = entry.at("portal");
            encounter.portal_ticks = portal.at("openTicks").get<int>();
            if (encounter.portal_ticks < 120 || encounter.portal_ticks > 36000) {
                throw std::runtime_error("Brood Warren: invalid portal duration");
            }
            for (const auto& arrival : portal.at("arrivals")) {
                const int count = arrival.at("count").get<int>();
                const int group = arrival.value("group", 1);
                if (count < 1 || group < 1) throw std::runtime_error("Brood Warren: empty portal wave");
                encounter.waves.push_back({arrival.at("enemy").get<std::string>(), 0, count, group,
                                           std::max(1, encounter.portal_ticks / ((count + group - 1) / group)),
                                           -1, -1, encounter.portal_ticks});
            }
        }
        if (encounter.size < 7 || encounter.size > 24 || encounter.pillars < 0 ||
            encounter.pillars > encounter.size * encounter.size / 4 ||
            encounter.strength < 1 || encounter.strength > 1000 || encounter.waves.empty()) {
            throw std::runtime_error("Brood Warren: invalid encounter layout");
        }
        for (const auto& wave : encounter.waves) {
            if (wave.count < 1 || wave.count > 200 || wave.group < 1 || wave.group > 200 ||
                wave.tick < 0 || wave.tick > 24000 || wave.x > 800 || wave.y > 800 ||
                content.enemies.count(wave.enemy) == 0) {
                throw std::runtime_error("Brood Warren: invalid enemy wave");
            }
        }
        content.encounters.emplace(entry.at("id").get<std::string>(), std::move(encounter));
    }
    const auto& exploration = root.at("exploration");
    content.boss = exploration.at("boss").get<std::string>();
    content.start_points = exploration.at("startPoints").get<int>();
    content.rest = exploration.at("restPercent").get<int>();
    content.breather = exploration.at("breatherPercent").get<int>();
    content.offers = exploration.at("offers").get<int>();
    for (const auto& entry : exploration.at("floors")) {
        BroodFloor floor{entry.at("name").get<std::string>(), entry.at("rooms").get<int>(),
                         entry.at("treasures").get<int>(), entry.at("loot").get<int>(),
                         entry.at("encounters").get<std::vector<std::string>>()};
        if (floor.rooms < 3 || floor.rooms > 12 || floor.treasures < 0 ||
            floor.treasures > floor.rooms - 2 || floor.encounters.empty()) {
            throw std::runtime_error("Brood Warren: invalid expedition floor");
        }
        for (const auto& encounter : floor.encounters) {
            if (!content.encounters.count(encounter)) throw std::runtime_error("Brood Warren: unknown encounter " + encounter);
        }
        content.floors.push_back(std::move(floor));
    }
    if (content.floors.size() != 3 || content.encounters.count(content.boss) == 0) {
        throw std::runtime_error("Brood Warren: expected three floors and a finale");
    }
    for (const auto& entry : exploration.at("finds")) {
        BroodFind find{entry.value("item", ""), entry.value("points", 0), entry.value("healsPercent", 0)};
        if (!find.item.empty() && !content.items.count(find.item)) {
            throw std::runtime_error("Brood Warren: unknown reward " + find.item);
        }
        content.finds.push_back(std::move(find));
    }
    for (const auto& entry : exploration.at("builds")) {
        BroodBuild build;
        build.name = entry.at("name").get<std::string>();
        for (const auto& piece : entry.at("on").get<std::vector<std::string>>()) {
            if (piece == "critical-hits") continue;
            const auto separator = piece.find('@');
            if (separator != std::string::npos) {
                const auto skill = piece.substr(0, separator);
                const int level = std::stoi(piece.substr(separator + 1));
                if (!content.skills.count(skill) || level < 1 || level > 3) {
                    throw std::runtime_error("Brood Warren: invalid preset skill " + piece);
                }
                build.skills.emplace(skill, level);
            } else if (content.characters.count(piece)) {
                build.character = piece;
            } else if (content.items.count(piece)) {
                build.items.push_back(piece);
            } else throw std::runtime_error("Brood Warren: unknown preset item " + piece);
        }
        if (build.character.empty()) throw std::runtime_error("Brood Warren: build without a character");
        content.builds.push_back(std::move(build));
    }
    if (content.statuses.empty() || content.finds.empty() || content.offers < 1) {
        throw std::runtime_error("Brood Warren: incomplete campaign");
    }
    return content;
}

namespace {

constexpr int room_stride = 18;

Tile centre(const BroodRoom& room) {
    return {room.left + room.size / 2, room.top + room.size / 2};
}

void carve(FloorView& grid, Tile tile) { grid.rows.at(tile.y).at(tile.x) = '.'; }

void carve_room(FloorView& grid, const BroodRoom& room, int pillars, Id seed) {
    for (int y = 0; y < room.size; ++y) {
        for (int x = 0; x < room.size; ++x) carve(grid, {room.left + x, room.top + y});
    }
    for (int i = 0; i < pillars; ++i) {
        const int half = (room.size - 4) / 2;
        if (half < 2) break;
        // Leave the central aisles and all wall approaches clear.
        const int x = room.left + 2 + 2 * static_cast<int>(roll_index(seed, 3 * i + 1, half));
        const int y = room.top + 2 + 2 * static_cast<int>(roll_index(seed, 3 * i + 2, half));
        if (x != centre(room).x && y != centre(room).y) grid.rows[y][x] = '#';
    }
}

BroodLayout build_layout(const BroodContent& content, std::vector<BroodRoom> rooms, Id seed, bool branched = false) {
    BroodLayout layout;
    layout.rooms = std::move(rooms);
    Floor& floor = layout.floor;
    const int columns = std::min(3, static_cast<int>(layout.rooms.size()));
    const int rows = (static_cast<int>(layout.rooms.size()) + columns - 1) / columns;
    floor.grid.rows.assign(rows * room_stride + 1, std::string(columns * room_stride + 1, '#'));
    for (std::size_t i = 0; i < layout.rooms.size(); ++i) {
        BroodRoom& room = layout.rooms[i];
        const int row = static_cast<int>(i) / columns;
        int column = static_cast<int>(i) % columns;
        if (row % 2) column = columns - 1 - column;
        const auto found = content.encounters.find(room.encounter);
        const int wanted = found == content.encounters.end() ? 9 : found->second.size;
        room.size = std::clamp(wanted, 7, room_stride - 3) | 1;
        room.left = column * room_stride + (room_stride - room.size) / 2;
        room.top = row * room_stride + (room_stride - room.size) / 2;
        carve_room(floor.grid, room, found == content.encounters.end() ? 0 : found->second.pillars, seed + i);
    }
    const auto connect = [&](std::size_t a, std::size_t b) {
        Tile current = centre(layout.rooms[a]);
        const Tile destination = centre(layout.rooms[b]);
        const Tile gate = {(current.x + destination.x) / 2, (current.y + destination.y) / 2};
        while (!same_tile(current, destination)) {
            current.x += (destination.x > current.x) - (destination.x < current.x);
            current.y += (destination.y > current.y) - (destination.y < current.y);
            carve(floor.grid, current);
        }
        layout.rooms[a].links.emplace_back(b, gate);
        layout.rooms[b].links.emplace_back(a, gate);
        if (!branched) layout.rooms[a].gate = gate;
        floor.grid.rows[gate.y][gate.x] = '#';
    };
    if (branched) {
        // Reserve the last room as a leaf. Grow a seeded tree through adjacent cells so
        // alternative routes cannot intersect or bypass an unopened door.
        std::set<std::size_t> connected{0};
        std::size_t round = 0;
        const auto adjacent = [&](std::size_t a, std::size_t b) {
            return tile_distance(centre(layout.rooms[a]), centre(layout.rooms[b])) == room_stride;
        };
        while (connected.size() + 1 < layout.rooms.size()) {
            std::vector<std::pair<std::size_t, std::size_t>> edges;
            for (const auto a : connected) {
                for (std::size_t b = 1; b + 1 < layout.rooms.size(); ++b) {
                    if (!connected.count(b) && adjacent(a, b)) edges.emplace_back(a, b);
                }
            }
            if (edges.empty()) throw std::runtime_error("Disconnected Brood Warren floor");
            const auto [a, b] = edges[roll_index(seed, 923 + round++, edges.size())];
            connect(a, b);
            connected.insert(b);
        }
        const std::size_t last = layout.rooms.size() - 1;
        if (last > 0) {
            std::vector<std::size_t> neighbors;
            for (const auto a : connected) if (adjacent(a, last)) neighbors.push_back(a);
            connect(neighbors.at(roll_index(seed, 997, neighbors.size())), last);
        }
    } else {
        for (std::size_t i = 1; i < layout.rooms.size(); ++i) connect(i - 1, i);
    }
    floor.entry = centre(layout.rooms.front());
    floor.boss = centre(layout.rooms.back());
    for (const auto& [_, gate] : layout.rooms.front().links) carve(floor.grid, gate);
    return layout;
}

bool inside(const BroodRoom& room, Tile tile) {
    return tile.x >= room.left && tile.x < room.left + room.size &&
           tile.y >= room.top && tile.y < room.top + room.size;
}

bool occupied(const Run& run, Tile tile) {
    return std::any_of(run.world.entities.begin(), run.world.entities.end(), [tile](const auto& entry) {
        return entry.second.hp > 0 && same_tile(entry.second.position, tile);
    });
}

void open_gate(Run& run, const BroodRoom& room) {
    if (room.gate.x || room.gate.y) carve(run.world.floor.grid, room.gate);
}

} // namespace

BroodLayout make_brood_floor(const BroodContent& content, Id seed, std::size_t index, unsigned rules) {
    const auto& floor = content.floors.at(index);
    const auto first = roll_index(seed, 73 + index, floor.encounters.size());
    std::vector<BroodRoom> rooms(static_cast<std::size_t>(floor.rooms));
    for (std::size_t i = 1, combat = 0; i < rooms.size(); ++i) {
        auto& room = rooms[i];
        const bool last = i + 1 == rooms.size();
        if (last && index + 1 == content.floors.size()) {
            room.encounter = content.boss;
        } else if (!last && i % 2 == 0 && i / 2 <= static_cast<std::size_t>(floor.treasures)) {
            room.treasure = true;
        } else {
            room.encounter = floor.encounters[(first + combat) % floor.encounters.size()];
            room.loot = combat++ < static_cast<std::size_t>(floor.loot);
        }
    }
    return build_layout(content, std::move(rooms), seed, rules >= 3);
}

BroodLayout make_brood_arena(const BroodContent& content, const std::string& encounter, Id seed) {
    BroodRoom room;
    room.encounter = encounter;
    return build_layout(content, {room}, seed);
}

void enter_brood_floor(Run& run, const Catalogue& catalogue, std::vector<BroodRoom> rooms) {
    const auto& content = *catalogue.brood;
    if (!run.brood) {
        run.brood.emplace();
        run.brood->points = content.start_points;
        for (const auto& weapon : run.loadout.weapons) {
            if (weapon) run.brood->inventory.insert(weapon->definition);
        }
    } else {
        auto& player = run.world.entities.at(run.player_id);
        const int maximum = brood_max_health(run, catalogue);
        player.hp = std::min(maximum, player.hp + maximum * content.rest / 100);
    }
    auto& progress = *run.brood;
    progress.rooms = std::move(rooms);
    progress.room = 0;
    progress.visited = {0};
    progress.completed.clear();
    if (progress.rooms.front().encounter.empty()) progress.completed.insert(0);
    progress.room_rewards.clear();
    progress.active = false;
    progress.cleared = progress.rooms.front().encounter.empty();
    progress.pending.clear();
    progress.rewards.clear();
    progress.statuses.clear();
    progress.windups.clear();
    progress.jumps.clear();
    progress.queued_weapon = -1;
    progress.spawned.clear();
    progress.hits.clear();
    progress.damage_causes.clear();
}

Id brood_log(Run& run, Id tick, std::string kind, std::string detail, Id actor, Id target,
             int value, Id cause) {
    if (!run.brood) return 0;
    const Id id = run.brood->next_event++;
    if (value > 0 && (kind == "damage" || kind == "hit" || kind == "critical")) {
        run.brood->damage_causes[target] = id;
    }
    auto& events = run.brood->events;
    const auto player = run.world.entities.find(run.player_id);
    const int hp = player == run.world.entities.end() ? 0 : player->second.hp;
    if (kind == "heal") {
        run.brood->healing += value;
        run.brood->expedition_healing += value;
    }
    if (kind == "overheal") run.brood->wasted += value;
    if (kind == "damage" || kind == "hit" || kind == "critical") {
        if (target == run.player_id) {
            run.brood->taken += value;
            run.brood->expedition_taken += value;
        } else if (actor == run.player_id) {
            run.brood->dealt += value;
            run.brood->expedition_dealt += value;
        }
    }
    if (run.brood->rules < 3 && events.size() == 512) events.erase(events.begin(), events.begin() + 128);
    events.push_back({tick, actor, target, id, cause, std::move(kind), std::move(detail), value, hp});
    return id;
}

namespace {

void offer_rewards(Run& run, const BroodContent& content, int offers) {
    auto& progress = *run.brood;
    progress.rewards.clear();
    std::vector<std::size_t> candidates;
    for (std::size_t index = 0; index < content.finds.size(); ++index) {
        const auto& find = content.finds[index];
        if (find.item.empty() || progress.inventory.count(find.item) == 0) candidates.push_back(index);
    }
    for (int i = 0; i < offers && !candidates.empty(); ++i) {
        const auto draw = roll_index(run.seed, 128 * run.floor_id + 4 * progress.room + i, candidates.size());
        progress.rewards.push_back(candidates[draw]);
        candidates.erase(candidates.begin() + static_cast<std::ptrdiff_t>(draw));
    }
}

void spawn_wave(Run& run, const Catalogue& catalogue, BroodWave& wave, Id tick) {
    auto& progress = *run.brood;
    const auto& room = progress.rooms[progress.room];
    const auto& encounter = catalogue.brood->encounters.at(room.encounter);
    const auto& base = catalogue.actors.at(wave.enemy);
    const bool boss = encounter.boss && wave.enemy == "brood-mother";
    const int count_before = wave.count;
    const int count = std::min(wave.count, wave.group);
    const Tile hero = run.world.entities.at(run.player_id).position;
    for (int i = 0; i < count; ++i) {
        std::vector<Tile> candidates;
        for (int y = room.top + 1; y < room.top + room.size - 1; ++y) {
            for (int x = room.left + 1; x < room.left + room.size - 1; ++x) {
                const Tile tile{x, y};
                if (tile_distance(tile, hero) >= 3 && !is_solid(run.world.floor.grid, tile) && !occupied(run, tile)) {
                    candidates.push_back(tile);
                }
            }
        }
        if (candidates.empty()) break;
        const Id id = run.next_entity_id++;
        Tile tile = candidates[roll_index(run.seed, id, candidates.size())];
        if (progress.rules >= 3 && (wave.x >= 0 || wave.portal > 0)) {
            const Tile anchor{room.left + (wave.x >= 0 ? 1 + wave.x * (room.size - 3) / 800 : room.size - 3),
                              room.top + (wave.y >= 0 ? 1 + wave.y * (room.size - 3) / 800 : 2 + i % 3)};
            tile = *std::min_element(candidates.begin(), candidates.end(), [&](Tile a, Tile b) {
                return tile_distance(a, anchor) < tile_distance(b, anchor);
            });
        }
        Entity enemy = spawn_entity(id, base, tile);
        enemy.hp = std::max(1, enemy.hp * encounter.strength / 100);
        enemy.boss = boss;
        run.world.entities.emplace(id, std::move(enemy));
        progress.spawned[id] = tick;
        if (progress.rules >= 3) brood_log(run, tick, "spawn", wave.enemy, id, 0);
        --wave.count;
    }
    if (progress.rules >= 3 && wave.portal > 0 && wave.count == 0) return;
    if (progress.rules >= 3 && wave.portal > 0 && count <= count_before - wave.count) {
        const int groups = wave.group_index + 1 + (wave.count + wave.group - 1) / wave.group;
        wave.tick = 60 + (wave.portal - 60) * ++wave.group_index / groups;
    } else wave.tick += std::max(1, wave.portal > 0 && progress.rules >= 3 ? 1 : wave.interval);
}

} // namespace

void update_brood_room(Run& run, const Catalogue& catalogue, Id tick) {
    auto& progress = *run.brood;
    const auto& content = *catalogue.brood;
    const auto player = run.world.entities.find(run.player_id);
    if (player == run.world.entities.end() || player->second.hp <= 0) return;
    if (progress.cleared && progress.rules >= 3) {
        for (const auto& [next, gate] : progress.rooms[progress.room].links) {
            if (!inside(progress.rooms[next], player->second.position)) continue;
            progress.room_rewards[progress.room] = std::move(progress.rewards);
            progress.room = next;
            progress.visited.insert(next);
            progress.rewards = progress.room_rewards[next];
            progress.cleared = progress.completed.count(next) != 0;
            progress.active = false;
            if (!progress.cleared) run.world.floor.grid.rows[gate.y][gate.x] = '#';
            break;
        }
    } else if (progress.cleared && progress.room + 1 < progress.rooms.size() &&
               inside(progress.rooms[progress.room + 1], player->second.position)) {
        const Tile entrance = progress.rooms[progress.room].gate;
        run.world.floor.grid.rows[entrance.y][entrance.x] = '#';
        ++progress.room;
        progress.visited.insert(progress.room);
        progress.rewards.clear();
        progress.cleared = false;
        progress.active = false;
    }
    const auto unlock = [&] {
        progress.completed.insert(progress.room);
        if (progress.rules >= 3) {
            for (const auto& [_, gate] : progress.rooms[progress.room].links) carve(run.world.floor.grid, gate);
        } else {
            open_gate(run, progress.rooms[progress.room]);
            if (progress.room > 0) open_gate(run, progress.rooms[progress.room - 1]);
        }
    };
    const auto& room = progress.rooms[progress.room];
    if (progress.cleared) return;
    if (!progress.active) {
        if (!inside(room, player->second.position)) return;
        progress.active = true;
        progress.entered = tick;
        progress.dealt = progress.taken = progress.healing = progress.wasted = 0;
        if (progress.rules >= 3) progress.events.clear();
        if (room.treasure) {
            offer_rewards(run, content, content.offers);
            progress.cleared = true;
            unlock();
            brood_log(run, tick, "treasure", "Treasure room");
            return;
        }
        const auto& encounter = content.encounters.at(room.encounter);
        progress.pending = encounter.waves;
        progress.swing.reset();
        progress.last_swing.reset();
        if (progress.rules >= 3) for (auto& wave : progress.pending) if (wave.portal > 0) wave.tick = 60;
        brood_log(run, tick, "encounter", encounter.name);
    }
    for (auto& wave : progress.pending) {
        if (wave.count > 0 && tick - progress.entered >= static_cast<Id>(wave.tick)) {
            spawn_wave(run, catalogue, wave, tick);
        }
    }
    const auto living = std::any_of(run.world.entities.begin(), run.world.entities.end(), [](const auto& entry) {
        return entry.second.kind == ActorKind::enemy && entry.second.hp > 0;
    });
    if (living || (progress.rules >= 3 && tick - progress.entered < static_cast<Id>(content.encounters.at(room.encounter).portal_ticks)) ||
        std::any_of(progress.pending.begin(), progress.pending.end(),
                              [](const BroodWave& wave) { return wave.count > 0; })) return;
    progress.cleared = true;
    const int maximum = brood_max_health(run, catalogue);
    player->second.hp = std::min(maximum, player->second.hp + maximum * content.breather / 100);
    if (room.loot) offer_rewards(run, content, std::min(2, content.offers));
    unlock();
    if (progress.room + 1 == progress.rooms.size()) {
        run.floor_cleared = true;
        if (progress.rooms.size() > 1 && run.floor_id < run.floor_count) {
            const Tile exit = run.world.floor.boss;
            run.world.floor.grid.rows[exit.y][exit.x] = 'E';
        }
    }
    ++progress.encounters_cleared;
    brood_log(run, tick, "cleared", content.encounters.at(room.encounter).name);
}

bool brood_action(Run& run, const Catalogue& catalogue, const std::string& action, const std::string& id, bool replay) {
    auto& progress = *run.brood;
    const auto& content = *catalogue.brood;
    if (!progress.cleared && !replay) return false;
    auto& player = run.world.entities.at(run.player_id);
    const auto equip = [&](const std::string& item_id) {
        if (progress.inventory.count(item_id) == 0 || item_id == progress.omitted_item) return false;
        const auto& item = content.items.at(item_id);
        if (item.slot == "weapon") {
            auto& slots = run.loadout.weapons;
            if (std::any_of(slots.begin(), slots.end(), [&](const auto& weapon) {
                    return weapon && weapon->definition == item_id;
                })) return false;
            auto position = std::find_if(slots.begin(), slots.end(), [](const auto& slot) { return !slot; });
            if (position == slots.end()) position = slots.begin() + run.loadout.active_slot;
            *position = Item{run.next_item_id++, item_id, {}, {}};
        } else {
            if (std::find(progress.worn.begin(), progress.worn.end(), item_id) != progress.worn.end()) return false;
            const auto slot = [&](const std::string& worn) { return content.items.at(worn).slot == item.slot; };
            const auto capacity = item.slot == "ring" ? 2 : 1;
            if (std::count_if(progress.worn.begin(), progress.worn.end(), slot) >= capacity) {
                progress.worn.erase(std::find_if(progress.worn.begin(), progress.worn.end(), slot));
            }
            progress.worn.push_back(item_id);
        }
        player.hp = std::min(player.hp, brood_max_health(run, catalogue));
        return true;
    };
    if (action == "equip") return equip(id);
    if (action == "unequip") {
        auto& slots = run.loadout.weapons;
        const auto weapon = std::find_if(slots.begin(), slots.end(), [&](const auto& slot) {
            return slot && slot->definition == id;
        });
        if (weapon != slots.end()) {
            const unsigned position = static_cast<unsigned>(weapon - slots.begin());
            weapon->reset();
            if (run.loadout.active_slot == position && slots[1 - position]) run.loadout.active_slot = 1 - position;
        } else {
            const auto worn = std::find(progress.worn.begin(), progress.worn.end(), id);
            if (worn == progress.worn.end()) return false;
            progress.worn.erase(worn);
        }
        player.hp = std::min(player.hp, brood_max_health(run, catalogue));
        return true;
    }
    if (action == "replace") {
        const auto split = id.find(':');
        if (split == std::string::npos) return false;
        const auto from = id.substr(0, split), to = id.substr(split + 1);
        if (!content.items.count(from) || !content.items.count(to) || !progress.inventory.count(to) ||
            content.items.at(from).slot != content.items.at(to).slot) return false;
        if (content.items.at(to).slot == "weapon") {
            if (std::any_of(run.loadout.weapons.begin(), run.loadout.weapons.end(), [&](const auto& slot) {
                    return slot && slot->definition == to;
                })) return false;
            for (auto& slot : run.loadout.weapons) {
                if (slot && slot->definition == from) {
                    slot = Item{run.next_item_id++, to, {}, {}};
                    return true;
                }
            }
            return false;
        }
        const auto worn = std::find(progress.worn.begin(), progress.worn.end(), from);
        if (worn == progress.worn.end() ||
            std::find(progress.worn.begin(), progress.worn.end(), to) != progress.worn.end()) return false;
        *worn = to;
        player.hp = std::min(player.hp, brood_max_health(run, catalogue));
        return true;
    }
    if (action == "skill") {
        const auto skill = content.skills.find(id);
        if (progress.points < 1 || skill == content.skills.end() || id == "critical-hits") return false;
        auto& level = progress.skills[id];
        if (level >= 3) return false;
        --progress.points;
        ++level;
        return true;
    }
    if (action == "reward") {
        if (progress.rules >= 3 &&
            tile_distance(player.position, centre(progress.rooms.at(progress.room))) > 1) return false;
        const auto reward = std::find_if(progress.rewards.begin(), progress.rewards.end(), [&](std::size_t option) {
            return std::to_string(option) == id;
        });
        if (reward == progress.rewards.end()) return false;
        const auto& find = content.finds[*reward];
        progress.rewards.clear();
        if (!find.item.empty()) {
            progress.inventory.insert(find.item);
            const auto& item = content.items.at(find.item);
            const int worn = static_cast<int>(std::count_if(progress.worn.begin(), progress.worn.end(),
                [&](const auto& other) { return content.items.at(other).slot == item.slot; }));
            if ((item.slot == "weapon" && std::any_of(run.loadout.weapons.begin(), run.loadout.weapons.end(),
                                                     [](const auto& slot) { return !slot; })) ||
                (item.slot != "weapon" && worn < (item.slot == "ring" ? 2 : 1))) equip(find.item);
        }
        progress.points += find.points;
        const int maximum = brood_max_health(run, catalogue);
        player.hp = std::min(maximum, player.hp + maximum * find.heals / 100);
        return true;
    }
    return false;
}

namespace {

using Effect = std::pair<const BroodEffect*, int>;

std::vector<Effect> effects(const Run& run, const Catalogue& catalogue, const std::string& weapon) {
    const auto& content = *catalogue.brood;
    const auto& progress = *run.brood;
    const auto player = run.world.entities.find(run.player_id);
    std::vector<Effect> result;
    if (player == run.world.entities.end()) return result;
    const auto character = content.characters.find(player->second.definition);
    const auto add = [&](const std::string& id) {
        const auto item = content.items.find(id);
        if (id == progress.omitted_item || item == content.items.end()) return;
        for (const auto& effect : item->second.effects) result.emplace_back(&effect, 1);
    };
    if (progress.rules >= 3) {
        for (const auto& skill : content.skill_order) {
            const auto level = progress.skills.find(skill);
            if (skill == "critical-hits") result.emplace_back(&content.skills.at(skill), 1);
            else if (level != progress.skills.end() && level->second > 0) result.emplace_back(&content.skills.at(skill), level->second);
        }
        if (character != content.characters.end()) result.emplace_back(&character->second.trait, 1);
        for (const auto& item : content.item_order) {
            if (item == weapon || std::find(progress.worn.begin(), progress.worn.end(), item) != progress.worn.end()) add(item);
        }
    } else {
        if (character != content.characters.end()) result.emplace_back(&character->second.trait, 1);
        result.emplace_back(&content.skills.at("critical-hits"), 1);
        for (const auto& entry : progress.skills) {
            if (entry.second > 0) result.emplace_back(&content.skills.at(entry.first), entry.second);
        }
        for (const auto& item : progress.worn) add(item);
        add(weapon);
    }
    return result;
}

std::string held_weapon(const Run& run) {
    const auto* weapon = active_weapon(run.loadout);
    return weapon ? weapon->definition : "";
}

int stacks(const Run& run, Id actor, const std::string& id) {
    const auto found = run.brood->statuses.find(actor);
    if (found == run.brood->statuses.end()) return 0;
    int count = 0;
    for (const auto& status : found->second) {
        if (status.status == id) count += status.count;
    }
    return count;
}

const BroodEnemy::Form* current_form(const Run& run, const BroodEnemy& enemy, Id actor, Id tick) {
    if (enemy.forms.empty()) return nullptr;
    const auto found = run.brood->spawned.find(actor);
    if (found == run.brood->spawned.end()) return nullptr;
    int cycle = 0;
    for (const auto& form : enemy.forms) cycle += form.ticks;
    if (cycle <= 0) return nullptr;
    auto time = (tick - found->second) % static_cast<Id>(cycle);
    for (const auto& form : enemy.forms) {
        if (time < static_cast<Id>(form.ticks)) return &form;
        time -= form.ticks;
    }
    return nullptr;
}

bool within(const Run& run, Id source, Id target, int reach) {
    if (!reach) return true;
    const auto a = run.world.entities.find(source), b = run.world.entities.find(target);
    return a != run.world.entities.end() && b != run.world.entities.end() &&
           tile_distance(a->second.position, b->second.position) <= tiles(reach);
}

int stats(const Run& run, const Catalogue& catalogue, Id actor, const std::string& stat,
          const std::string& weapon) {
    int value = 0;
    const auto& content = *catalogue.brood;
    const auto statuses = run.brood->statuses.find(actor);
    if (statuses != run.brood->statuses.end()) {
        for (const auto& status : statuses->second) {
            const auto& modifiers = content.statuses.at(status.status).stats;
            const auto found = modifiers.find(stat);
            if (found != modifiers.end()) value += status.count * found->second;
        }
    }
    for (const auto& [effect, level] : effects(run, catalogue, weapon)) {
        if (effect->when != "always") continue;
        const bool aimed = !effect->status.empty() || effect->within;
        if (aimed == (actor == run.player_id)) continue;
        if (!effect->status.empty() && stacks(run, actor, effect->status) < effect->at_least) continue;
        if (!within(run, run.player_id, actor, effect->within)) continue;
        for (const auto& op : effect->operations) {
            if (op.type == "change" && op.stat == stat) value += at(op.by, level);
        }
    }
    return value;
}

int armor(const Run& run, const Catalogue& catalogue, Id actor, Id tick, const std::string& weapon) {
    int base = 0;
    const auto found = run.world.entities.find(actor);
    if (found != run.world.entities.end()) {
        const auto enemy = catalogue.brood->enemies.find(found->second.definition);
        if (enemy != catalogue.brood->enemies.end()) {
            const auto* form = current_form(run, enemy->second, actor, tick);
            base = form == nullptr ? enemy->second.armor : form->armor;
        }
    }
    return base + stats(run, catalogue, actor, "armor", weapon);
}

Id effect_tag(const std::string& name, Id key) {
    for (const unsigned char character : name) key = (key ^ character) * 1099511628211ULL;
    return key;
}

bool fires(const Run& run, const BroodEffect& effect, int level, Id target, Id key, int bonus = 0) {
    if (!effect.status.empty() && stacks(run, target, effect.status) < effect.at_least) return false;
    if (!within(run, run.player_id, target, effect.within)) return false;
    const int chance = std::clamp(at(effect.chance, level) + bonus, 0, 100);
    return chance == 100 || static_cast<int>(roll_index(run.seed ^ run.brood->dice_salt, effect_tag(effect.name, key), 100)) < chance;
}

void damage(Run& run, Id tick, Id actor, Id target, int amount, const std::string& name, Id cause) {
    const auto victim = run.world.entities.find(target);
    if (victim == run.world.entities.end() || victim->second.hp <= 0 || amount <= 0) return;
    const int applied = std::min(victim->second.hp, amount);
    victim->second.hp -= applied;
    brood_log(run, tick, "damage", name, actor, target, applied, cause);
}

std::vector<Id> neighbours(const Run& run, Id target, int maximum, int reach) {
    const auto origin = run.world.entities.find(target);
    if (origin == run.world.entities.end()) return {};
    std::vector<std::pair<int, Id>> ranked;
    for (const auto& [id, enemy] : run.world.entities) {
        if (id == target || enemy.kind != ActorKind::enemy || enemy.hp <= 0) continue;
        const int distance = tile_distance(enemy.position, origin->second.position);
        if (!reach || distance <= tiles(reach)) ranked.emplace_back(distance, id);
    }
    std::sort(ranked.begin(), ranked.end());
    std::vector<Id> result;
    for (const auto& entry : ranked) {
        if (maximum <= 0) break;
        result.push_back(entry.second);
        --maximum;
    }
    return result;
}

struct AppliedStatus { bool again = false; Id event = 0; };

AppliedStatus apply_status(Run& run, const Catalogue& catalogue, Id tick, Id source, Id target,
                           const std::string& id, int amount, Id cause) {
    const auto entity = run.world.entities.find(target);
    if (entity == run.world.entities.end() || amount <= 0) return {};
    const auto& content = *catalogue.brood;
    const auto enemy = content.enemies.find(entity->second.definition);
    if (enemy != content.enemies.end()) {
        const auto* form = current_form(run, enemy->second, target, tick);
        const auto& immune = form == nullptr ? enemy->second.immune : form->immune;
        if (std::find(immune.begin(), immune.end(), id) != immune.end()) return {};
    }
    const auto& definition = content.statuses.at(id);
    auto& statuses = run.brood->statuses[target];
    const auto first = std::find_if(statuses.begin(), statuses.end(), [&](const auto& status) {
        return status.status == id;
    });
    const bool again = first != statuses.end();
    const int count = std::min(definition.limit, stacks(run, target, id) + amount);
    const Id event = brood_log(run, tick, "status", definition.name, source, target, count, cause);
    if (definition.together && again) {
        first->count = std::min(definition.limit, first->count + amount);
        first->until = tick + definition.lasts;
        first->event = event;
    } else {
        for (int added = 0; added < (definition.together ? 1 : std::min(amount, definition.limit)); ++added) {
            if (stacks(run, target, id) >= definition.limit) {
                statuses.erase(std::find_if(statuses.begin(), statuses.end(), [&](const auto& status) {
                    return status.status == id;
                }));
            }
            statuses.push_back({id, source, tick + definition.lasts,
                                definition.every ? tick + definition.every : 0,
                                definition.together ? std::min(amount, definition.limit) : 1, event});
        }
    }
    return {again, event};
}

void react_to_stack(Run& run, const Catalogue& catalogue, Id tick, Id target, const std::string& id,
                    const std::vector<Effect>& active, Id key, Id cause) {
    for (const auto& [effect, level] : active) {
        if (effect->when != "again" || effect->status != id || !fires(run, *effect, level, target, key)) continue;
        for (const auto& operation : effect->operations) {
            if (operation.type == "apply") {
                apply_status(run, catalogue, tick, run.player_id, target, operation.status, at(operation.count, level), cause);
            } else if (operation.type == "stackDamage") {
                const int amount = stacks(run, target, id) * at(operation.stack, level);
                damage(run, tick, run.player_id, target, (amount + 99) / 100, effect->name, cause);
            }
        }
    }
}

void resolve_operations(Run& run, const Catalogue& catalogue, Id tick, Id subject, int base,
                        const std::vector<Effect>& active, const BroodEffect& effect, int level, Id key, Id cause) {
    for (const auto& operation : effect.operations) {
        const int others = at(operation.others, level);
        const auto targets = others ? neighbours(run, subject, others, operation.within)
                                    : std::vector<Id>{subject};
        if (operation.type == "apply") {
            for (Id target : targets) {
                const auto actor = run.world.entities.find(target);
                if (actor == run.world.entities.end() ||
                    (run.brood->rules >= 3 && !effect.also_when_killed && actor->second.hp <= 0)) continue;
                const auto applied = apply_status(run, catalogue, tick, run.player_id, target,
                                                  operation.status, at(operation.count, level), cause);
                if (applied.again) react_to_stack(run, catalogue, tick, target, operation.status, active, key, applied.event);
            }
        } else if (operation.type == "gain") {
            apply_status(run, catalogue, tick, run.player_id, run.player_id, operation.status, at(operation.count, level), cause);
        } else if (operation.type == "strike") {
            const int amount = (at(operation.damage, level) + 2) / 3 + base * at(operation.percent, level) / 100;
            for (Id target : targets) {
                int effective = amount;
                if (run.brood->rules >= 3) {
                    const auto victim = run.world.entities.find(target);
                    if (victim != run.world.entities.end()) {
                        const auto enemy = catalogue.brood->enemies.find(victim->second.definition);
                        if (enemy != catalogue.brood->enemies.end()) {
                            const auto* form = current_form(run, enemy->second, target, tick);
                            effective = effective * (100 - (form ? form->grounded : enemy->second.grounded)) / 100;
                        }
                    }
                }
                damage(run, tick, run.player_id, target, effective, effect.name, cause);
            }
        } else if (operation.type == "heal") {
            const auto player = run.world.entities.find(run.player_id);
            if (player == run.world.entities.end() || player->second.hp <= 0) continue;
            const int requested = std::max(1, base * at(operation.health, level) / 100);
            const int healed = std::max(0, std::min(brood_max_health(run, catalogue) - player->second.hp, requested));
            if (run.brood->rules >= 3 && requested > healed) {
                brood_log(run, tick, "overheal", effect.name, run.player_id, run.player_id, requested - healed, cause);
            }
            if (healed > 0) {
                player->second.hp += healed;
                brood_log(run, tick, "heal", effect.name, run.player_id, run.player_id, healed, cause);
            }
        } else if (operation.type == "jump") {
            const auto closest = neighbours(run, subject, 1, 0);
            if (closest.empty()) continue;
            if (run.brood->rules >= 3) {
                run.brood->jumps.push_back({tick + 1, closest.front(), key, cause, effect.status,
                                            stacks(run, subject, effect.status)});
                continue;
            }
            const auto applied = apply_status(run, catalogue, tick, run.player_id, closest.front(),
                                              effect.status, stacks(run, subject, effect.status), cause);
            if (applied.again) react_to_stack(run, catalogue, tick, closest.front(), effect.status, active, key, applied.event);
        }
    }
}

} // namespace

int brood_max_health(const Run& run, const Catalogue& catalogue) {
    const auto player = run.world.entities.find(run.player_id);
    if (player == run.world.entities.end()) return 0;
    return std::max(1, catalogue.actors.at(player->second.definition).initial_hp +
                        stats(run, catalogue, run.player_id, "health", held_weapon(run)) / 5);
}

bool brood_stopped(const Run& run, const Catalogue& catalogue, Id actor) {
    if (!run.brood) return false;
    const auto found = run.brood->statuses.find(actor);
    if (found == run.brood->statuses.end()) return false;
    return std::any_of(found->second.begin(), found->second.end(), [&](const auto& affliction) {
        return catalogue.brood->statuses.at(affliction.status).stops;
    });
}

unsigned brood_cadence(const Run& run, const Catalogue& catalogue, Id actor,
                       unsigned base, bool movement, const std::string& weapon, Id tick) {
    if (!run.brood) return base;
    int speed = 100 + stats(run, catalogue, actor, movement ? "speed" : "attackSpeed", weapon);
    if (movement && run.brood->rules >= 3 && actor != run.player_id) {
        const auto found = run.world.entities.find(actor);
        if (found != run.world.entities.end()) {
            const auto enemy = catalogue.brood->enemies.find(found->second.definition);
            if (enemy != catalogue.brood->enemies.end()) {
                const auto* form = tick ? current_form(run, enemy->second, actor, tick) : nullptr;
                speed = speed * (form ? form->speed : enemy->second.speed) / 180;
            }
        }
    }
    if (movement && actor == run.player_id && run.player_attack_cooldown) {
        speed += stats(run, catalogue, actor, "attackMove", weapon);
    }
    return std::max(1u, base * 100 / static_cast<unsigned>(std::clamp(speed, 30, 250)));
}

void brood_tick(Run& run, const Catalogue& catalogue, Id tick) {
    auto& progress = *run.brood;
    const auto& content = *catalogue.brood;
    for (auto& [actor, statuses] : progress.statuses) {
        statuses.erase(std::remove_if(statuses.begin(), statuses.end(), [tick](const auto& status) {
            return status.until < tick;
        }), statuses.end());
        for (auto& status : statuses) {
            if (!status.next || status.next > tick) continue;
            const auto& definition = content.statuses.at(status.status);
            status.next = tick + definition.every;
            damage(run, tick, status.source, actor, definition.damage * status.count, definition.name, status.event);
        }
    }
    for (auto it = progress.jumps.begin(); it != progress.jumps.end();) {
        if (it->due > tick) { ++it; continue; }
        const auto jump = *it;
        it = progress.jumps.erase(it);
        const auto applied = apply_status(run, catalogue, tick, run.player_id, jump.target,
                                          jump.status, jump.count, jump.cause);
        if (applied.again) react_to_stack(run, catalogue, tick, jump.target, jump.status,
                                          effects(run, catalogue, held_weapon(run)), jump.key, applied.event);
    }
    for (auto& [id, actor] : run.world.entities) {
        const auto enemy = content.enemies.find(actor.definition);
        if (enemy == content.enemies.end()) continue;
        if (const auto* form = current_form(run, enemy->second, id, tick)) {
            actor.attack_damage = form->damage;
            actor.attack_cooldown = form->attack_cooldown;
            if (progress.rules >= 3) actor.attack_range = form->reach;
        }
    }
}

bool brood_prepare_hit(Run& run, const Catalogue& catalogue, Hit& hit, Id tick) {
    if (!run.brood) return false;
    const Id ordinal = ++run.brood->hits[{hit.source, hit.target}];
    const Id key = (hit.source * 0x9E3779B97F4A7C15ULL) ^ (hit.target << 32) ^ ordinal;
    run.brood->attack_key = key;
    const auto weapon = hit.source == run.player_id ? hit.definition : held_weapon(run);
    const auto active = effects(run, catalogue, weapon);
    bool critical = false;
    int crit_bonus = 0;
    if (hit.source == run.player_id) {
        if (run.brood->rules >= 3 && find_weapon(catalogue, hit.definition)) {
            const auto& content = *catalogue.brood;
            const auto roll = roll_index(run.seed ^ run.brood->dice_salt, key ^ 0x4845524f,
                                         content.hero_damage_max - content.hero_damage_min + 1);
            hit.base_damage = scaled_damage(content.hero_damage_min + static_cast<int>(roll));
        }
        for (const auto& [effect, level] : active) {
            for (const auto& op : effect->operations) {
                if (op.type == "critChance") crit_bonus += at(op.points, level);
            }
        }
        for (const auto& [effect, level] : active) {
            if (run.brood->rules >= 3 || effect->when != "hit") continue;
            for (const auto& op : effect->operations) {
                if (op.type == "critical" && fires(run, *effect, level, hit.target, key, crit_bonus)) {
                    hit.base_damage = hit.base_damage * at(op.critical, level) / 100;
                    critical = true;
                }
            }
        }
    } else if (const auto& source = run.world.entities.find(hit.source); source != run.world.entities.end()) {
        const auto enemy = catalogue.brood->enemies.find(source->second.definition);
        if (enemy != catalogue.brood->enemies.end()) {
            const auto* form = current_form(run, enemy->second, hit.source, tick);
            const int maximum = form ? form->damage_max : enemy->second.damage_max;
            if (maximum > hit.base_damage) {
                hit.base_damage += static_cast<int>(roll_index(run.seed ^ run.brood->dice_salt, key, maximum - hit.base_damage + 1));
            }
        }
    }
    hit.base_damage = std::max(0, hit.base_damage *
                               (100 + stats(run, catalogue, hit.source, "damage", weapon)) / 100);
    for (const auto& [effect, level] : active) {
        const bool outgoing = hit.source == run.player_id && effect->when == "hit";
        const bool incoming = hit.target == run.player_id && effect->when == "defend";
        if (!outgoing && !incoming) continue;
        for (const auto& op : effect->operations) {
            if (op.type == "critical" && run.brood->rules >= 3 && outgoing &&
                fires(run, *effect, level, hit.target, key, crit_bonus)) {
                hit.base_damage = hit.base_damage * at(op.critical, level) / 100;
                critical = true;
            } else if (op.type == "alterDamage" && fires(run, *effect, level, outgoing ? hit.target : hit.source, key)) {
                const int hero_armor = armor(run, catalogue, run.player_id, tick, weapon);
                hit.base_damage = hit.base_damage * (100 + at(op.percent, level)) / 100 +
                    (run.brood->rules >= 3 ? std::max(0, hero_armor) : hero_armor) * at(op.armor, level) / 100;
            }
        }
    }
    if (hit.base_damage > 0) {
        const int before = hit.base_damage;
        hit.base_damage = std::max(1, before - armor(run, catalogue, hit.target, tick, weapon));
        if (run.brood->rules >= 3 && before > hit.base_damage) {
            brood_log(run, tick, "mitigated", hit.definition, hit.source, hit.target, before - hit.base_damage);
        }
    }
    return critical;
}

void brood_after_hit(Run& run, const Catalogue& catalogue, const Hit& hit, Id tick, int applied,
                     bool critical, Id parent) {
    const bool outgoing = hit.source == run.player_id;
    const auto target = run.world.entities.find(hit.target);
    if (target == run.world.entities.end()) return;
    const Id cause = brood_log(run, tick, critical ? "critical" : "hit", hit.definition, hit.source, hit.target, applied, parent);
    if (!outgoing && hit.target != run.player_id) return;
    const auto active = effects(run, catalogue, outgoing ? hit.definition : held_weapon(run));
    const Id subject = outgoing ? hit.target : hit.source;
    if (run.brood->rules >= 3) {
        std::vector<Effect> pending;
        const auto collect = [&](const std::string& when, bool after_damage) {
            for (const auto& [effect, level] : active) {
                if (effect->when != when || (after_damage && target->second.hp <= 0 && !effect->also_when_killed)) continue;
                if (fires(run, *effect, level, subject, run.brood->attack_key)) pending.emplace_back(effect, level);
            }
        };
        collect(outgoing ? "hit" : "defend", false);
        if (outgoing && critical) collect("crit", true);
        const auto attacker = run.world.entities.find(subject);
        if (!outgoing && attacker != run.world.entities.end() && attacker->second.hp > 0) collect("struck", false);
        for (const auto& [effect, level] : pending) {
            resolve_operations(run, catalogue, tick, subject, applied, active, *effect, level, run.brood->attack_key, cause);
        }
        return;
    }
    for (const auto& [effect, level] : active) {
        if (!(outgoing ? effect->when == "hit" || (critical && effect->when == "crit")
                       : effect->when == "struck")) continue;
        if (outgoing && target->second.hp <= 0 && !effect->also_when_killed) continue;
        if (!fires(run, *effect, level, subject, run.brood->attack_key)) continue;
        resolve_operations(run, catalogue, tick, subject, applied, active, *effect, level, run.brood->attack_key, cause);
    }
}

void brood_defeated(Run& run, const Catalogue& catalogue, Id actor, Id tick) {
    auto& progress = *run.brood;
    const auto& content = *catalogue.brood;
    const auto& dead = run.world.entities.at(actor);
    const auto enemy = content.enemies.find(dead.definition);
    const auto last = progress.damage_causes.find(actor);
    const Id cause = brood_log(run, tick, "defeat", dead.definition, 0, actor, 0,
                               last == progress.damage_causes.end() ? 0 : last->second);
    if (enemy != content.enemies.end()) {
        progress.xp += enemy->second.experience;
        const int level = 1 + static_cast<int>(std::upper_bound(content.levels.begin(), content.levels.end(), progress.xp)
                                               - content.levels.begin());
        progress.points += level - progress.level;
        progress.level = level;
        const auto active = effects(run, catalogue, held_weapon(run));
        for (const auto& [effect, skill_level] : active) {
            if (effect->when != "death" || !fires(run, *effect, skill_level, actor, tick ^ actor)) continue;
            resolve_operations(run, catalogue, tick, actor, catalogue.actors.at(dead.definition).initial_hp,
                               active, *effect, skill_level, tick ^ actor, cause);
        }
    }
    progress.damage_causes.erase(actor);
    progress.windups.erase(actor);
    progress.statuses.erase(actor);
    progress.spawned.erase(actor);
}

} // namespace dcdc

namespace dcdc {

unsigned brood_windup_ticks(const Run& run, const Catalogue& catalogue, Id actor, Id tick) {
    if (!run.brood || !run.brood->windups_enabled) return 0;
    const auto found = run.world.entities.find(actor);
    if (found == run.world.entities.end()) return 0;
    const auto enemy = catalogue.brood->enemies.find(found->second.definition);
    if (enemy == catalogue.brood->enemies.end()) return 0;
    const auto* form = current_form(run, enemy->second, actor, tick);
    return form ? form->windup : enemy->second.windup;
}

namespace {

Json show_statuses(const Run& run, const BroodContent& content) {
    Json result = Json::array();
    for (const auto& [actor, statuses] : run.brood->statuses) {
        for (const auto& state : statuses) {
            const auto& definition = content.statuses.at(state.status);
            result.push_back({{"actor", actor}, {"name", definition.name}, {"color", definition.color},
                              {"count", state.count}});
        }
    }
    return result;
}

Json show_windups(const Run& run, Id tick) {
    Json result = Json::array();
    for (const auto& [actor, prep] : run.brood->windups) {
        result.push_back({{"actor", actor}, {"x", prep.from.x}, {"y", prep.from.y},
                          {"dx", prep.dx}, {"dy", prep.dy}, {"reach", prep.reach},
                          {"left", prep.due > tick ? prep.due - tick : 0}});
    }
    if (const auto& swing = run.brood->swing; swing) {
        result.push_back({{"actor", run.player_id}, {"x", swing->from.x}, {"y", swing->from.y},
            {"dx", swing->dx}, {"dy", swing->dy}, {"reach", 1}, {"left", swing->due > tick ? swing->due - tick : 0}});
    }
    return result;
}

Json show_strikes(const Run& run, Id tick) {
    Json result = Json::array();
    if (const auto& swing = run.brood->last_swing; swing && tick < swing->due + 8) {
        result.push_back({{"actor", run.player_id}, {"x", swing->from.x}, {"y", swing->from.y},
            {"dx", swing->dx}, {"dy", swing->dy}, {"left", swing->due + 8 - tick}});
    }
    return result;
}

Json show_forms(const Run& run, const BroodContent& content, Id tick) {
    Json result = Json::array();
    for (const auto& [actor, entity] : run.world.entities) {
        const auto enemy = content.enemies.find(entity.definition);
        if (enemy == content.enemies.end() || enemy->second.forms.empty()) continue;
        if (const auto* form = current_form(run, enemy->second, actor, tick)) {
            result.push_back({{"actor", actor}, {"name", form->name}, {"armor", form->armor},
                              {"immune", form->immune}});
        }
    }
    return result;
}

Json event_json(const BroodEvent& event, Id offset) {
    return {{"tick", event.tick - offset}, {"id", event.id}, {"cause", event.cause}, {"kind", event.kind}, {"detail", event.detail},
            {"actor", event.actor}, {"target", event.target}, {"value", event.value}, {"hp", event.player_hp}};
}

} // namespace

std::string brood_report(const Run& run, Phase phase, Id from) {
    const auto& progress = *run.brood;
    const auto player = run.world.entities.find(run.player_id);
    const int hp = player == run.world.entities.end() ? 0 : player->second.hp;
    Json journal = Json::array(), entities = Json::array();
    for (const auto& event : progress.events) {
        if (event.tick < from) continue;
        journal.push_back(event_json(event, from));
    }
    for (const auto& [id, actor] : run.world.entities) {
        entities.push_back(Json::array({id, actor.hp, actor.position.x, actor.position.y}));
    }
    const bool stopped = !progress.events.empty() && progress.events.back().kind == "stopped";
    Json report{{"hp", hp}, {"phase", stopped ? "Stopped" : phase == Phase::defeat ? "Defeat" :
                                       progress.cleared || phase == Phase::victory ? "Cleared" : "In progress"},
                {"dealt", progress.dealt}, {"taken", progress.taken}, {"entities", entities}, {"events", journal}};
    if (progress.rules >= 3) {
        report["healing"] = progress.healing;
        report["overheal"] = progress.wasted;
    }
    return report.dump();
}

std::string brood_frame(const Run& run, const Catalogue& catalogue, Id tick, Id from) {
    Json actors = Json::array(), shots = Json::array();
    for (const auto& [id, actor] : run.world.entities) {
        actors.push_back({{"id", id}, {"kind", actor.kind == ActorKind::player ? "player" : "enemy"},
                          {"definition", actor.definition}, {"x", actor.position.x}, {"y", actor.position.y},
                          {"hp", actor.hp}, {"boss", actor.boss}});
    }
    for (const auto& [id, p] : run.world.projectiles) {
        shots.push_back({{"id", id}, {"owner", p.owner}, {"x", p.position.x}, {"y", p.position.y},
                         {"dx", p.dx}, {"dy", p.dy}, {"telegraphTicks", p.telegraph_ticks},
                         {"lifetimeTicks", p.lifetime_ticks}});
    }
    return Json{{"tick", tick - from}, {"actors", actors}, {"shots", shots}, {"exit", run.floor_cleared},
                {"statuses", show_statuses(run, *catalogue.brood)}, {"windups", show_windups(run, tick)},
                {"strikes", show_strikes(run, tick)},
                {"forms", show_forms(run, *catalogue.brood, tick)}}.dump();
}

std::string brood_comparison_result(const std::string& original, const std::string& alternative,
                                    const std::string& omitted, Id branch, const Run* start,
                                    const std::vector<std::string>& original_frames,
                                    const std::vector<std::string>& replay_frames, const Run* other) {
    Json comparison{{"original", Json::parse(original)}, {"alternative", Json::parse(alternative)},
                    {"omitted", omitted}, {"branch", branch}, {"paired", other != nullptr}, {"same", original == alternative}};
    if (start) {
        Json a = Json::array(), b = Json::array();
        for (const auto& frame : original_frames) a.push_back(Json::parse(frame));
        for (const auto& frame : replay_frames) b.push_back(Json::parse(frame));
        comparison["scene"] = {{"player", start->player_id}, {"rows", start->world.floor.grid.rows},
                               {"original", a}, {"replay", b},
                               {"replayPlayer", other ? other->player_id : start->player_id},
                               {"replayRows", other ? other->world.floor.grid.rows : start->world.floor.grid.rows}};
    }
    return comparison.dump();
}

namespace {

void append_tools(Json& view, const BroodContent& content, const BroodTools& tools) {
    Json alternatives = Json::array(), builds = Json::array();
    if (tools.baseline) {
        for (const auto& item : tools.baseline->brood->worn) {
            alternatives.push_back({{"id", item}, {"name", content.items.count(item) ? content.items.at(item).name : item}});
        }
        for (const auto& slot : tools.baseline->loadout.weapons) {
            if (slot && content.items.count(slot->definition)) {
                alternatives.push_back({{"id", slot->definition}, {"name", content.items.at(slot->definition).name}});
            }
        }
        for (const auto& [id, level] : tools.baseline->brood->skills) {
            if (level > 0) alternatives.push_back({{"id", id}, {"name", content.skills.count(id) ? content.skills.at(id).name : id}});
        }
    }
    for (const auto& build : content.builds) {
        builds.push_back({{"id", "build:" + build.name}, {"name", build.name}});
    }
    view["canCompare"] = tools.baseline != nullptr;
    view["pinned"] = tools.pinned;
    view["alternatives"] = std::move(alternatives);
    view["builds"] = std::move(builds);
    view["comparison"] = tools.comparison.empty() ? Json(nullptr) : Json::parse(tools.comparison);
    view["studying"] = tools.studying;
    view["study"] = tools.study.empty() ? Json(nullptr) : Json::parse(tools.study);
    view["recording"] = tools.recording;
    view["notice"] = tools.notice;
    view["canSave"] = tools.can_save;
    view["opening"] = tools.opening;
    view["paused"] = tools.paused;
    view["stopped"] = tools.stopped;
    view["selected"] = tools.selected;
    view["history"] = Json::array();
    for (const auto& room : tools.history) {
        view["history"].push_back({{"floor", room.floor}, {"room", room.room}, {"name", room.name}});
    }
    view["catalogue"] = Json::array();
    for (const auto& [id, item] : content.items) {
        Json effects = Json::array();
        for (const auto& effect : item.effects) effects.push_back(effect.name);
        view["catalogue"].push_back({{"id", id}, {"name", item.name}, {"slot", item.slot},
                                      {"build", item.build}, {"effects", effects}});
    }
    view["skillCatalogue"] = Json::array();
    for (const auto& [id, item] : content.skills) {
        if (id != "critical-hits") view["skillCatalogue"].push_back({{"id", id}, {"name", item.name}});
    }
    view["characterCatalogue"] = Json::array();
    for (const auto& [id, item] : content.characters) {
        view["characterCatalogue"].push_back({{"id", id}, {"name", item.name}});
    }
}

} // namespace

std::string describe_brood_selection(const BroodContent& content, const std::string& arena,
                                     const BroodTools& tools) {
    Json encounters = Json::array(), characters = Json::object();
    for (const auto& [id, encounter] : content.encounters) {
        encounters.push_back({{"id", id}, {"name", encounter.name}});
    }
    for (const auto& [id, character] : content.characters) characters[id] = character.name;
    Json view{{"arena", arena}, {"encounters", encounters}, {"characters", characters}};
    append_tools(view, content, tools);
    return view.dump();
}

bool configure_brood_build(Run& run, const Catalogue& catalogue, const std::string& spec, bool opening) {
    const auto& content = *catalogue.brood;
    if (spec.size() > 4096) return false;
    try {
        const auto build = Json::parse(spec);
        auto& player = run.world.entities.at(run.player_id);
        const auto character = build.value("character", player.definition);
        const auto items = build.at("items").get<std::vector<std::string>>();
        const auto skills = build.at("skills").get<std::map<std::string, int>>();
        if (!content.characters.count(character) || items.size() > 8 || skills.size() > content.skills.size()) return false;
        std::set<std::string> unique;
        std::map<std::string, int> slots;
        for (const auto& id : items) {
            const auto& item = content.items.at(id);
            if (!unique.insert(id).second || ++slots[item.slot] > (item.slot == "ring" || item.slot == "weapon" ? 2 : 1)) return false;
        }
        for (const auto& [id, level] : skills) {
            if (!content.skills.count(id) || id == "critical-hits" || level < 1 || level > 3) return false;
        }
        player.definition = character;
        run.brood->skills = skills;
        run.brood->worn.clear();
        run.brood->inventory = std::move(unique);
        run.loadout.weapons = {};
        run.loadout.active_slot = 0;
        std::size_t at = 0;
        for (const auto& id : items) {
            if (content.items.at(id).slot == "weapon") run.loadout.weapons[at++] = Item{run.next_item_id++, id, {}, {}};
            else run.brood->worn.push_back(id);
        }
        const int max_hp = brood_max_health(run, catalogue);
        player.hp = opening ? max_hp : std::min(player.hp, max_hp);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

bool prepare_brood_build(Run& run, const Catalogue& catalogue, const std::string& name) {
    auto& progress = *run.brood;
    const auto& content = *catalogue.brood;
    auto& player = run.world.entities.at(run.player_id);
    const auto build = std::find_if(content.builds.begin(), content.builds.end(), [&](const auto& candidate) {
        return name.empty() ? candidate.character == player.definition : candidate.name == name;
    });
    if (build == content.builds.end()) return false;
    player.definition = build->character;
    progress.skills = build->skills;
    progress.worn.clear();
    progress.inventory.clear();
    run.loadout.weapons = {};
    std::size_t weapon_slot = 0;
    for (const auto& item : build->items) {
        progress.inventory.insert(item);
        if (content.items.at(item).slot != "weapon") progress.worn.push_back(item);
        else if (weapon_slot < run.loadout.weapons.size()) {
            run.loadout.weapons[weapon_slot++] = Item{run.next_item_id++, item, {}, {}};
        }
    }
    if (name.empty()) player.hp = brood_max_health(run, catalogue);
    else player.hp = std::min(player.hp, brood_max_health(run, catalogue));
    return true;
}

std::string brood_stat_sheet(const Run& run, const Catalogue& catalogue, Id tick) {
    const auto weapon = held_weapon(run);
    const auto* weapon_definition = find_weapon(catalogue, weapon);
    const auto active = effects(run, catalogue, weapon);
    int critical = 0;
    for (const auto& [effect, level] : active) {
        for (const auto& operation : effect->operations) {
            if (operation.type == "critical") critical += at(effect->chance, level);
            if (operation.type == "critChance") critical += at(operation.points, level);
        }
    }
    return Json{{"armor", armor(run, catalogue, run.player_id, tick, weapon)},
               {"power", 100 + stats(run, catalogue, run.player_id, "damage", weapon)},
               {"move", brood_cadence(run, catalogue, run.player_id, 6, true, weapon)},
               {"critical", std::clamp(critical, 0, 100)}, {"reach", weapon_definition ? weapon_definition->range : 0},
               {"attack", weapon_definition ? brood_cadence(run, catalogue, run.player_id,
                   weapon_definition->cooldown_ticks, false, weapon) : 0}, {"maxHp", brood_max_health(run, catalogue)}}.dump();
}

std::string describe_brood(const Run& run, const Catalogue& catalogue, const BroodTools& tools) {
    const auto& progress = *run.brood;
    const auto& content = *catalogue.brood;
    const auto& room = progress.rooms.at(progress.room);
    Json inventory = Json::array(), skills = Json::array(), rewards = Json::array(),
         events = Json::array();
    for (const auto& id : progress.inventory) {
        const auto& item = content.items.at(id);
        const auto weapon = std::any_of(run.loadout.weapons.begin(), run.loadout.weapons.end(),
            [&](const auto& slot) { return slot && slot->definition == id; });
        const auto worn = std::find(progress.worn.begin(), progress.worn.end(), id) != progress.worn.end();
        inventory.push_back({{"id", id}, {"name", item.name}, {"slot", item.slot}, {"worn", weapon || worn}});
    }
    for (const auto& [id, effect] : content.skills) {
        if (id == "critical-hits") continue;
        const auto found = progress.skills.find(id);
        skills.push_back({{"id", id}, {"name", effect.name}, {"level", found == progress.skills.end() ? 0 : found->second}});
    }
    for (const auto i : progress.rewards) {
        const auto& find = content.finds.at(i);
        const std::string name = !find.item.empty() ? content.items.at(find.item).name :
            find.points > 0 ? "+" + std::to_string(find.points) + " skill points" :
                              "Heal " + std::to_string(find.heals) + "%";
        rewards.push_back({{"id", std::to_string(i)}, {"name", name}});
    }
    for (std::size_t i = progress.events.size() > 24 ? progress.events.size() - 24 : 0;
         i < progress.events.size(); ++i) events.push_back(event_json(progress.events[i], 0));
    Json map = Json::array();
    for (std::size_t i = 0; i < progress.rooms.size(); ++i) {
        const auto& entry = progress.rooms[i];
        const auto tile = centre(entry);
        Json to = Json::array();
        for (const auto& [next, _] : entry.links) to.push_back(next);
        map.push_back({{"x", tile.x}, {"y", tile.y}, {"known", progress.visited.count(i) > 0},
                       {"clear", progress.completed.count(i) > 0}, {"treasure", entry.treasure},
                       {"to", to}});
    }
    const auto reward_at = centre(room);
    const auto hero = run.world.entities.find(run.player_id);
    const bool near_reward = progress.rules < 3 || (hero != run.world.entities.end() &&
        tile_distance(hero->second.position, reward_at) <= 1);
    Json portal;
    if (progress.active && !progress.cleared && !room.encounter.empty()) {
        const auto open = content.encounters.at(room.encounter).portal_ticks;
        if (open > 0 && tools.tick - progress.entered < static_cast<Id>(open)) {
            portal = {{"x", room.left + room.size - 3}, {"y", room.top + 2}};
        }
    }
    Json view{
        {"portal", portal}, {"map", map}, {"rewardNear", near_reward}, {"rewardX", reward_at.x}, {"rewardY", reward_at.y},
        {"sheet", Json::parse(brood_stat_sheet(run, catalogue, tools.tick))},
        {"preview", tools.preview.empty() || !progress.cleared ? Json(nullptr) : Json::parse(tools.preview)},
        {"floor", content.floors.at(run.floor_id - 1).name}, {"room", progress.room + 1},
        {"rooms", progress.rooms.size()}, {"encounter", room.treasure ? "Treasure room" :
            room.encounter.empty() ? "Entrance" : content.encounters.at(room.encounter).name},
        {"safe", progress.cleared}, {"xp", progress.xp}, {"level", progress.level},
        {"points", progress.points}, {"maxHp", brood_max_health(run, catalogue)},
        {"inventory", inventory}, {"skills", skills}, {"rewards", rewards}, {"events", events},
        {"statuses", show_statuses(run, content)}, {"windups", show_windups(run, tools.tick)},
        {"strikes", show_strikes(run, tools.tick)},
        {"forms", show_forms(run, content, tools.tick)}
    };
    append_tools(view, content, tools);
    return view.dump();
}

} // namespace dcdc
