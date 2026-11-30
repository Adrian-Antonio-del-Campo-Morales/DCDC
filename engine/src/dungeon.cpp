#include "dungeon.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace dcdc {
namespace {

// Stock actors the generator places; the catalogue owns their stats and behavior.
constexpr char kRegularEnemy[] = "sentinel";
constexpr char kArcherEnemy[] = "archer";
// The one travelling-shot enemy. It appears in ordinary generated expedition play from the
// third floor, so the default two-floor route and its sentinel-only roster are unchanged.
constexpr char kSlingerEnemy[] = "slinger";
constexpr char kBossEnemy[] = "warden";

// Regular spawns keep the sentinel on difficulties 1 and 2, so a default two-floor
// expedition is unchanged; from difficulty 3 index 2 is the slinger and every odd index the
// direct-strike archer. Both ranged paths stay reachable in the same generated floors.
const char* regular_enemy(unsigned difficulty, unsigned index) {
    if (difficulty < 3) return kRegularEnemy;
    if (index == 2) return kSlingerEnemy;
    return index % 2 == 1 ? kArcherEnemy : kRegularEnemy;
}

bool has_regular_archer(const Floor& floor) {
    for (const Spawn& spawn : floor.spawns) {
        if (!spawn.boss && spawn.definition == kArcherEnemy) return true;
    }
    return false;
}

bool has_regular_slinger(const Floor& floor) {
    for (const Spawn& spawn : floor.spawns) {
        if (!spawn.boss && spawn.definition == kSlingerEnemy) return true;
    }
    return false;
}

// Postcondition of the roster rule: from difficulty 3 an accepted floor carries at least one
// regular archer, generated or fallback. Converting an already placed spawn keeps every tile,
// the RNG stream and the boss untouched, so floors that already placed an archer keep the exact
// layout they had and floors 1-2 are untouched.
void guarantee_regular_archer(Floor& floor, unsigned difficulty) {
    if (difficulty < 3 || has_regular_archer(floor)) return;
    for (Spawn& spawn : floor.spawns) {
        if (spawn.boss) continue;
        spawn.definition = kArcherEnemy;
        return;
    }
}

// The same postcondition for the travelling shot: when a generated floor placed too few
// regulars to reach index 2, convert a non-archer regular in place. Every tile and RNG draw
// stays fixed, and the archer guarantee above still leaves its own spawn untouched.
void guarantee_regular_slinger(Floor& floor, unsigned difficulty) {
    if (difficulty < 3 || has_regular_slinger(floor)) return;
    for (Spawn& spawn : floor.spawns) {
        if (spawn.boss || spawn.definition == kArcherEnemy) continue;
        spawn.definition = kSlingerEnemy;
        return;
    }
}

// Tile kinds are only needed while a layout is being built; Floor keeps just solidity.
enum class TileKind : unsigned char { wall = 0, room = 1, corridor = 2 };

struct Room {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    Tile center() const { return Tile{x + width / 2, y + height / 2}; }
    int right() const { return x + width - 1; }
    int bottom() const { return y + height - 1; }
};

bool rooms_touch(const Room& a, const Room& b) {
    // Require at least one solid column or row between two rooms.
    return !(a.right() + 1 < b.x || b.right() + 1 < a.x || a.bottom() + 1 < b.y || b.bottom() + 1 < a.y);
}

bool contains_tile(const std::vector<Tile>& tiles, Tile tile) {
    for (const Tile& candidate : tiles) {
        if (same_tile(candidate, tile)) return true;
    }
    return false;
}

// Fixed seed mixing so an attempt seed depends only on seed, difficulty and attempt index.
std::uint64_t splitmix64(std::uint64_t value) {
    value += 0x9E3779B97F4A7C15ULL;
    std::uint64_t mixed = value;
    mixed = (mixed ^ (mixed >> 30)) * 0xBF58476D1CE4E5B9ULL;
    mixed = (mixed ^ (mixed >> 27)) * 0x94D049BB133111EBULL;
    return mixed ^ (mixed >> 31);
}

std::uint64_t attempt_seed(std::uint64_t seed, unsigned difficulty, unsigned attempt) {
    const std::uint64_t salted = seed ^ (static_cast<std::uint64_t>(difficulty) * 0x9E3779B97F4A7C15ULL);
    return splitmix64(salted) ^ splitmix64(static_cast<std::uint64_t>(attempt) + 0x51ED270BULL);
}

struct Grid {
    Grid(int grid_width, int grid_height)
        : width(grid_width),
          height(grid_height),
          rows(static_cast<std::size_t>(grid_height), std::string(static_cast<std::size_t>(grid_width), '#')),
          kinds(static_cast<std::size_t>(grid_height),
                std::vector<TileKind>(static_cast<std::size_t>(grid_width), TileKind::wall)) {}

    bool inside(Tile tile) const {
        return tile.x >= 0 && tile.y >= 0 && tile.x < width && tile.y < height;
    }
    char& at(Tile tile) { return rows[static_cast<std::size_t>(tile.y)][static_cast<std::size_t>(tile.x)]; }
    TileKind& kind(Tile tile) { return kinds[static_cast<std::size_t>(tile.y)][static_cast<std::size_t>(tile.x)]; }

    int width;
    int height;
    std::vector<std::string> rows;
    std::vector<std::vector<TileKind>> kinds;
};

std::vector<Room> place_rooms(std::mt19937_64& rng, int width, int height, unsigned target) {
    std::vector<Room> rooms;
    std::uniform_int_distribution<int> width_distribution(5, 9);
    std::uniform_int_distribution<int> height_distribution(4, 7);

    for (int trial = 0; trial < 80 && rooms.size() < target; ++trial) {
        Room candidate;
        candidate.width = width_distribution(rng);
        candidate.height = height_distribution(rng);
        if (candidate.width + 2 >= width || candidate.height + 2 >= height) continue;

        std::uniform_int_distribution<int> x_distribution(1, width - candidate.width - 1);
        std::uniform_int_distribution<int> y_distribution(1, height - candidate.height - 1);
        candidate.x = x_distribution(rng);
        candidate.y = y_distribution(rng);

        bool conflicts = false;
        for (const Room& room : rooms) {
            if (rooms_touch(candidate, room)) {
                conflicts = true;
                break;
            }
        }
        if (!conflicts) rooms.push_back(candidate);
    }
    return rooms;
}

void carve_room(Grid& grid, const Room& room) {
    for (int y = room.y; y <= room.bottom(); ++y) {
        for (int x = room.x; x <= room.right(); ++x) {
            const Tile tile{x, y};
            grid.at(tile) = '.';
            grid.kind(tile) = TileKind::room;
        }
    }
}

void carve_corridor(Grid& grid, Tile from, Tile to, bool horizontal_first) {
    auto carve = [&grid](Tile tile) {
        if (grid.at(tile) != '#') return;
        grid.at(tile) = '.';
        grid.kind(tile) = TileKind::corridor;
    };

    if (horizontal_first) {
        for (int x = std::min(from.x, to.x); x <= std::max(from.x, to.x); ++x) carve(Tile{x, from.y});
        for (int y = std::min(from.y, to.y); y <= std::max(from.y, to.y); ++y) carve(Tile{to.x, y});
    } else {
        for (int y = std::min(from.y, to.y); y <= std::max(from.y, to.y); ++y) carve(Tile{from.x, y});
        for (int x = std::min(from.x, to.x); x <= std::max(from.x, to.x); ++x) carve(Tile{x, to.y});
    }
}

// Connect every room to the nearest already connected room, then add redundant links to each
// room's two nearest neighbours so a single blocked corridor rarely cuts a room off. Retries
// stay possible (obstacles can still seal a narrow approach) but they are not the norm.
void connect_rooms(Grid& grid, const std::vector<Room>& rooms, std::mt19937_64& rng) {
    const std::size_t count = rooms.size();
    if (count < 2) return;

    std::vector<bool> linked(count, false);
    linked[0] = true;
    std::size_t remaining = count - 1;
    while (remaining > 0) {
        std::size_t from = 0;
        std::size_t to = 0;
        int best = 0;
        bool found = false;
        for (std::size_t linked_index = 0; linked_index < count; ++linked_index) {
            if (!linked[linked_index]) continue;
            const Tile a = rooms[linked_index].center();
            for (std::size_t other = 0; other < count; ++other) {
                if (linked[other]) continue;
                const Tile b = rooms[other].center();
                const int distance = tile_distance(a, b);
                if (!found || distance < best) {
                    found = true;
                    best = distance;
                    from = linked_index;
                    to = other;
                }
            }
        }
        if (!found) break;
        carve_corridor(grid, rooms[from].center(), rooms[to].center(), (rng() % 2) == 0);
        linked[to] = true;
        --remaining;
    }

    std::vector<std::pair<std::size_t, std::size_t>> links;
    auto add_link = [&links](std::size_t a, std::size_t b) {
        if (a == b) return;
        const std::pair<std::size_t, std::size_t> link = a < b ? std::make_pair(a, b) : std::make_pair(b, a);
        for (const auto& existing : links) {
            if (existing == link) return;
        }
        links.push_back(link);
    };

    for (std::size_t index = 0; index < count; ++index) {
        std::vector<std::size_t> neighbours;
        neighbours.reserve(count - 1);
        for (std::size_t other = 0; other < count; ++other) {
            if (other != index) neighbours.push_back(other);
        }
        const Tile origin = rooms[index].center();
        std::sort(neighbours.begin(), neighbours.end(), [&rooms, origin](std::size_t a, std::size_t b) {
            const Tile centre_a = rooms[a].center();
            const Tile centre_b = rooms[b].center();
            const int distance_a = tile_distance(centre_a, origin);
            const int distance_b = tile_distance(centre_b, origin);
            if (distance_a != distance_b) return distance_a < distance_b;
            return a < b;
        });
        if (!neighbours.empty()) add_link(index, neighbours[0]);
        if (neighbours.size() > 1) add_link(index, neighbours[1]);
    }

    for (const auto& link : links) {
        carve_corridor(grid, rooms[link.first].center(), rooms[link.second].center(), (rng() % 2) == 0);
    }
}

// Obstacles avoid room centres, the entry and the boss so every mandatory tile stays open;
// corridors keep a much lower density because a single blocked tile can cut a route.
void place_obstacles(Grid& grid, const std::vector<Tile>& reserved, unsigned room_permille,
                     unsigned corridor_permille, std::mt19937_64& rng) {
    for (int y = 0; y < grid.height; ++y) {
        for (int x = 0; x < grid.width; ++x) {
            const Tile tile{x, y};
            if (grid.at(tile) != '.') continue;
            if (contains_tile(reserved, tile)) continue;
            const unsigned permille = grid.kind(tile) == TileKind::corridor ? corridor_permille : room_permille;
            if ((rng() % 1000) < permille) grid.at(tile) = '#';
        }
    }
}

// Spawns stand beside room centres, never on a mandatory tile, entry, boss or corridor tile,
// so a stationary enemy cannot seal a required route.
std::vector<Spawn> place_spawns(Grid& grid, const std::vector<Room>& rooms,
                                const std::vector<Tile>& reserved, unsigned target,
                                unsigned difficulty, std::mt19937_64& rng) {
    std::vector<Spawn> spawns;
    std::vector<Tile> used;
    std::uniform_int_distribution<std::size_t> room_pick(0, rooms.size() - 1);
    std::uniform_int_distribution<int> side_pick(0, 3);

    for (unsigned index = 0; index < target; ++index) {
        for (int trial = 0; trial < 40; ++trial) {
            const Room& room = rooms[room_pick(rng)];
            const Tile center = room.center();
            Tile candidate = center;
            switch (side_pick(rng)) {
            case 0:
                candidate.x += 1;
                break;
            case 1:
                candidate.x -= 1;
                break;
            case 2:
                candidate.y += 1;
                break;
            default:
                candidate.y -= 1;
                break;
            }
            if (!grid.inside(candidate)) continue;
            if (grid.at(candidate) != '.') continue;
            if (grid.kind(candidate) != TileKind::room) continue;
            if (contains_tile(reserved, candidate) || contains_tile(used, candidate)) continue;
            spawns.push_back(Spawn{regular_enemy(difficulty, index), candidate});
            used.push_back(candidate);
            break;
        }
    }
    return spawns;
}

std::optional<Floor> build_generated_floor(std::uint64_t seed, unsigned difficulty) {
    std::mt19937_64 rng(seed);
    const unsigned cap = std::min(difficulty, 8u);
    const int width = 41 + 2 * static_cast<int>(cap % 4);
    const int height = 27 + 2 * static_cast<int>(cap % 3);
    const unsigned target_rooms = 5 + cap;
    const unsigned room_permille = 30 + 8 * cap;
    const unsigned corridor_permille = 5 + 2 * cap;
    const unsigned target_spawns = 2 + cap;

    const std::vector<Room> rooms = place_rooms(rng, width, height, target_rooms);
    if (rooms.size() < 3) return std::nullopt;

    Grid grid(width, height);
    for (const Room& room : rooms) carve_room(grid, room);
    connect_rooms(grid, rooms, rng);

    const Tile entry = rooms.front().center();
    std::size_t boss_index = 0;
    int farthest = -1;
    for (std::size_t index = 1; index < rooms.size(); ++index) {
        const Tile center = rooms[index].center();
        const int distance = tile_distance(center, entry);
        if (distance > farthest) {
            farthest = distance;
            boss_index = index;
        }
    }
    if (boss_index == 0) return std::nullopt;
    const Tile boss = rooms[boss_index].center();

    // The mandatory tiles are exactly the entry, the boss and every room centre, so the same
    // list reserves them from obstacles and from spawns.
    Floor floor;
    floor.entry = entry;
    floor.boss = boss;
    for (const Room& room : rooms) floor.mandatory.push_back(room.center());

    place_obstacles(grid, floor.mandatory, room_permille, corridor_permille, rng);
    floor.grid.rows = grid.rows;
    floor.spawns = place_spawns(grid, rooms, floor.mandatory, target_spawns, difficulty, rng);
    if (floor.spawns.empty()) return std::nullopt;

    // One boss per floor, placed beside the boss room centre so that centre stays free.
    const Tile boss_neighbours[4] = {Tile{boss.x + 1, boss.y}, Tile{boss.x - 1, boss.y},
                                     Tile{boss.x, boss.y + 1}, Tile{boss.x, boss.y - 1}};
    std::vector<Tile> occupied;
    occupied.reserve(floor.spawns.size());
    for (const Spawn& spawn : floor.spawns) occupied.push_back(spawn.tile);

    std::optional<Tile> boss_tile;
    for (const Tile& candidate : boss_neighbours) {
        if (!grid.inside(candidate) || grid.at(candidate) != '.') continue;
        if (contains_tile(floor.mandatory, candidate) || contains_tile(occupied, candidate)) continue;
        boss_tile = candidate;
        break;
    }
    if (!boss_tile) return std::nullopt;
    floor.spawns.push_back(Spawn{kBossEnemy, *boss_tile, true});
    guarantee_regular_archer(floor, difficulty);
    guarantee_regular_slinger(floor, difficulty);
    return floor;
}

// Simple connected layout used when every attempt fails: one open interior, so it is valid
// by construction. Deterministic from the derived seed.
Floor build_fallback_floor(std::uint64_t seed, unsigned difficulty) {
    std::mt19937_64 rng(seed);
    const int width = 19 + 2 * static_cast<int>(std::min(difficulty, 3u));
    const int height = 13;

    Grid grid(width, height);
    for (int y = 1; y < height - 1; ++y) {
        for (int x = 1; x < width - 1; ++x) {
            const Tile tile{x, y};
            grid.at(tile) = '.';
            grid.kind(tile) = TileKind::room;
        }
    }

    Floor floor;
    floor.grid.rows = grid.rows;
    floor.entry = Tile{1, 1};
    floor.boss = Tile{width / 2, height / 2};
    floor.mandatory.push_back(floor.entry);
    floor.mandatory.push_back(floor.boss);

    // The boss stands beside its centre, which stays free as the exit tile.
    floor.spawns.push_back(Spawn{kBossEnemy, Tile{width / 2 + 1, height / 2}, true});

    // Normal spawns stay clear of the mandatory tiles and of their neighbours, so the open
    // interior always keeps an unoccupied approach to the entry and the boss centre.
    auto next_to_goal = [&floor](Tile tile) {
        for (const Tile& goal : floor.mandatory) {
            if (tile_distance(goal, tile) <= 1) return true;
        }
        return false;
    };

    std::vector<Tile> candidates;
    for (int y = 1; y < height - 1; ++y) {
        for (int x = 1; x < width - 1; ++x) {
            const Tile tile{x, y};
            if (next_to_goal(tile)) continue;
            candidates.push_back(tile);
        }
    }
    std::shuffle(candidates.begin(), candidates.end(), rng);
    const unsigned count = 1 + std::min(difficulty, 4u);
    for (unsigned index = 0; index < count && index < candidates.size(); ++index) {
        floor.spawns.push_back(Spawn{regular_enemy(difficulty, index), candidates[index]});
    }

    // The same roster postcondition as a generated layout. The open interior keeps a candidate
    // archer and slinger valid, so the defensive loop below drops a sentinel before either.
    guarantee_regular_archer(floor, difficulty);
    guarantee_regular_slinger(floor, difficulty);
    // Defensive: the alternative must satisfy the same acceptance rule as generated layouts.
    // The boss spawn is kept; normal spawns are dropped until the layout validates.
    while (floor.spawns.size() > 1 && !(spawns_are_valid(floor) && is_playable(floor))) {
        std::size_t drop = floor.spawns.size() - 1;
        if (has_regular_archer(floor)) {
            for (std::size_t index = 1; index + 1 < floor.spawns.size(); ++index) {
                if (floor.spawns[index].definition != kArcherEnemy) {
                    drop = index;
                    break;
                }
            }
        }
        floor.spawns.erase(floor.spawns.begin() + static_cast<std::ptrdiff_t>(drop));
    }
    return floor;
}

} // namespace

bool is_solid(const FloorView& grid, Tile tile) {
    if (tile.y < 0 || static_cast<std::size_t>(tile.y) >= grid.rows.size()) return true;
    const std::string& row = grid.rows[static_cast<std::size_t>(tile.y)];
    if (tile.x < 0 || static_cast<std::size_t>(tile.x) >= row.size()) return true;
    return row[static_cast<std::size_t>(tile.x)] == '#';
}

Floor make_fixture_floor() {
    // Exact geometry from contracts/first-slice.json. Coordinates start at the top-left tile.
    Floor floor;
    floor.grid.rows = {"#####", "#...#", "#.#.#", "#...#", "#####"};
    floor.entry = Tile{1, 1};
    floor.boss = Tile{3, 3};
    floor.spawns.push_back(Spawn{"sentinel", Tile{3, 1}});
    floor.mandatory.push_back(floor.entry);
    floor.mandatory.push_back(floor.boss);
    return floor;
}

bool spawns_are_valid(const Floor& floor) {
    std::vector<Tile> used;
    for (const Spawn& spawn : floor.spawns) {
        if (spawn.definition.empty()) return false;
        if (is_solid(floor.grid, spawn.tile)) return false;
        if (same_tile(spawn.tile, floor.entry)) return false;
        if (same_tile(spawn.tile, floor.boss)) return false;
        if (contains_tile(floor.mandatory, spawn.tile)) return false;
        if (contains_tile(used, spawn.tile)) return false;
        used.push_back(spawn.tile);
    }
    return true;
}

bool is_playable(const Floor& floor) {
    const std::vector<std::string>& rows = floor.grid.rows;
    if (rows.empty() || rows.front().empty()) return false;
    const std::size_t width = rows.front().size();
    for (const std::string& row : rows) {
        if (row.size() != width) return false;
    }
    if (is_solid(floor.grid, floor.entry) || is_solid(floor.grid, floor.boss)) return false;

    // Every spawn is an obstacle for this check; a spawn on the entry leaves nothing to stand on.
    auto blocked = [&floor](Tile tile) {
        for (const Spawn& spawn : floor.spawns) {
            if (same_tile(spawn.tile, tile)) return true;
        }
        return false;
    };
    if (blocked(floor.entry)) return false;

    std::vector<char> reached(rows.size() * width, 0);
    std::vector<Tile> pending;
    auto index_of = [width](Tile tile) {
        return static_cast<std::size_t>(tile.y) * width + static_cast<std::size_t>(tile.x);
    };
    auto mark = [&](Tile tile) {
        if (is_solid(floor.grid, tile)) return;
        if (blocked(tile)) return;
        char& cell = reached[index_of(tile)];
        if (cell != 0) return;
        cell = 1;
        pending.push_back(tile);
    };

    mark(floor.entry);
    while (!pending.empty()) {
        const Tile current = pending.back();
        pending.pop_back();
        mark(Tile{current.x + 1, current.y});
        mark(Tile{current.x - 1, current.y});
        mark(Tile{current.x, current.y + 1});
        mark(Tile{current.x, current.y - 1});
    }

    auto reachable = [&](Tile tile) {
        if (is_solid(floor.grid, tile)) return false;
        return reached[index_of(tile)] != 0;
    };
    for (const Tile& tile : floor.mandatory) {
        if (!reachable(tile)) return false;
    }
    return reachable(floor.boss);
}

FloorGeneration generate_floor_with_report(std::uint64_t seed, unsigned difficulty,
                                           unsigned max_attempts) {
    for (unsigned attempt = 0; attempt < max_attempts; ++attempt) {
        const std::optional<Floor> candidate = build_generated_floor(attempt_seed(seed, difficulty, attempt), difficulty);
        if (candidate.has_value() && spawns_are_valid(*candidate) && is_playable(*candidate)) {
            return FloorGeneration{*candidate, attempt + 1, FloorSource::generated};
        }
    }
    Floor fallback = build_fallback_floor(attempt_seed(seed, difficulty, max_attempts), difficulty);
    return FloorGeneration{std::move(fallback), max_attempts, FloorSource::fallback};
}

Floor generate_floor(std::uint64_t seed, unsigned difficulty) {
    return generate_floor_with_report(seed, difficulty, kFloorAttempts).floor;
}

} // namespace dcdc
