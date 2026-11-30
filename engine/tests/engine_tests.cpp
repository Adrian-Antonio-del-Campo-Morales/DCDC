// Native verification for the first playable slice: catalogue loading, character selection,
// fixed-step movement, collision, detached views, and replay determinism.

#include "combat.hpp"
#include "content.hpp"
#include "effects.hpp"
#include "enemies.hpp"
#include "dungeon.hpp"
#include "metaprogression.hpp"
#include "movement.hpp"
#include "projectiles.hpp"
#include "run.hpp"
#include "simulation.hpp"
#include "test_arena.hpp"
#include "test_navigation.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h> // ::rmdir
#endif

#ifndef DCDC_DATA_DIR
#define DCDC_DATA_DIR "data"
#endif

namespace {

int g_failures = 0;
std::string g_content_directory = DCDC_DATA_DIR;
// Scratch profile for the permanent-progression checks; created in the build directory.
const char* const kProfilePath = "dcdc_engine_profile.sqlite";

void check(bool condition, const std::string& expression, int line) {
    if (condition) return;
    std::cerr << "engine_tests.cpp:" << line << ": check failed: " << expression << "\n";
    ++g_failures;
}

template <typename Actual, typename Expected>
void check_equal(const Actual& actual, const Expected& expected, const std::string& expression, int line) {
    if (actual == expected) return;
    std::cerr << "engine_tests.cpp:" << line << ": check failed: " << expression << "\n"
              << "  actual:   " << actual << "\n"
              << "  expected: " << expected << "\n";
    ++g_failures;
}

#define CHECK(condition) check((condition), #condition, __LINE__)
#define CHECK_EQ(actual, expected) check_equal((actual), (expected), #actual, __LINE__)

std::unique_ptr<dcdc::Simulation> new_simulation(std::uint64_t seed = 1) {
    dcdc::SimulationConfig config;
    config.content_directory = g_content_directory;
    config.seed = seed;
    return dcdc::make_simulation(config);
}

const dcdc::ActorView* find_actor(const dcdc::GameView& view, dcdc::Id id) {
    for (const dcdc::ActorView& actor : view.entities) {
        if (actor.id == id) return &actor;
    }
    return nullptr;
}

void advance(dcdc::Simulation& simulation, int ticks,
             const std::vector<dcdc::Command>& first_batch = std::vector<dcdc::Command>()) {
    for (int index = 0; index < ticks; ++index) {
        simulation.step(index == 0 ? first_batch : std::vector<dcdc::Command>());
    }
}

std::string canonical(const dcdc::GameView& view) {
    std::ostringstream out;
    out << "phase=" << (view.phase == dcdc::Phase::selection ? "selection" : "running") << " tick=" << view.tick
        << " run=" << (view.run_id ? std::to_string(*view.run_id) : std::string("null"))
        << " floor=" << (view.floor_id ? std::to_string(*view.floor_id) : std::string("null"))
        << " player=" << (view.player_id ? std::to_string(*view.player_id) : std::string("null"));
    for (const dcdc::ActorView& actor : view.entities) {
        out << " | " << actor.id << ':' << actor.definition << '@' << actor.x << ',' << actor.y << " hp" << actor.hp;
        if (actor.boss) out << " boss";
    }
    out << " player_hp=" << view.player_health << " ready=" << view.ticks_until_attack
        << " slot=" << view.active_weapon_slot << " exit=" << (view.exit_available ? 1 : 0)
        << " coins=" << view.coins;
    for (const dcdc::ShopOfferView& offer : view.shop_offers) {
        out << " offer=" << offer.id << ':' << offer.price;
    }
    return out.str();
}

void check_player_at(const dcdc::GameView& view, int x, int y, int line) {
    const dcdc::ActorView* player = find_actor(view, 1);
    if (player == nullptr) {
        std::cerr << "engine_tests.cpp:" << line << ": player 1 is missing from the view\n";
        ++g_failures;
        return;
    }
    if (player->x != x || player->y != y) {
        std::cerr << "engine_tests.cpp:" << line << ": player 1 is at (" << player->x << ", " << player->y
                  << "), expected (" << x << ", " << y << ")\n";
        ++g_failures;
    }
}

#define CHECK_PLAYER_AT(view, x, y) check_player_at((view), (x), (y), __LINE__)

bool make_directory(const std::string& path) {
#ifdef _WIN32
    return _mkdir(path.c_str()) == 0;
#else
    return ::mkdir(path.c_str(), 0755) == 0;
#endif
}

void remove_directory(const std::string& path) {
#ifdef _WIN32
    _rmdir(path.c_str());
#else
    ::rmdir(path.c_str());
#endif
}

void write_text(const std::string& path, const std::string& text) {
    std::ofstream output(path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    output << text;
}

bool file_exists(const std::string& path) {
    std::ifstream input(path.c_str(), std::ios::in | std::ios::binary);
    return input.good();
}

void remove_file(const std::string& path) { std::remove(path.c_str()); }

void remove_profile() {
    remove_file(kProfilePath);
    remove_file(std::string(kProfilePath) + "-journal");
    remove_file(std::string(kProfilePath) + "-wal");
    remove_file(std::string(kProfilePath) + "-shm");
}

// Toggle the write permission the ledger needs, used to provoke a commit failure.
bool set_writable(const std::string& path, bool writable) {
#ifdef _WIN32
    return _chmod(path.c_str(), writable ? (_S_IREAD | _S_IWRITE) : _S_IREAD) == 0;
#else
    return ::chmod(path.c_str(), writable ? 0644 : 0444) == 0;
#endif
}

std::string expect_catalogue_error(const std::string& directory, bool& threw) {
    threw = false;
    try {
        (void)dcdc::load_catalogue(directory);
    } catch (const std::runtime_error& error) {
        threw = true;
        return error.what();
    }
    return "";
}

void test_catalogue() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    CHECK_EQ(catalogue.actors.size(), static_cast<std::size_t>(7));
    CHECK_EQ(catalogue.weapons.size(), static_cast<std::size_t>(4));
    // The magic weapon: range cast along the ranged geometry, its own 24-tick cadence and no
    // roll pool, so the shop purchase can never reroll it.
    const auto staff = catalogue.weapons.find("ember_staff");
    CHECK(staff != catalogue.weapons.end());
    if (staff != catalogue.weapons.end()) {
        CHECK(staff->second.kind == dcdc::WeaponKind::magic);
        CHECK_EQ(staff->second.damage, 3);
        CHECK_EQ(staff->second.range, 4);
        CHECK_EQ(staff->second.cooldown_ticks, 24u);
        CHECK(staff->second.roll_pool.empty());
        CHECK(staff->second.modifiers.empty());
    }

    // The reference weapons keep their original definitions and no roll pool.
    const auto blade = catalogue.weapons.find("blade");
    CHECK(blade != catalogue.weapons.end());
    if (blade != catalogue.weapons.end()) {
        CHECK_EQ(blade->second.damage, 3);
        CHECK(blade->second.roll_pool.empty());
    }
    const auto wand = catalogue.weapons.find("wand");
    CHECK(wand != catalogue.weapons.end());
    if (wand != catalogue.weapons.end()) {
        CHECK_EQ(wand->second.damage, 2);
        CHECK(wand->second.roll_pool.empty());
    }

    // The shipped purchasable weapon: base 4 and one of two rolled modifiers.
    const auto ashen_edge = catalogue.weapons.find("ashen_edge");
    CHECK(ashen_edge != catalogue.weapons.end());
    if (ashen_edge != catalogue.weapons.end()) {
        CHECK(ashen_edge->second.kind == dcdc::WeaponKind::melee);
        CHECK_EQ(ashen_edge->second.damage, 4);
        CHECK_EQ(ashen_edge->second.range, 1);
        CHECK_EQ(ashen_edge->second.cooldown_ticks, 12u);
        CHECK(ashen_edge->second.modifiers.empty());
        CHECK_EQ(ashen_edge->second.roll_pool.size(), static_cast<std::size_t>(2));
        if (ashen_edge->second.roll_pool.size() == 2) {
            CHECK_EQ(ashen_edge->second.roll_pool[0], std::string("whetted_edge"));
            CHECK_EQ(ashen_edge->second.roll_pool[1], std::string("blade_focus"));
        }
    }
    const auto whetted = catalogue.modifiers.find("whetted_edge");
    CHECK(whetted != catalogue.modifiers.end());
    if (whetted != catalogue.modifiers.end()) {
        CHECK(whetted->second.kind == dcdc::ModifierKind::flat);
        CHECK_EQ(whetted->second.flat, 1);
    }
    CHECK_EQ(catalogue.passives.size(), static_cast<std::size_t>(2));
    // The purchasable passive is pure modifier content: no flat bonus of its own and the
    // already-shipped 3/2 multiplier as its only reference.
    const auto focusing_lens = catalogue.passives.find("focusing_lens");
    CHECK(focusing_lens != catalogue.passives.end());
    if (focusing_lens != catalogue.passives.end()) {
        CHECK_EQ(focusing_lens->second.damage_bonus, 0);
        CHECK(focusing_lens->second.modifiers == std::vector<std::string>{"blade_focus"});
    }
    CHECK_EQ(catalogue.abilities.size(), static_cast<std::size_t>(2));
    CHECK_EQ(catalogue.upgrades.size(), static_cast<std::size_t>(1));

    // Two active abilities: the wanderer's fixed two damage around the caster and the
    // vanguard's heavier close-quarters burst, each on its own long cadence.
    const auto sunder = catalogue.abilities.find("sunder");
    CHECK(sunder != catalogue.abilities.end());
    if (sunder != catalogue.abilities.end()) {
        CHECK_EQ(sunder->second.damage, 2);
        CHECK_EQ(sunder->second.radius, 2);
        CHECK_EQ(sunder->second.cooldown_ticks, 180u);
    }
    const auto cleave = catalogue.abilities.find("cleave");
    CHECK(cleave != catalogue.abilities.end());
    if (cleave != catalogue.abilities.end()) {
        CHECK_EQ(cleave->second.damage, 5);
        CHECK_EQ(cleave->second.radius, 1);
        CHECK_EQ(cleave->second.cooldown_ticks, 240u);
    }

    // Two body armors and the two visible tiers: the common shop vest and the rare loot coat,
    // which restricts itself to the wanderer and carries the shared 3/2 modifier.
    CHECK_EQ(catalogue.armor.size(), static_cast<std::size_t>(2));
    const auto spiked_vest = catalogue.armor.find("spiked_vest");
    CHECK(spiked_vest != catalogue.armor.end());
    if (spiked_vest != catalogue.armor.end()) {
        CHECK_EQ(spiked_vest->second.rarity, std::string("common"));
        CHECK(spiked_vest->second.characters.empty());
        CHECK(spiked_vest->second.modifiers == std::vector<std::string>{"spiked_plate"});
    }
    const auto duelist_coat = catalogue.armor.find("duelist_coat");
    CHECK(duelist_coat != catalogue.armor.end());
    if (duelist_coat != catalogue.armor.end()) {
        CHECK_EQ(duelist_coat->second.rarity, std::string("rare"));
        CHECK(duelist_coat->second.characters == std::vector<std::string>{"wanderer"});
        CHECK(duelist_coat->second.modifiers == std::vector<std::string>{"blade_focus"});
    }

    const auto vigor = catalogue.upgrades.find("vigor");
    CHECK(vigor != catalogue.upgrades.end());
    if (vigor != catalogue.upgrades.end()) CHECK_EQ(vigor->second.damage_bonus_per_level, 1);

    const auto wanderer = catalogue.actors.find("wanderer");
    CHECK(wanderer != catalogue.actors.end());
    if (wanderer != catalogue.actors.end()) {
        CHECK(wanderer->second.kind == dcdc::ActorKind::player);
        CHECK_EQ(wanderer->second.initial_hp, 10);
        CHECK_EQ(wanderer->second.weapons.size(), static_cast<std::size_t>(2));
        CHECK_EQ(wanderer->second.passives.size(), static_cast<std::size_t>(1));
        CHECK(wanderer->second.unlock.empty()); // the reference character is always available
        CHECK_EQ(wanderer->second.ability, std::string("sunder"));
    }

    // The unlocked character adds no stats beyond the actor itself: 14 HP, blade only, no
    // passive, and the profile content ID that gates it.
    const auto vanguard = catalogue.actors.find("vanguard");
    CHECK(vanguard != catalogue.actors.end());
    if (vanguard != catalogue.actors.end()) {
        CHECK(vanguard->second.kind == dcdc::ActorKind::player);
        CHECK_EQ(vanguard->second.initial_hp, 14);
        CHECK_EQ(vanguard->second.weapons.size(), static_cast<std::size_t>(1));
        if (!vanguard->second.weapons.empty()) {
            CHECK_EQ(vanguard->second.weapons.front(), std::string("blade"));
        }
        CHECK(vanguard->second.passives.empty());
        CHECK_EQ(vanguard->second.unlock, std::string("vanguard"));
        CHECK_EQ(vanguard->second.ability, std::string("cleave"));
    }

    const auto sentinel = catalogue.actors.find("sentinel");
    CHECK(sentinel != catalogue.actors.end());
    if (sentinel != catalogue.actors.end()) {
        CHECK(sentinel->second.kind == dcdc::ActorKind::enemy);
        CHECK_EQ(sentinel->second.initial_hp, 5);
        CHECK_EQ(sentinel->second.attack_damage, 1);
        CHECK_EQ(sentinel->second.attack_range, 1);
    }

    // The travelling-shot enemy: an ordinary enemy whose bolt keeps its attack damage, spends a
    // visible telegraph, then travels and expires on its own timer.
    const auto slinger = catalogue.actors.find("slinger");
    CHECK(slinger != catalogue.actors.end());
    if (slinger != catalogue.actors.end()) {
        CHECK(slinger->second.kind == dcdc::ActorKind::enemy);
        CHECK_EQ(slinger->second.initial_hp, 4);
        CHECK_EQ(slinger->second.attack_damage, 1);
        CHECK_EQ(slinger->second.attack_range, 4);
        CHECK_EQ(slinger->second.attack_cooldown_ticks, 150u);
        CHECK(slinger->second.projectile.has_value());
        if (slinger->second.projectile) {
            CHECK_EQ(slinger->second.projectile->telegraph_ticks, 30u);
            CHECK_EQ(slinger->second.projectile->lifetime_ticks, 8u);
        }
    }

    // The second regular enemy: one damage, four tiles of reach and a long cadence.
    const auto archer = catalogue.actors.find("archer");
    CHECK(archer != catalogue.actors.end());
    if (archer != catalogue.actors.end()) {
        CHECK(archer->second.kind == dcdc::ActorKind::enemy);
        CHECK_EQ(archer->second.initial_hp, 4);
        CHECK_EQ(archer->second.attack_damage, 1);
        CHECK_EQ(archer->second.attack_range, 4);
        CHECK_EQ(archer->second.attack_cooldown_ticks, 120u);
        CHECK(archer->second.triggers.empty());
    }

    const auto warden = catalogue.actors.find("warden");
    CHECK(warden != catalogue.actors.end());
    if (warden != catalogue.actors.end()) {
        CHECK(warden->second.kind == dcdc::ActorKind::enemy);
        CHECK_EQ(warden->second.initial_hp, 16);
    }

    // The five-floor expedition's final encounter is ordinary content: its own enemy
    // definition, which reaches one tile further than the warden, and its retaliating trigger.
    const auto ascendant = catalogue.actors.find("warden_ascendant");
    CHECK(ascendant != catalogue.actors.end());
    if (ascendant != catalogue.actors.end()) {
        CHECK(ascendant->second.kind == dcdc::ActorKind::enemy);
        CHECK_EQ(ascendant->second.initial_hp, 14);
        CHECK_EQ(ascendant->second.attack_range, 2);
        CHECK_EQ(ascendant->second.triggers.size(), static_cast<std::size_t>(1));
        if (!ascendant->second.triggers.empty()) {
            CHECK_EQ(ascendant->second.triggers.front(), std::string("void_retort"));
        }
    }
    const dcdc::TriggerDefinition* retort = dcdc::find_trigger(catalogue, "void_retort");
    CHECK(retort != nullptr);
    if (retort != nullptr) {
        CHECK(retort->event == dcdc::TriggerEvent::hit_taken);
        CHECK(retort->target == dcdc::EffectTarget::event_source);
        CHECK_EQ(retort->damage, 1);
    }
}

void test_fixture_floor() {
    const dcdc::Floor floor = dcdc::make_fixture_floor();
    const std::vector<std::string> rows{"#####", "#...#", "#.#.#", "#...#", "#####"};
    CHECK(floor.grid.rows == rows);
    CHECK_EQ(floor.entry.x, 1);
    CHECK_EQ(floor.entry.y, 1);
    CHECK_EQ(floor.spawns.size(), static_cast<std::size_t>(1));
    if (!floor.spawns.empty()) {
        CHECK_EQ(floor.spawns[0].definition, std::string("sentinel"));
        CHECK_EQ(floor.spawns[0].tile.x, 3);
        CHECK_EQ(floor.spawns[0].tile.y, 1);
    }
    CHECK(dcdc::is_playable(floor));
    CHECK(dcdc::spawns_are_valid(floor));
    // The fixture scenario stays a movement sandbox: no boss spawn.
    for (const dcdc::Spawn& spawn : floor.spawns) CHECK(!spawn.boss);

    dcdc::Floor sealed = floor;
    sealed.grid.rows[2] = "#####"; // cuts the lower half off from the entry
    CHECK(!dcdc::is_playable(sealed));
}

void test_can_enter_rules() {
    const dcdc::Floor floor = dcdc::make_fixture_floor();
    const std::vector<dcdc::ActorView> actors{
        dcdc::ActorView{1, dcdc::ActorKind::player, "wanderer", 1, 1, 10},
        dcdc::ActorView{2, dcdc::ActorKind::enemy, "sentinel", 3, 1, 5},
    };
    const dcdc::ActorView& player = actors[0];
    const dcdc::ActorView mover_at_corridor{1, dcdc::ActorKind::player, "wanderer", 2, 1, 10};

    CHECK(dcdc::can_enter(floor.grid, actors, player, dcdc::SetMovement{0, 0}));
    CHECK(dcdc::can_enter(floor.grid, actors, player, dcdc::SetMovement{1, 0}));
    CHECK(!dcdc::can_enter(floor.grid, actors, player, dcdc::SetMovement{-1, 0})); // wall at (0,1)
    CHECK(!dcdc::can_enter(floor.grid, actors, player, dcdc::SetMovement{0, -1})); // wall at (1,0)
    CHECK(dcdc::can_enter(floor.grid, actors, player, dcdc::SetMovement{0, 1}));   // (1,2) is open
    CHECK(!dcdc::can_enter(floor.grid, actors, mover_at_corridor, dcdc::SetMovement{1, 0})); // enemy at (3,1)
    CHECK(!dcdc::can_enter(floor.grid, actors, mover_at_corridor, dcdc::SetMovement{0, 1})); // wall at (2,2)
    CHECK(!dcdc::can_enter(floor.grid, actors, player, dcdc::SetMovement{1, 1}));  // diagonals are illegal
    CHECK(!dcdc::can_enter(floor.grid, actors, player, dcdc::SetMovement{2, 0}));  // one tile only

    // Bounds come from the grid itself: stepping off an open edge is blocked.
    const dcdc::FloorView bounds{std::vector<std::string>{"..", ".."}};
    const dcdc::ActorView edge{7, dcdc::ActorKind::player, "wanderer", 1, 0, 10};
    CHECK(!dcdc::can_enter(bounds, std::vector<dcdc::ActorView>{edge}, edge, dcdc::SetMovement{1, 0}));
    CHECK(dcdc::can_enter(bounds, std::vector<dcdc::ActorView>{edge}, edge, dcdc::SetMovement{0, 1}));
}

void test_initial_selection_view() {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation();
    const dcdc::GameView view = simulation->view();
    CHECK(view.phase == dcdc::Phase::selection);
    CHECK_EQ(view.tick, dcdc::Id{0});
    CHECK(!view.run_id);
    CHECK(!view.floor_id);
    CHECK(!view.floor);
    CHECK(!view.player_id);
    CHECK(view.entities.empty());
    CHECK(view.characters == std::vector<std::string>{"wanderer"});
    // A fresh selection has no run economy and no shop.
    CHECK_EQ(view.coins, 0u);
    CHECK(view.shop_offers.empty());
}

void test_selection_starts_fixture_run() {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation();
    simulation->step({dcdc::SelectCharacter{"wanderer"}});

    const dcdc::GameView view = simulation->view();
    CHECK(view.phase == dcdc::Phase::running);
    CHECK_EQ(view.tick, dcdc::Id{1});
    CHECK(view.run_id.has_value());
    CHECK(view.floor_id.has_value());
    CHECK(view.player_id.has_value());
    if (view.run_id) CHECK_EQ(*view.run_id, dcdc::Id{1});
    if (view.floor_id) CHECK_EQ(*view.floor_id, dcdc::Id{1});
    if (view.player_id) CHECK_EQ(*view.player_id, dcdc::Id{1});

    const std::vector<std::string> rows{"#####", "#...#", "#.#.#", "#...#", "#####"};
    CHECK(view.floor.has_value());
    if (view.floor) CHECK(view.floor->rows == rows);
    CHECK(view.characters == std::vector<std::string>{"wanderer"});

    CHECK_EQ(view.entities.size(), static_cast<std::size_t>(2));
    const dcdc::ActorView* player = find_actor(view, 1);
    const dcdc::ActorView* enemy = find_actor(view, 2);
    CHECK(player != nullptr);
    CHECK(enemy != nullptr);
    if (player) {
        CHECK(player->kind == dcdc::ActorKind::player);
        CHECK_EQ(player->definition, std::string("wanderer"));
        CHECK_EQ(player->x, 1);
        CHECK_EQ(player->y, 1);
        CHECK_EQ(player->hp, 10);
    }
    if (enemy) {
        CHECK(enemy->kind == dcdc::ActorKind::enemy);
        CHECK_EQ(enemy->definition, std::string("sentinel"));
        CHECK_EQ(enemy->x, 3);
        CHECK_EQ(enemy->y, 1);
        CHECK_EQ(enemy->hp, 5);
    }
    if (view.entities.size() == 2) {
        // Published in ID order.
        CHECK_EQ(view.entities[0].id, dcdc::Id{1});
        CHECK_EQ(view.entities[1].id, dcdc::Id{2});
    }
}

void test_invalid_selection_is_ignored() {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation();
    simulation->step({dcdc::SelectCharacter{"blacksmith"}}); // unknown definition
    CHECK(simulation->view().phase == dcdc::Phase::selection);
    CHECK_EQ(simulation->view().tick, dcdc::Id{1});

    simulation->step({dcdc::SelectCharacter{"sentinel"}}); // enemy definitions are not selectable
    CHECK(simulation->view().phase == dcdc::Phase::selection);
    CHECK_EQ(simulation->view().tick, dcdc::Id{2});

    simulation->step({dcdc::SetMovement{1, 0}}); // ignored outside the running phase
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(simulation->view().phase == dcdc::Phase::running);
    CHECK_EQ(simulation->view().tick, dcdc::Id{4});

    advance(*simulation, 2); // ticks 5 and 6: the ignored movement is not retained
    const dcdc::GameView view = simulation->view();
    CHECK_EQ(view.tick, dcdc::Id{6});
    CHECK_PLAYER_AT(view, 1, 1);
}

void test_movement_reaches_tile() {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation();
    simulation->step({dcdc::SelectCharacter{"wanderer"}});   // tick 1
    simulation->step({});                                    // tick 2
    simulation->step({dcdc::SetMovement{1, 0}});             // tick 3: retained, not applied

    const dcdc::GameView retained = simulation->view();
    CHECK_EQ(retained.tick, dcdc::Id{3});
    CHECK_PLAYER_AT(retained, 1, 1);

    advance(*simulation, 3); // ticks 4, 5 and 6: the sixth tick attempts one tile
    const dcdc::GameView moved = simulation->view();
    CHECK_EQ(moved.tick, dcdc::Id{6});
    CHECK_PLAYER_AT(moved, 2, 1);

    // A selection outside the selection phase must leave the active run untouched.
    simulation->step({dcdc::SelectCharacter{"wanderer"}}); // tick 7
    const dcdc::GameView reselected = simulation->view();
    CHECK_EQ(reselected.tick, dcdc::Id{7});
    CHECK_PLAYER_AT(reselected, 2, 1);
}

void test_enemy_blocks_tile() {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation();
    simulation->step({dcdc::SelectCharacter{"wanderer"}}); // tick 1
    simulation->step({dcdc::SetMovement{1, 0}});          // tick 2
    advance(*simulation, 4);                              // ticks 3 to 6, moves to (2,1)
    CHECK_PLAYER_AT(simulation->view(), 2, 1);

    advance(*simulation, 6); // tick 12: (3,1) is occupied by the sentinel
    const dcdc::GameView blocked = simulation->view();
    CHECK_EQ(blocked.tick, dcdc::Id{12});
    CHECK_PLAYER_AT(blocked, 2, 1);
    const dcdc::ActorView* enemy = find_actor(blocked, 2);
    CHECK(enemy != nullptr);
    if (enemy) CHECK_EQ(enemy->hp, 5);

    advance(*simulation, 6); // tick 18: the held direction stays blocked
    CHECK_PLAYER_AT(simulation->view(), 2, 1);
}

void test_wall_blocks_tile() {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation();
    simulation->step({dcdc::SelectCharacter{"wanderer"}}); // tick 1
    simulation->step({dcdc::SetMovement{1, 0}});          // tick 2
    advance(*simulation, 4);                              // tick 6, moves to (2,1)
    CHECK_PLAYER_AT(simulation->view(), 2, 1);

    simulation->step({dcdc::SetMovement{0, 1}}); // tick 7: down into the wall at (2,2)
    advance(*simulation, 5);                     // tick 12
    const dcdc::GameView blocked = simulation->view();
    CHECK_EQ(blocked.tick, dcdc::Id{12});
    CHECK_PLAYER_AT(blocked, 2, 1);

    // The open tile below the start proves the block comes from the wall, not the cadence.
    const std::unique_ptr<dcdc::Simulation> open = new_simulation();
    open->step({dcdc::SelectCharacter{"wanderer"}});
    open->step({dcdc::SetMovement{0, 1}});
    advance(*open, 4); // tick 6
    CHECK_PLAYER_AT(open->view(), 1, 2);
}

void test_clear_input_stops_movement() {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation();
    simulation->step({dcdc::SelectCharacter{"wanderer"}}); // tick 1
    simulation->step({dcdc::SetMovement{1, 0}});          // tick 2
    advance(*simulation, 3);                              // ticks 3, 4 and 5

    simulation->clear_input();
    CHECK_EQ(simulation->view().tick, dcdc::Id{5}); // no tick was consumed
    advance(*simulation, 1);                        // tick 6: the pending move is gone
    const dcdc::GameView stopped = simulation->view();
    CHECK_EQ(stopped.tick, dcdc::Id{6});
    CHECK_PLAYER_AT(stopped, 1, 1);

    // Movement gathered again moves, and clearing input keeps the reached tile.
    simulation->step({dcdc::SetMovement{1, 0}}); // tick 7
    advance(*simulation, 5);                     // tick 12
    CHECK_PLAYER_AT(simulation->view(), 2, 1);
    simulation->clear_input();
    advance(*simulation, 6); // tick 18
    CHECK_PLAYER_AT(simulation->view(), 2, 1);

    // clear_input in the selection phase leaves the clock alone too.
    const std::unique_ptr<dcdc::Simulation> idle = new_simulation();
    idle->clear_input();
    CHECK_EQ(idle->view().tick, dcdc::Id{0});
    CHECK(idle->view().phase == dcdc::Phase::selection);
}

void test_view_is_detached() {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation();
    simulation->step({dcdc::SelectCharacter{"wanderer"}}); // tick 1
    simulation->step({dcdc::SetMovement{1, 0}});          // tick 2
    advance(*simulation, 1);                              // tick 3

    dcdc::GameView earlier = simulation->view();
    CHECK_EQ(earlier.tick, dcdc::Id{3});
    CHECK_PLAYER_AT(earlier, 1, 1);

    advance(*simulation, 3); // tick 6 moves the player
    CHECK_PLAYER_AT(simulation->view(), 2, 1);

    // The older view keeps its contents after the simulation advances.
    CHECK_EQ(earlier.tick, dcdc::Id{3});
    CHECK_PLAYER_AT(earlier, 1, 1);

    // Mutating a returned view cannot reach simulation state.
    earlier.entities.clear();
    earlier.characters.clear();
    const dcdc::GameView current = simulation->view();
    CHECK_EQ(current.entities.size(), static_cast<std::size_t>(2));
    CHECK_EQ(current.characters.size(), static_cast<std::size_t>(1));
    CHECK_PLAYER_AT(current, 2, 1);
}

std::vector<std::string> run_script(std::uint64_t seed) {
    const std::unique_ptr<dcdc::Simulation> simulation = new_simulation(seed);
    std::vector<std::string> states;
    states.push_back(canonical(simulation->view()));
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    states.push_back(canonical(simulation->view()));
    simulation->step({dcdc::SetMovement{1, 0}});
    states.push_back(canonical(simulation->view()));
    for (int index = 0; index < 12; ++index) {
        simulation->step({});
        states.push_back(canonical(simulation->view()));
    }
    simulation->step({dcdc::SetMovement{0, 1}});
    states.push_back(canonical(simulation->view()));
    for (int index = 0; index < 6; ++index) {
        simulation->step({});
        states.push_back(canonical(simulation->view()));
    }
    simulation->clear_input();
    states.push_back(canonical(simulation->view()));
    for (int index = 0; index < 6; ++index) {
        simulation->step({});
        states.push_back(canonical(simulation->view()));
    }
    return states;
}

void test_replay_is_deterministic() {
    const std::vector<std::string> first = run_script(1);
    const std::vector<std::string> second = run_script(1);
    CHECK_EQ(first.size(), second.size());
    for (std::size_t index = 0; index < first.size() && index < second.size(); ++index) {
        if (first[index] == second[index]) continue;
        std::cerr << "engine_tests.cpp: replay diverged at tick " << index << "\n"
                  << "  first:  " << first[index] << "\n"
                  << "  second: " << second[index] << "\n";
        ++g_failures;
        break;
    }
    CHECK(!first.empty());
    if (!first.empty()) {
        // The scripted route ends on (2,1): right into the sentinel and down into the wall.
        CHECK(first.back().find("@2,1") != std::string::npos);
    }
}

void test_invalid_catalogue_is_rejected() {
    const std::string directory = "dcdc_core_test_content";
    remove_directory(directory);
    if (!make_directory(directory)) {
        std::cerr << "engine_tests.cpp: cannot create " << directory << " for the invalid content checks\n";
        ++g_failures;
        return;
    }
    const std::string path = directory + "/catalogue.json";

    // A missing field must name the file and the field.
    write_text(path, "{\"actors\":[{\"id\":\"wanderer\",\"kind\":\"player\"}]}");
    bool threw = false;
    const std::string missing = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(missing.find("catalogue.json") != std::string::npos);
    CHECK(missing.find("initial_hp") != std::string::npos);

    // Malformed JSON reports its position.
    write_text(path, "{\"actors\": [");
    threw = false;
    const std::string malformed = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(malformed.find("catalogue.json:") != std::string::npos);

    // Duplicate IDs are rejected.
    write_text(path,
               "{\"weapons\":[{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":3,\"range\":1,\"cooldown_ticks\":12}],"
               "\"actors\":["
               "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"]},"
               "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"]}]}");
    threw = false;
    const std::string duplicate = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(duplicate.find("duplicate") != std::string::npos);

    // Unknown fields are rejected instead of silently ignored.
    write_text(path, "{\"actors\":[{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"speed\":2}]}");
    threw = false;
    const std::string unknown = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(unknown.find("speed") != std::string::npos);

    // Armor references are resolved against the shared modifier list.
    const std::string valid_actor =
        "[{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"]}]";
    const std::string blade =
        "\"weapons\":[{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":3,\"range\":1,\"cooldown_ticks\":12}],";
    write_text(path, "{" + blade +
                         "\"modifiers\":[{\"id\":\"spiked_plate\",\"kind\":\"flat\",\"flat\":1}],"
                         "\"armor\":[{\"id\":\"spiked_vest\",\"modifiers\":[\"missing_plate\"]}],"
                         "\"actors\":" + valid_actor + "}");
    threw = false;
    const std::string unknown_armor_modifier = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(unknown_armor_modifier.find("missing_plate") != std::string::npos);

    // Armor ids are unique and an entry rejects fields outside the documented schema.
    write_text(path, "{" + blade +
                         "\"armor\":[{\"id\":\"spiked_vest\"},{\"id\":\"spiked_vest\"}],"
                         "\"actors\":" + valid_actor + "}");
    threw = false;
    const std::string duplicate_armor = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(duplicate_armor.find("duplicate armor definition") != std::string::npos);

    write_text(path, "{" + blade +
                         "\"armor\":[{\"id\":\"spiked_vest\",\"flat\":1}],"
                         "\"actors\":" + valid_actor + "}");
    threw = false;
    const std::string unknown_armor_field = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(unknown_armor_field.find("flat") != std::string::npos);

    // An armor entry holds at most eight modifier references.
    write_text(path, "{" + blade +
                         "\"modifiers\":[{\"id\":\"spiked_plate\",\"kind\":\"flat\",\"flat\":1}],"
                         "\"armor\":[{\"id\":\"spiked_vest\",\"modifiers\":["
                         "\"spiked_plate\",\"spiked_plate\",\"spiked_plate\",\"spiked_plate\","
                         "\"spiked_plate\",\"spiked_plate\",\"spiked_plate\",\"spiked_plate\","
                         "\"spiked_plate\"]}],"
                         "\"actors\":" + valid_actor + "}");
    threw = false;
    const std::string armor_bounds = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(armor_bounds.find("at most 8") != std::string::npos);

    // A rarity is one of the two published tiers.
    write_text(path, "{" + blade +
                         "\"armor\":[{\"id\":\"spiked_vest\",\"rarity\":\"legendary\"}],"
                         "\"actors\":" + valid_actor + "}");
    threw = false;
    const std::string unknown_rarity = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(unknown_rarity.find("common") != std::string::npos);

    // A character restriction names a defined player character, not an unknown id.
    write_text(path, "{" + blade +
                         "\"armor\":[{\"id\":\"spiked_vest\",\"characters\":[\"missing_hero\"]}],"
                         "\"actors\":" + valid_actor + "}");
    threw = false;
    const std::string unknown_armor_character = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(unknown_armor_character.find("missing_hero") != std::string::npos);

    // A weapon roll pool is resolved, bounded and duplicate-free.
    write_text(path, std::string("{\"weapons\":[{\"id\":\"ashen_edge\",\"kind\":\"melee\","
                                     "\"damage\":4,\"range\":1,\"cooldown_ticks\":12,"
                                     "\"roll_pool\":[\"missing_edge\"]}],\"actors\":") +
                         valid_actor + "}");
    threw = false;
    const std::string unknown_roll = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(unknown_roll.find("missing_edge") != std::string::npos);

    write_text(path, std::string("{\"weapons\":[{\"id\":\"ashen_edge\",\"kind\":\"melee\","
                                     "\"damage\":4,\"range\":1,\"cooldown_ticks\":12,"
                                     "\"roll_pool\":[]}],\"actors\":") +
                         valid_actor + "}");
    threw = false;
    const std::string empty_roll = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(empty_roll.find("at least one") != std::string::npos);

    write_text(path, std::string("{\"modifiers\":[{\"id\":\"whetted_edge\",\"kind\":\"flat\","
                                     "\"flat\":1}],"
                                     "\"weapons\":[{\"id\":\"ashen_edge\",\"kind\":\"melee\","
                                     "\"damage\":4,\"range\":1,\"cooldown_ticks\":12,"
                                     "\"roll_pool\":[\"whetted_edge\",\"whetted_edge\"]}],"
                                     "\"actors\":") +
                         valid_actor + "}");
    threw = false;
    const std::string duplicate_roll = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(duplicate_roll.find("duplicate modifier") != std::string::npos);

    // An ability reference must resolve, an ability id is unique, and its bounds are checked.
    write_text(path, "{" + blade +
                         "\"abilities\":[{\"id\":\"sunder\",\"damage\":2,\"radius\":2,\"cooldown_ticks\":180}],"
                         "\"actors\":[{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,"
                         "\"weapons\":[\"blade\"],\"ability\":\"missing_ability\"}]}");
    threw = false;
    const std::string unknown_ability = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(unknown_ability.find("missing_ability") != std::string::npos);

    write_text(path, "{" + blade +
                         "\"abilities\":[{\"id\":\"sunder\",\"damage\":2,\"radius\":2,\"cooldown_ticks\":180},"
                         "{\"id\":\"sunder\",\"damage\":2,\"radius\":2,\"cooldown_ticks\":180}],"
                         "\"actors\":" + valid_actor + "}");
    threw = false;
    const std::string duplicate_ability = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(duplicate_ability.find("duplicate ability definition") != std::string::npos);

    write_text(path, "{" + blade +
                         "\"abilities\":[{\"id\":\"sunder\",\"damage\":2,\"radius\":4,\"cooldown_ticks\":180}],"
                         "\"actors\":" + valid_actor + "}");
    threw = false;
    const std::string ability_radius = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(ability_radius.find("between 1 and 3") != std::string::npos);

    // `ability` is a player field; an enemy actor rejects it.
    write_text(path, "{" + blade +
                         "\"abilities\":[{\"id\":\"sunder\",\"damage\":2,\"radius\":2,\"cooldown_ticks\":180}],"
                         "\"actors\":["
                         "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"]},"
                         "{\"id\":\"warden\",\"kind\":\"enemy\",\"initial_hp\":5,"
                         "\"attack_damage\":1,\"attack_range\":1,\"attack_cooldown_ticks\":60,"
                         "\"ability\":\"sunder\"}]}");
    threw = false;
    const std::string enemy_ability = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(enemy_ability.find("ability") != std::string::npos);

    // A character unlock must resolve to a defined player character.
    write_text(path, "{" + blade +
                         "\"actors\":[{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,"
                         "\"weapons\":[\"blade\"],\"unlock\":\"missing_hero\"}]}");
    threw = false;
    const std::string unknown_unlock = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(unknown_unlock.find("missing_hero") != std::string::npos);

    // `unlock` is a player field; enemy actors reject it.
    write_text(path, "{" + blade +
                         "\"actors\":["
                         "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"]},"
                         "{\"id\":\"sentinel\",\"kind\":\"enemy\",\"initial_hp\":5,"
                         "\"attack_damage\":1,\"attack_range\":1,\"attack_cooldown_ticks\":60,"
                         "\"unlock\":\"wanderer\"}]}");
    threw = false;
    const std::string enemy_unlock = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(enemy_unlock.find("unlock") != std::string::npos);

    // A catalogue without a player definition cannot start a run.
    write_text(path,
               "{\"actors\":[{\"id\":\"sentinel\",\"kind\":\"enemy\",\"initial_hp\":5,"
               "\"attack_damage\":1,\"attack_range\":1,\"attack_cooldown_ticks\":60}]}");
    threw = false;
    const std::string no_player = expect_catalogue_error(directory, threw);
    CHECK(threw);
    CHECK(no_player.find("player") != std::string::npos);

    // A missing catalogue file is reported with its path.
    threw = false;
    const std::string absent = expect_catalogue_error("dcdc_core_test_absent", threw);
    CHECK(threw);
    CHECK(absent.find("catalogue.json") != std::string::npos);

    std::remove(path.c_str());
    remove_directory(directory);
}

// --- Floor generation ---------------------------------------------------------------

bool floor_is_walkable(const dcdc::Floor& floor, dcdc::Tile tile) {
    if (tile.y < 0 || static_cast<std::size_t>(tile.y) >= floor.grid.rows.size()) return false;
    const std::string& row = floor.grid.rows[static_cast<std::size_t>(tile.y)];
    if (tile.x < 0 || static_cast<std::size_t>(tile.x) >= row.size()) return false;
    return row[static_cast<std::size_t>(tile.x)] != '#';
}

std::string canonical_floor(const dcdc::Floor& floor) {
    std::ostringstream out;
    out << "entry=" << floor.entry.x << ',' << floor.entry.y << " boss=" << floor.boss.x << ',' << floor.boss.y;
    for (const std::string& row : floor.grid.rows) out << '\n' << row;
    for (const dcdc::Tile& tile : floor.mandatory) out << " m" << tile.x << ',' << tile.y;
    for (const dcdc::Spawn& spawn : floor.spawns) out << " s" << spawn.definition << '@' << spawn.tile.x << ',' << spawn.tile.y;
    return out.str();
}

// Independent spawn-tile check; it does not call dcdc::spawns_are_valid.
bool spawn_tiles_are_valid(const dcdc::Floor& floor) {
    std::vector<dcdc::Tile> used;
    for (const dcdc::Spawn& spawn : floor.spawns) {
        if (spawn.definition.empty()) return false;
        if (!floor_is_walkable(floor, spawn.tile)) return false;
        if (spawn.tile.x == floor.entry.x && spawn.tile.y == floor.entry.y) return false;
        if (spawn.tile.x == floor.boss.x && spawn.tile.y == floor.boss.y) return false;
        for (const dcdc::Tile& goal : floor.mandatory) {
            if (goal.x == spawn.tile.x && goal.y == spawn.tile.y) return false;
        }
        for (const dcdc::Tile& tile : used) {
            if (tile.x == spawn.tile.x && tile.y == spawn.tile.y) return false;
        }
        used.push_back(spawn.tile);
    }
    return true;
}

// Independent flood fill with every spawn blocking its tile. It deliberately does not call
// dcdc::is_playable, so a broken acceptance rule cannot hide behind the module under test.
struct Reachability {
    std::size_t width = 0;
    std::size_t height = 0;
    std::vector<char> reached;

    bool at(dcdc::Tile tile) const {
        if (tile.x < 0 || tile.y < 0) return false;
        if (static_cast<std::size_t>(tile.x) >= width || static_cast<std::size_t>(tile.y) >= height) return false;
        return reached[static_cast<std::size_t>(tile.y) * width + static_cast<std::size_t>(tile.x)] != 0;
    }
};

Reachability flood_from_entry(const dcdc::Floor& floor) {
    Reachability result;
    const std::vector<std::string>& rows = floor.grid.rows;
    if (rows.empty() || rows.front().empty()) return result;
    result.width = rows.front().size();
    result.height = rows.size();
    result.reached.assign(result.width * result.height, 0);

    auto solid = [&rows](dcdc::Tile tile) {
        if (tile.y < 0 || static_cast<std::size_t>(tile.y) >= rows.size()) return true;
        const std::string& row = rows[static_cast<std::size_t>(tile.y)];
        if (tile.x < 0 || static_cast<std::size_t>(tile.x) >= row.size()) return true;
        return row[static_cast<std::size_t>(tile.x)] == '#';
    };
    auto blocked = [&floor](dcdc::Tile tile) {
        for (const dcdc::Spawn& spawn : floor.spawns) {
            if (spawn.tile.x == tile.x && spawn.tile.y == tile.y) return true;
        }
        return false;
    };

    if (solid(floor.entry) || blocked(floor.entry)) return result;
    std::vector<dcdc::Tile> pending{floor.entry};
    result.reached[static_cast<std::size_t>(floor.entry.y) * result.width +
                   static_cast<std::size_t>(floor.entry.x)] = 1;
    while (!pending.empty()) {
        const dcdc::Tile current = pending.back();
        pending.pop_back();
        const dcdc::Tile neighbours[4] = {dcdc::Tile{current.x + 1, current.y}, dcdc::Tile{current.x - 1, current.y},
                                          dcdc::Tile{current.x, current.y + 1}, dcdc::Tile{current.x, current.y - 1}};
        for (const dcdc::Tile& next : neighbours) {
            if (solid(next) || blocked(next)) continue;
            if (result.at(next)) continue;
            result.reached[static_cast<std::size_t>(next.y) * result.width + static_cast<std::size_t>(next.x)] = 1;
            pending.push_back(next);
        }
    }
    return result;
}

std::uint64_t fnv1a(std::uint64_t hash, const std::string& text) {
    for (const char character : text) {
        hash ^= static_cast<unsigned char>(character);
        hash *= 1099511628211ULL;
    }
    return hash;
}

struct GenerationStats {
    unsigned floors = 0;
    unsigned first_attempt = 0;
    unsigned retried = 0;
    unsigned fallback = 0;
    unsigned invalid_spawn_tiles = 0;
    unsigned floors_with_blocked_mandatory = 0;
    unsigned floors_with_blocked_boss = 0;
    unsigned validation_mismatch = 0;
    std::uint64_t checksum = 1469598103934665603ULL;
};

GenerationStats collect_generation_stats() {
    GenerationStats stats;
    for (unsigned difficulty = 1; difficulty <= 5; ++difficulty) {
        for (std::uint64_t seed = 1; seed <= 2000; ++seed) {
            const dcdc::FloorGeneration result = dcdc::generate_floor_with_report(seed, difficulty);
            const dcdc::Floor& floor = result.floor;
            ++stats.floors;

            const bool spawns_ok = spawn_tiles_are_valid(floor);
            if (!spawns_ok) ++stats.invalid_spawn_tiles;

            // Independently test reachability with every spawn blocking its tile.
            const Reachability reach = flood_from_entry(floor);
            bool mandatory_blocked = false;
            for (const dcdc::Tile& tile : floor.mandatory) {
                if (!reach.at(tile)) mandatory_blocked = true;
            }
            const bool boss_blocked = !reach.at(floor.boss);
            if (mandatory_blocked) ++stats.floors_with_blocked_mandatory;
            if (boss_blocked) ++stats.floors_with_blocked_boss;

            // The module must agree with the independent verdict on every floor.
            const bool module_ok = dcdc::spawns_are_valid(floor) && dcdc::is_playable(floor);
            if (module_ok != (spawns_ok && !mandatory_blocked && !boss_blocked)) ++stats.validation_mismatch;

            if (result.source == dcdc::FloorSource::fallback) {
                ++stats.fallback;
                if (result.attempts != dcdc::kFloorAttempts) ++stats.validation_mismatch;
            } else {
                if (result.attempts == 1) {
                    ++stats.first_attempt;
                } else {
                    ++stats.retried;
                }
                if (result.attempts == 0 || result.attempts > dcdc::kFloorAttempts) ++stats.validation_mismatch;
            }
            stats.checksum = fnv1a(stats.checksum, canonical_floor(floor));
        }
    }
    return stats;
}

void test_generation_of_ten_thousand_floors() {
    const GenerationStats first = collect_generation_stats();
    std::cout << "floor generation: " << first.floors << " floors across difficulties 1-5\n"
              << "  valid on first attempt: " << first.first_attempt << "\n"
              << "  needed retries:         " << first.retried << "\n"
              << "  used the fallback:      " << first.fallback << "\n"
              << "  blocked mandatory goal: " << first.floors_with_blocked_mandatory << "\n"
              << "  blocked boss:           " << first.floors_with_blocked_boss << "\n"
              << "  invalid spawn tiles:    " << first.invalid_spawn_tiles << "\n"
              << "  validation mismatches:  " << first.validation_mismatch << "\n";

    CHECK_EQ(first.floors, 10000u);
    CHECK_EQ(first.first_attempt + first.retried + first.fallback, first.floors);
    CHECK_EQ(first.invalid_spawn_tiles, 0u);
    CHECK_EQ(first.floors_with_blocked_mandatory, 0u);
    CHECK_EQ(first.floors_with_blocked_boss, 0u);
    CHECK_EQ(first.validation_mismatch, 0u);

    // A second pass over the same inputs must reproduce every floor byte for byte.
    const GenerationStats second = collect_generation_stats();
    CHECK_EQ(second.checksum, first.checksum);
    CHECK_EQ(second.first_attempt, first.first_attempt);
    CHECK_EQ(second.retried, first.retried);
    CHECK_EQ(second.fallback, first.fallback);

    // Individual repeats, including that generate_floor matches the reported floor.
    unsigned mismatches = 0;
    for (unsigned difficulty = 1; difficulty <= 5; ++difficulty) {
        for (std::uint64_t seed = 1; seed <= 2000; seed += 53) {
            const dcdc::FloorGeneration once = dcdc::generate_floor_with_report(seed, difficulty);
            const dcdc::FloorGeneration twice = dcdc::generate_floor_with_report(seed, difficulty);
            if (canonical_floor(once.floor) != canonical_floor(twice.floor)) ++mismatches;
            if (once.attempts != twice.attempts) ++mismatches;
            if (once.source != twice.source) ++mismatches;
            if (canonical_floor(dcdc::generate_floor(seed, difficulty)) != canonical_floor(once.floor)) ++mismatches;
        }
    }
    CHECK_EQ(mismatches, 0u);
}

void test_generated_floor_shape() {
    const dcdc::FloorGeneration result = dcdc::generate_floor_with_report(7, 3);
    CHECK(result.source == dcdc::FloorSource::generated);
    const dcdc::Floor& floor = result.floor;
    CHECK(dcdc::is_playable(floor));
    CHECK(floor.grid.rows.size() > 3);
    const std::size_t width = floor.grid.rows.front().size();
    for (const std::string& row : floor.grid.rows) CHECK_EQ(row.size(), width);
    CHECK(floor.boss.x != floor.entry.x || floor.boss.y != floor.entry.y);
    CHECK(floor.mandatory.size() >= 3);
    CHECK(!floor.spawns.empty());
    unsigned bosses = 0;
    for (const dcdc::Spawn& spawn : floor.spawns) {
        if (spawn.boss) ++bosses;
    }
    CHECK_EQ(bosses, 1u);
    CHECK(spawn_tiles_are_valid(floor));
    CHECK(dcdc::spawns_are_valid(floor));
    CHECK(dcdc::is_playable(floor));

    // Enemies never stand on the entry, the boss or a mandatory room centre.
    for (const dcdc::Spawn& spawn : floor.spawns) {
        CHECK(!(spawn.tile.x == floor.entry.x && spawn.tile.y == floor.entry.y));
        CHECK(!(spawn.tile.x == floor.boss.x && spawn.tile.y == floor.boss.y));
        for (const dcdc::Tile& tile : floor.mandatory) {
            CHECK(!(spawn.tile.x == tile.x && spawn.tile.y == tile.y));
        }
    }
}

void test_forced_fallback() {
    // A zero attempt budget isolates the fallback policy from the generator itself.
    const dcdc::FloorGeneration forced = dcdc::generate_floor_with_report(42, 3, 0);
    CHECK(forced.source == dcdc::FloorSource::fallback);
    CHECK_EQ(forced.attempts, 0u);
    CHECK(dcdc::is_playable(forced.floor));
    CHECK(dcdc::spawns_are_valid(forced.floor));
    CHECK(spawn_tiles_are_valid(forced.floor));
    CHECK(!forced.floor.mandatory.empty());
    const Reachability forced_reach = flood_from_entry(forced.floor);
    CHECK(forced_reach.at(forced.floor.boss));
    for (const dcdc::Tile& tile : forced.floor.mandatory) CHECK(forced_reach.at(tile));

    const dcdc::FloorGeneration repeated = dcdc::generate_floor_with_report(42, 3, 0);
    CHECK(canonical_floor(forced.floor) == canonical_floor(repeated.floor));
}

void test_is_playable_rejects_isolated_boss() {
    // A solid column at x = 2 seals the boss away from the entry.
    dcdc::Floor isolated;
    isolated.grid.rows = {"#####", "#.#.#", "#.#.#", "#.#.#", "#####"};
    isolated.entry = dcdc::Tile{1, 1};
    isolated.boss = dcdc::Tile{3, 3};
    isolated.mandatory = {isolated.entry, isolated.boss};
    CHECK(!dcdc::is_playable(isolated));

    // Removing the dividing wall makes entry and boss reachable.
    dcdc::Floor connected = isolated;
    connected.grid.rows = {"#####", "#...#", "#...#", "#...#", "#####"};
    CHECK(dcdc::is_playable(connected));

    // A spawn standing on a wall is not a valid appearance, even though it blocks nothing.
    dcdc::Floor walled_spawn = connected;
    walled_spawn.spawns.push_back(dcdc::Spawn{"sentinel", dcdc::Tile{0, 2}});
    CHECK(!dcdc::spawns_are_valid(walled_spawn));

    // A spawn on the entry leaves no tile to stand on.
    dcdc::Floor entry_blocked = connected;
    entry_blocked.spawns.push_back(dcdc::Spawn{"sentinel", connected.entry});
    CHECK(!dcdc::spawns_are_valid(entry_blocked));
    CHECK(!dcdc::is_playable(entry_blocked));

    // A mandatory room centre behind the wall is unreachable too.
    dcdc::Floor unreachable_room = connected;
    unreachable_room.grid.rows = {"#####", "#.#.#", "#.#.#", "#.#.#", "#####"};
    unreachable_room.mandatory.push_back(dcdc::Tile{3, 1});
    CHECK(!dcdc::is_playable(unreachable_room));

    // A solid entry cannot be stood on.
    dcdc::Floor solid_entry = connected;
    solid_entry.grid.rows[1][1] = '#';
    CHECK(!dcdc::is_playable(solid_entry));
}

void test_regression_seed_three_difficulty_one() {
    // Reported case: seed 3 at difficulty 1 used to accept a floor whose boss was sealed
    // once its sentinels occupied their tiles.
    const dcdc::FloorGeneration result = dcdc::generate_floor_with_report(3, 1);
    const dcdc::Floor& floor = result.floor;
    CHECK(spawn_tiles_are_valid(floor));
    CHECK(dcdc::spawns_are_valid(floor));
    CHECK(dcdc::is_playable(floor));

    const Reachability reach = flood_from_entry(floor);
    CHECK(reach.at(floor.boss));
    for (const dcdc::Tile& tile : floor.mandatory) CHECK(reach.at(tile));
}

void test_sentinel_on_the_only_approach_blocks_the_boss() {
    // The boss at (4,2) has a single neighbour, (3,2), so a sentinel there seals the pocket.
    dcdc::Floor sealed;
    sealed.grid.rows = {"######", "#...##", "###..#", "######"};
    sealed.entry = dcdc::Tile{1, 1};
    sealed.boss = dcdc::Tile{4, 2};
    sealed.mandatory = {sealed.entry, sealed.boss};
    sealed.spawns.push_back(dcdc::Spawn{"sentinel", dcdc::Tile{3, 2}});

    CHECK(dcdc::spawns_are_valid(sealed)); // a free, walkable tile
    CHECK(!dcdc::is_playable(sealed));     // but it occupies the only step to the boss
    CHECK(!flood_from_entry(sealed).at(sealed.boss));

    // Opening (4,1) gives the boss a second approach, so the same sentinel no longer seals it.
    dcdc::Floor opened = sealed;
    opened.grid.rows = {"######", "#....#", "###..#", "######"};
    CHECK(dcdc::spawns_are_valid(opened));
    CHECK(dcdc::is_playable(opened));
    CHECK(flood_from_entry(opened).at(opened.boss));

    // Without the sentinel the sealed layout is also fine, proving the spawn is the cause.
    dcdc::Floor unguarded = sealed;
    unguarded.spawns.clear();
    CHECK(dcdc::is_playable(unguarded));
}

// --- Expedition: two-weapon combat, boss, exit and floor transitions -----------------

dcdc::Floor make_arena(const std::vector<std::string>& rows, dcdc::Tile entry, dcdc::Tile boss,
                       std::vector<dcdc::Spawn> spawns) {
    dcdc::Floor floor;
    floor.grid.rows = rows;
    floor.entry = entry;
    floor.boss = boss;
    floor.mandatory.push_back(entry);
    floor.mandatory.push_back(boss);
    floor.spawns = std::move(spawns);
    return floor;
}

dcdc::SimulationConfig expedition_config(const std::string& content_directory, std::uint64_t seed,
                                         unsigned participants) {
    dcdc::SimulationConfig config;
    config.content_directory = content_directory;
    config.seed = seed;
    config.scenario = dcdc::Scenario::expedition;
    config.participants = participants;
    return config;
}

std::unique_ptr<dcdc::Simulation> arena_simulation(const std::vector<dcdc::Floor>& floors,
                                                   const std::string& content_directory = std::string(),
                                                   std::uint64_t seed = 1, unsigned participants = 1,
                                                   dcdc::Id floor_count = dcdc::kExpeditionFloors) {
    dcdc::SimulationConfig config = expedition_config(
        content_directory.empty() ? g_content_directory : content_directory, seed, participants);
    config.floors = static_cast<unsigned>(floor_count);
    return dcdc::make_arena_simulation(config, floors);
}

const dcdc::ActorView* find_boss(const dcdc::GameView& view) {
    for (const dcdc::ActorView& actor : view.entities) {
        if (actor.boss) return &actor;
    }
    return nullptr;
}

int actor_hp(const dcdc::GameView& view, dcdc::Id id) {
    const dcdc::ActorView* actor = find_actor(view, id);
    return actor == nullptr ? 0 : actor->hp;
}

void test_attack_rules_and_weapon_switch() {
    const std::vector<dcdc::Floor> floors{make_arena({"########", "#......#", "########"}, {1, 1}, {6, 1},
                                                     {dcdc::Spawn{"sentinel", dcdc::Tile{4, 1}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});

    // Melee into an empty tile is a no-op and does not start the cadence.
    simulation->step({dcdc::AttackAt{1, 0}});
    dcdc::GameView view = simulation->view();
    CHECK_EQ(view.ticks_until_attack, 0u);
    CHECK_EQ(actor_hp(view, 2), 5);

    // Stationary and diagonal intents are invalid too.
    simulation->step({dcdc::AttackAt{0, 0}});
    simulation->step({dcdc::AttackAt{1, 1}});
    view = simulation->view();
    CHECK_EQ(view.ticks_until_attack, 0u);
    CHECK_EQ(actor_hp(view, 2), 5);

    // Slot 1 is the ranged weapon and reaches the sentinel on the same row.
    simulation->step({dcdc::SelectWeapon{1}});
    CHECK_EQ(simulation->view().active_weapon_slot, 1);
    simulation->step({dcdc::AttackAt{1, 0}});
    view = simulation->view();
    CHECK_EQ(actor_hp(view, 2), 1); // wand 2 + keen_edge 2
    CHECK_EQ(view.ticks_until_attack, 18u);
    const dcdc::ActorView* player = find_actor(view, 1);
    CHECK(player != nullptr);
    if (player) CHECK_EQ(player->hp, 10); // the sentinel is still out of reach

    // The cadence blocks an immediate follow-up.
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(actor_hp(simulation->view(), 2), 1);

    // An out-of-range slot is ignored and a valid one takes effect.
    simulation->step({dcdc::SelectWeapon{9}});
    CHECK_EQ(simulation->view().active_weapon_slot, 1);
    simulation->step({dcdc::SelectWeapon{0}});
    CHECK_EQ(simulation->view().active_weapon_slot, 0);
}

void test_ranged_attack_out_of_range_is_ignored() {
    const std::vector<dcdc::Floor> floors{make_arena({"#########", "#.......#", "#########"}, {1, 1}, {7, 1},
                                                     {dcdc::Spawn{"sentinel", dcdc::Tile{7, 1}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::SelectWeapon{1}});
    simulation->step({dcdc::AttackAt{1, 0}}); // distance 6 against a range of 5
    const dcdc::GameView view = simulation->view();
    CHECK_EQ(actor_hp(view, 2), 5);
    CHECK_EQ(view.ticks_until_attack, 0u);
}

void test_attack_cadence() {
    const std::vector<dcdc::Floor> floors{make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                                                     {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::AttackAt{1, 0}});
    dcdc::GameView view = simulation->view();
    CHECK_EQ(actor_hp(view, 2), 11); // blade 3 + keen_edge 2
    CHECK_EQ(view.ticks_until_attack, 12u);

    simulation->step({dcdc::AttackAt{1, 0}}); // still on cooldown
    CHECK_EQ(actor_hp(simulation->view(), 2), 11);

    advance(*simulation, 12);
    CHECK_EQ(simulation->view().ticks_until_attack, 0u);
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(actor_hp(simulation->view(), 2), 6);
}

void test_passive_bonus_changes_damage() {
    const std::string directory = "dcdc_no_passive_content";
    remove_directory(directory);
    if (!make_directory(directory)) {
        std::cerr << "engine_tests.cpp: cannot create " << directory << " for the passive check\n";
        ++g_failures;
        return;
    }
    write_text(directory + "/catalogue.json",
               "{\"version\":1,"
               "\"weapons\":[{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":3,\"range\":1,\"cooldown_ticks\":12}],"
               "\"actors\":["
               "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"]},"
               "{\"id\":\"warden\",\"kind\":\"enemy\",\"initial_hp\":16,\"attack_damage\":2,"
               "\"attack_range\":1,\"attack_cooldown_ticks\":45}]}");

    const std::vector<dcdc::Floor> floors{make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                                                     {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};

    const auto with_passive = arena_simulation(floors);
    with_passive->step({dcdc::SelectCharacter{"wanderer"}});
    with_passive->step({dcdc::AttackAt{1, 0}});

    const auto without_passive = arena_simulation(floors, directory);
    without_passive->step({dcdc::SelectCharacter{"wanderer"}});
    without_passive->step({dcdc::AttackAt{1, 0}});

    // Same weapon; the catalogue passive is the only difference.
    CHECK_EQ(actor_hp(with_passive->view(), 2), 11);
    CHECK_EQ(actor_hp(without_passive->view(), 2), 13);

    std::remove((directory + "/catalogue.json").c_str());
    remove_directory(directory);
}

void test_dead_enemy_does_not_act() {
    const std::vector<dcdc::Floor> floors{make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                                                     {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK(find_actor(simulation->view(), 2) == nullptr); // 5 damage removes the sentinel
    CHECK_EQ(simulation->view().player_health, 10);

    advance(*simulation, 300);
    const dcdc::GameView view = simulation->view();
    CHECK_EQ(view.player_health, 10);
    CHECK(find_actor(view, 2) == nullptr);
}

void test_exit_requires_boss_and_carries_player() {
    const std::vector<std::string> rows{"########", "#......#", "########"};
    const std::vector<dcdc::Floor> floors{
        make_arena(rows, {1, 1}, {6, 1}, {dcdc::Spawn{"warden", dcdc::Tile{5, 1}, true}}),
        make_arena(rows, {1, 1}, {6, 1}, {dcdc::Spawn{"warden", dcdc::Tile{5, 1}, true}})};
    const auto simulation = arena_simulation(floors, "", 3);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});

    // The exit stays locked before the first boss dies.
    simulation->step({dcdc::AdvanceFloor{}});
    CHECK_EQ(simulation->view().floor_id.value_or(0), 1);
    CHECK(!simulation->view().exit_available);

    simulation->step({dcdc::SetMovement{1, 0}});
    for (int tick = 0; tick < 300 && !simulation->view().exit_available; ++tick) {
        simulation->step({dcdc::AttackAt{1, 0}});
    }
    CHECK(simulation->view().exit_available);
    CHECK_EQ(simulation->view().floor_id.value_or(0), 1);

    const dcdc::GameView before = simulation->view();
    const int health_before = before.player_health;
    dcdc::Id highest = 0;
    for (const dcdc::ActorView& actor : before.entities) {
        if (actor.id > highest) highest = actor.id;
    }
    CHECK_EQ(before.weapons.size(), static_cast<std::size_t>(2));

    simulation->step({dcdc::SelectWeapon{1}});
    CHECK_EQ(simulation->view().active_weapon_slot, 1);
    simulation->step({dcdc::AdvanceFloor{}});

    const dcdc::GameView after = simulation->view();
    CHECK_EQ(after.floor_id.value_or(0), 2);
    CHECK_EQ(after.player_health, health_before);
    CHECK_EQ(after.active_weapon_slot, 1);
    CHECK_EQ(after.weapons.size(), static_cast<std::size_t>(2));
    CHECK(!after.exit_available);
    for (const dcdc::ActorView& actor : after.entities) {
        if (actor.kind == dcdc::ActorKind::player) continue;
        CHECK(actor.id > highest); // no identifier is reused inside the expedition
    }

    // The kept ranged weapon clears the second floor; its boss defeat is victory.
    for (int tick = 0; tick < 2000 && simulation->view().phase == dcdc::Phase::running; ++tick) {
        simulation->step({dcdc::AttackAt{1, 0}});
    }
    CHECK(simulation->view().phase == dcdc::Phase::victory);
}

// --- Inter-floor economy: defeat coins and the shop -------------------------------

// Defined with the profile fixtures further down; the economy checks walk the same arena.
std::vector<dcdc::Floor> boss_arena();
std::vector<dcdc::Floor> armor_arena();
std::vector<dcdc::Floor> weapon_arena();
void clear_boss_floor(dcdc::Simulation& simulation);

std::optional<unsigned> offer_price(const dcdc::GameView& view, const std::string& id) {
    for (const dcdc::ShopOfferView& offer : view.shop_offers) {
        if (offer.id == id) return offer.price;
    }
    return std::nullopt;
}

// Exact offer list and order; the shop publishes availability, never affordability.
bool offers_are(const dcdc::GameView& view,
                const std::vector<std::pair<std::string, unsigned>>& expected) {
    if (view.shop_offers.size() != expected.size()) return false;
    for (std::size_t index = 0; index < expected.size(); ++index) {
        if (view.shop_offers[index].id != expected[index].first) return false;
        if (view.shop_offers[index].price != expected[index].second) return false;
    }
    return true;
}

int boss_hp(const dcdc::GameView& view) {
    const dcdc::ActorView* boss = find_boss(view);
    return boss == nullptr ? 0 : boss->hp;
}

void test_coins_start_at_zero_and_each_defeat_pays_once() {
    // A sentinel next to the entry: the first blade hit defeats it.
    const std::vector<dcdc::Floor> floors{make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                                                     {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}}})};
    const auto simulation = arena_simulation(floors);
    CHECK_EQ(simulation->view().coins, 0u);
    CHECK(simulation->view().shop_offers.empty());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK_EQ(simulation->view().coins, 0u);

    simulation->step({dcdc::AttackAt{1, 0}});
    const dcdc::GameView paid = simulation->view();
    CHECK(find_actor(paid, 2) == nullptr);
    CHECK_EQ(paid.coins, 2u);

    // One award per defeat: the balance survives 300 further ticks unchanged.
    advance(*simulation, 300);
    CHECK_EQ(simulation->view().coins, 2u);
    // Only a boss opens the shop, so clearing ordinary enemies leaves it shut.
    CHECK(simulation->view().shop_offers.empty());
}

void test_boss_pays_five_and_coins_carry_across_floors() {
    const auto simulation = arena_simulation(boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK_EQ(simulation->view().coins, 0u);

    clear_boss_floor(*simulation);
    CHECK(simulation->view().exit_available);
    CHECK_EQ(simulation->view().coins, 5u);
    // Exactly once: the cleared floor keeps the balance at five.
    advance(*simulation, 120);
    CHECK_EQ(simulation->view().coins, 5u);

    simulation->step({dcdc::AdvanceFloor{}});
    const dcdc::GameView second = simulation->view();
    CHECK_EQ(second.floor_id.value_or(0), dcdc::Id{2});
    CHECK_EQ(second.coins, 5u); // carried, not reset by the transition
    CHECK(!second.exit_available);
    CHECK(second.shop_offers.empty()); // the shop belongs to the cleared floor-one window

    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);
    CHECK_EQ(simulation->view().coins, 10u);
    CHECK(simulation->view().shop_offers.empty()); // a finished run has no shop

    // Starting another run resets the balance.
    simulation->step({dcdc::ReturnToSelection{}});
    CHECK(simulation->view().phase == dcdc::Phase::selection);
    CHECK_EQ(simulation->view().coins, 0u);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK_EQ(simulation->view().coins, 0u);
    CHECK(simulation->view().shop_offers.empty());
}

void test_shop_sells_bandage_and_sharpen_once() {
    const auto simulation = arena_simulation(boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(simulation->view().shop_offers.empty()); // before the first boss the shop is shut
    // A purchase outside the window is ignored.
    simulation->step({dcdc::BuyOffer{"sharpen"}});
    CHECK_EQ(simulation->view().coins, 0u);
    CHECK(simulation->view().shop_offers.empty());

    clear_boss_floor(*simulation);
    const dcdc::GameView opened = simulation->view();
    CHECK(opened.exit_available);
    CHECK_EQ(opened.coins, 5u);
    CHECK(opened.player_health < 10); // the warden hit the player while it died
    CHECK(offers_are(opened,
                     {{"bandage", 4}, {"sharpen", 5}, {"hit_echo", 5}, {"spiked_vest", 6},
                      {"ashen_edge", 6}, {"focusing_lens", 6}, {"ember_staff", 6}}));

    // Bandage costs four and heals three, never above the starting maximum.
    simulation->step({dcdc::BuyOffer{"bandage"}});
    const dcdc::GameView healed = simulation->view();
    CHECK_EQ(healed.coins, 1u);
    CHECK_EQ(healed.player_health, std::min(10, opened.player_health + 3));
    // The bought offer is withdrawn; the rest stays offered although one coin cannot buy them.
    CHECK(offers_are(healed,
                     {{"sharpen", 5}, {"hit_echo", 5}, {"spiked_vest", 6}, {"ashen_edge", 6},
                      {"focusing_lens", 6}, {"ember_staff", 6}}));
    CHECK(offer_price(healed, "bandage") == std::nullopt);

    // Unaffordable, already-bought and unknown offers change nothing.
    simulation->step({dcdc::BuyOffer{"sharpen"}});
    simulation->step({dcdc::BuyOffer{"bandage"}});
    simulation->step({dcdc::BuyOffer{"elixir"}});
    simulation->step({dcdc::BuyOffer{"hit_echo"}});
    const dcdc::GameView refused = simulation->view();
    CHECK_EQ(refused.coins, 1u);
    CHECK_EQ(refused.player_health, healed.player_health);
    CHECK(offers_are(refused,
                     {{"sharpen", 5}, {"hit_echo", 5}, {"spiked_vest", 6}, {"ashen_edge", 6},
                      {"focusing_lens", 6}, {"ember_staff", 6}}));
}

void test_sharpen_adds_one_damage_for_the_rest_of_the_run() {
    // Control: the same two floors and route without a purchase.
    {
        const auto control = arena_simulation(boss_arena());
        control->step({dcdc::SelectCharacter{"wanderer"}});
        clear_boss_floor(*control);
        control->step({dcdc::AdvanceFloor{}});
        control->step({dcdc::AttackAt{1, 0}});
        CHECK_EQ(boss_hp(control->view()), 11); // warden 16 - (blade 3 + keen_edge 2)
    }

    const auto simulation = arena_simulation(boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    simulation->step({dcdc::BuyOffer{"sharpen"}});
    const dcdc::GameView bought = simulation->view();
    CHECK_EQ(bought.coins, 0u);
    // Sharpen is withdrawn; the missing-health bandage and the run-wide echo remain listed
    // but unaffordable.
    CHECK(offers_are(bought,
                     {{"bandage", 4}, {"hit_echo", 5}, {"spiked_vest", 6}, {"ashen_edge", 6},
                      {"focusing_lens", 6}, {"ember_staff", 6}}));
    // Each offer is bought once per shop: a repeat is a no-op, even if coins were there.
    simulation->step({dcdc::BuyOffer{"sharpen"}});
    CHECK_EQ(simulation->view().coins, 0u);
    CHECK(offers_are(simulation->view(),
                     {{"bandage", 4}, {"hit_echo", 5}, {"spiked_vest", 6}, {"ashen_edge", 6},
                      {"focusing_lens", 6}, {"ember_staff", 6}}));

    simulation->step({dcdc::AdvanceFloor{}});
    simulation->step({dcdc::AttackAt{1, 0}});
    // One point more than the control: the bonus is per hit and survives the floor change.
    CHECK_EQ(boss_hp(simulation->view()), 10);
}

// The shipped echo is part of the real shop: one purchase per run, installed on the live player
// through the production installer, carried across the floor change and active on both slots.
void test_hit_echo_is_bought_once_per_run_and_carries_across_floors() {
    const auto simulation = arena_simulation(boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    // Closed window: the offer does not exist and a purchase spends nothing.
    CHECK(offer_price(simulation->view(), "hit_echo") == std::nullopt);
    simulation->step({dcdc::BuyOffer{"hit_echo"}});
    CHECK_EQ(simulation->view().coins, 0u);

    clear_boss_floor(*simulation);
    const dcdc::GameView opened = simulation->view();
    CHECK_EQ(opened.coins, 5u);
    CHECK(offers_are(opened,
                     {{"bandage", 4}, {"sharpen", 5}, {"hit_echo", 5}, {"spiked_vest", 6},
                      {"ashen_edge", 6}, {"focusing_lens", 6}, {"ember_staff", 6}}));

    simulation->step({dcdc::BuyOffer{"hit_echo"}});
    const dcdc::GameView bought = simulation->view();
    CHECK_EQ(bought.coins, 0u); // price five, exactly the boss purse
    CHECK(offers_are(bought,
                     {{"bandage", 4}, {"sharpen", 5}, {"spiked_vest", 6}, {"ashen_edge", 6},
                      {"focusing_lens", 6}, {"ember_staff", 6}}));
    // A repeat purchase is invalid and spends nothing.
    simulation->step({dcdc::BuyOffer{"hit_echo"}});
    CHECK_EQ(simulation->view().coins, 0u);
    CHECK(offers_are(simulation->view(),
                     {{"bandage", 4}, {"sharpen", 5}, {"spiked_vest", 6}, {"ashen_edge", 6},
                      {"focusing_lens", 6}, {"ember_staff", 6}}));

    simulation->step({dcdc::AdvanceFloor{}});
    // The bought echo is never sold twice: the next window does not list it.
    CHECK(offer_price(simulation->view(), "hit_echo") == std::nullopt);
    // Blade 3 + keen_edge 2 + one echo 1 removes six, so exactly one instance is installed.
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(boss_hp(simulation->view()), 10);

    // The same carried instance applies to the ranged slot: wand 2 + keen_edge 2 + echo 1.
    simulation->step({dcdc::SelectWeapon{1}});
    advance(*simulation, 12);
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(boss_hp(simulation->view()), 5);
}

// A new run starts without the echo and offers it again in its own first window.
void test_hit_echo_resets_with_a_new_run() {
    const auto simulation = arena_simulation(boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    simulation->step({dcdc::BuyOffer{"hit_echo"}});
    CHECK_EQ(simulation->view().coins, 0u);
    simulation->step({dcdc::AdvanceFloor{}});
    // Finish the run first: returning to selection is only valid in a terminal phase.
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);

    simulation->step({dcdc::ReturnToSelection{}});
    CHECK(simulation->view().phase == dcdc::Phase::selection);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    // The fresh player owns no echo: blade 3 + keen_edge 2 removes five, not six.
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(boss_hp(simulation->view()), 11);
    // And the new run's first window sells it again.
    clear_boss_floor(*simulation);
    CHECK(offer_price(simulation->view(), "hit_echo") == 5u);
}

// The body armor is a real shop purchase: closed, unaffordable, unknown and playerless
// purchases are no-ops, and one accepted purchase auto-equips the single body item.
void test_spiked_vest_requires_open_shop_balance_and_player() {
    // boss_arena pays five coins: the offer is listed (availability never depends on the
    // balance) but six is unaffordable, so nothing is spent and nothing is equipped.
    const auto simulation = arena_simulation(boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(!simulation->view().armor);
    // Closed window: the offer does not exist and a purchase spends nothing.
    simulation->step({dcdc::BuyOffer{"spiked_vest"}});
    CHECK_EQ(simulation->view().coins, 0u);
    CHECK(!simulation->view().armor);

    clear_boss_floor(*simulation);
    const dcdc::GameView opened = simulation->view();
    CHECK_EQ(opened.coins, 5u);
    CHECK(offer_price(opened, "spiked_vest") == 6u);
    simulation->step({dcdc::BuyOffer{"spiked_vest"}}); // short by one coin
    CHECK_EQ(simulation->view().coins, 5u);
    CHECK(!simulation->view().armor);
    simulation->step({dcdc::BuyOffer{"chainmail"}}); // unknown offer
    CHECK_EQ(simulation->view().coins, 5u);
    CHECK(!simulation->view().armor);

    // Without a live player the armor is hidden and the purchase spends nothing.
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    dcdc::Run run = dcdc::start_run(1, 3, catalogue.actors.at("wanderer"), catalogue,
                                   armor_arena().front(), 2);
    run.world.entities.erase(run.player_id);
    run.floor_cleared = true;
    run.coins = 6;
    std::vector<dcdc::ShopOfferView> offers;
    dcdc::describe_shop(run, catalogue, offers);
    for (const dcdc::ShopOfferView& offer : offers) CHECK(offer.id != std::string("spiked_vest"));
    CHECK(!dcdc::buy_offer(run, catalogue, "spiked_vest"));
    CHECK_EQ(run.coins, 6u);
    CHECK(!run.loadout.armor);
}

// The equipped vest adds its catalogue flat modifier to every weapon slot and every floor:
// blade 3 + keen_edge 2 + spiked_plate 1 removes six from the warden (five without armor).
void test_spiked_vest_is_bought_once_and_carries_across_floors() {
    {
        const auto control = arena_simulation(armor_arena());
        control->step({dcdc::SelectCharacter{"wanderer"}});
        clear_boss_floor(*control);
        control->step({dcdc::AdvanceFloor{}});
        control->step({dcdc::AttackAt{1, 0}});
        CHECK_EQ(boss_hp(control->view()), 11); // warden 16 - (blade 3 + keen_edge 2)
    }

    const auto simulation = arena_simulation(armor_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(!simulation->view().armor); // the starting build stays unarmored
    clear_boss_floor(*simulation);

    const dcdc::GameView opened = simulation->view();
    CHECK_EQ(opened.coins, 7u); // sentinel 2 + boss 5
    CHECK(offers_are(opened,
                     {{"bandage", 4}, {"sharpen", 5}, {"hit_echo", 5}, {"spiked_vest", 6},
                      {"ashen_edge", 6}, {"focusing_lens", 6}, {"ember_staff", 6}}));

    simulation->step({dcdc::BuyOffer{"spiked_vest"}});
    const dcdc::GameView bought = simulation->view();
    CHECK_EQ(bought.coins, 1u);
    CHECK(bought.armor.has_value());
    if (bought.armor) {
        CHECK_EQ(bought.armor->item_id, 3u); // after the two starting weapon items
        CHECK_EQ(bought.armor->definition, std::string("spiked_vest"));
    }
    // The bought offer leaves the window and the body slot makes a repeat impossible.
    CHECK(offers_are(bought,
                     {{"bandage", 4}, {"sharpen", 5}, {"hit_echo", 5}, {"ashen_edge", 6},
                      {"focusing_lens", 6}, {"ember_staff", 6}}));
    simulation->step({dcdc::BuyOffer{"spiked_vest"}});
    CHECK_EQ(simulation->view().coins, 1u);
    CHECK(simulation->view().armor.has_value());

    simulation->step({dcdc::AdvanceFloor{}});
    const dcdc::GameView second = simulation->view();
    CHECK_EQ(second.floor_id.value_or(0), dcdc::Id{2});
    CHECK_EQ(second.coins, 1u);
    CHECK(second.shop_offers.empty());
    CHECK(second.armor.has_value());
    if (second.armor) CHECK_EQ(second.armor->item_id, 3u); // the same carried item

    // Melee slot: six removes. Without the vest the same hit removes five.
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(boss_hp(simulation->view()), 10);
    // Ranged slot: wand 2 + keen_edge 2 + spiked_plate 1 removes five.
    simulation->step({dcdc::SelectWeapon{1}});
    advance(*simulation, 18);
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(boss_hp(simulation->view()), 5);
}

// A fresh run starts unarmored, the offer returns in its first window, and a new run's item
// and effect allocators are independent of the finished one.
void test_spiked_vest_resets_with_a_new_run() {
    const auto simulation = arena_simulation(armor_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    simulation->step({dcdc::BuyOffer{"spiked_vest"}});
    CHECK(simulation->view().armor.has_value());
    simulation->step({dcdc::AdvanceFloor{}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);

    simulation->step({dcdc::ReturnToSelection{}});
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    const dcdc::GameView fresh = simulation->view();
    CHECK_EQ(fresh.coins, 0u);
    CHECK(!fresh.armor);
    // The new run's first window sells the vest again.
    clear_boss_floor(*simulation);
    CHECK(offer_price(simulation->view(), "spiked_vest") == 6u);
}

// Installed identities are run-local and monotonic: each starting weapon takes an item id,
// the body item takes the next one, and its modifier instance is allocated once and retained
// with the item across a floor change. A duplicate purchase consumes nothing.
void test_spiked_vest_identities_are_stable() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const std::vector<dcdc::Floor> floors = armor_arena();
    dcdc::Run run = dcdc::start_run(7, 11, catalogue.actors.at("wanderer"), catalogue,
                                   floors.front(), 2);
    CHECK(!run.loadout.armor);
    CHECK_EQ(run.next_item_id, 3u); // blade 1, wand 2
    run.floor_cleared = true;
    run.coins = 6;

    CHECK(dcdc::buy_offer(run, catalogue, "spiked_vest"));
    CHECK(run.loadout.armor.has_value());
    if (!run.loadout.armor) return;
    const dcdc::Id armor_item = run.loadout.armor->id;
    CHECK_EQ(armor_item, 3u);
    CHECK_EQ(run.next_item_id, 4u);
    CHECK_EQ(run.loadout.armor->modifier_instances.size(), static_cast<std::size_t>(1));
    if (run.loadout.armor->modifier_instances.empty()) return;
    const dcdc::Id effect_instance = run.loadout.armor->modifier_instances.front().instance_id;
    CHECK_EQ(effect_instance, 1u); // the shipped starting build installs no effect earlier

    CHECK(!dcdc::buy_offer(run, catalogue, "spiked_vest")); // one body item, one purchase
    CHECK_EQ(run.loadout.armor->id, armor_item);
    CHECK_EQ(run.loadout.armor->modifier_instances.front().instance_id, effect_instance);
    CHECK_EQ(run.coins, 0u);

    dcdc::advance_floor(run, catalogue, floors.back());
    CHECK(run.loadout.armor.has_value());
    CHECK_EQ(run.loadout.armor->id, armor_item);
    CHECK_EQ(run.loadout.armor->modifier_instances.front().instance_id, effect_instance);
    CHECK(run.next_effect_id > effect_instance); // the allocator never reuses an instance ID
}

// --- Passive item: focusing_lens -----------------------------------------------------

// The passive is a real shop purchase: one per run, appended with a run-local item identity
// and its 3/2 modifier installed once. Every weapon kind sees it while the fixed ability keeps
// exactly its catalogue damage.
// --- Loot drop and the second body armor ---------------------------------------------

// The seeded drop: one rare body item placed on a reachable free tile, reproducible from the
// run seed, with the catalogue restriction published beside it and no item identity allocated.
void test_loot_drop_is_seeded_and_published() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const dcdc::Floor floor = make_arena({"#######", "#.....#", "#######"}, {1, 1}, {5, 1}, {});
    auto place = [&catalogue, &floor](std::uint64_t seed) {
        return dcdc::start_run(1, seed, catalogue.actors.at("wanderer"), catalogue, floor, 2);
    };

    const dcdc::Run first = place(9);
    const dcdc::Run again = place(9);
    CHECK(first.loot.has_value());
    CHECK(again.loot.has_value());
    if (!first.loot || !again.loot) return;
    CHECK_EQ(first.loot->definition, std::string("duelist_coat"));
    CHECK_EQ(first.loot->rarity, std::string("rare"));
    CHECK(first.loot->characters == std::vector<std::string>{"wanderer"});
    CHECK_EQ(first.loot->tile.x, again.loot->tile.x);
    CHECK_EQ(first.loot->tile.y, again.loot->tile.y);
    CHECK(!dcdc::same_tile(first.loot->tile, floor.entry));
    CHECK(!dcdc::same_tile(first.loot->tile, floor.boss));
    CHECK(!dcdc::is_solid(floor.grid, first.loot->tile));
    CHECK_EQ(first.next_item_id, 3u); // the drop has no item identity until it is collected

    // The tile is the seeded draw: across seeds the candidate list selects different tiles.
    std::set<std::string> tiles;
    for (std::uint64_t seed = 1; seed <= 12; ++seed) {
        const dcdc::Run run = place(seed);
        if (run.loot) {
            tiles.insert(std::to_string(run.loot->tile.x) + "," + std::to_string(run.loot->tile.y));
        }
    }
    CHECK(tiles.size() > 1);
}

// A drop is collected only while the player stands on it; the pickup allocates its item identity,
// equips the rare body item and publishes both the empty drop and the armor.
void test_loot_pickup_uses_the_armor_path() {
    const std::vector<dcdc::Floor> floors{make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1}, {})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});

    const dcdc::GameView opened = simulation->view();
    CHECK(opened.loot.has_value());
    if (!opened.loot) return;
    CHECK_EQ(opened.loot->definition, std::string("duelist_coat"));
    CHECK_EQ(opened.loot->rarity, std::string("rare"));
    CHECK_EQ(opened.loot->x, 2);
    CHECK_EQ(opened.loot->y, 1);
    CHECK(!opened.armor);

    // Off the drop: the command is consumed but changes nothing.
    simulation->step({dcdc::PickUpLoot{}});
    CHECK(!simulation->view().armor);
    CHECK(simulation->view().loot.has_value());

    simulation->step({dcdc::SetMovement{1, 0}});
    advance(*simulation, 5); // one movement step: tick 6 lands on (2,1)
    CHECK_PLAYER_AT(simulation->view(), 2, 1);
    simulation->step({dcdc::PickUpLoot{}});

    const dcdc::GameView picked = simulation->view();
    CHECK(!picked.loot);
    CHECK(picked.armor.has_value());
    if (picked.armor) {
        CHECK_EQ(picked.armor->item_id, 3u);
        CHECK_EQ(picked.armor->definition, std::string("duelist_coat"));
        CHECK_EQ(picked.armor->rarity, std::string("rare"));
    }
    // Duplicate pickup: nothing is left to collect and a second request changes nothing.
    simulation->step({dcdc::PickUpLoot{}});
    CHECK(!simulation->view().loot);
}

// The engine enforces the catalogue restriction: a vanguard on the drop is refused, keeps the
// vest it already wears and leaves the drop in the world with no item ID allocated.
void test_loot_restriction_refuses_without_loss() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const dcdc::Floor floor = make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1}, {});
    dcdc::Run run = dcdc::start_run(1, 1, catalogue.actors.at("vanguard"), catalogue, floor, 2);
    CHECK(run.loot.has_value());
    if (!run.loot) return;

    dcdc::Item vest;
    vest.id = 90;
    vest.definition = "spiked_vest";
    vest.modifiers = {"spiked_plate"};
    CHECK(dcdc::equip_or_replace_armor(run.loadout, std::move(vest)));

    run.world.entities.at(run.player_id).position = run.loot->tile;
    const dcdc::Id next_item = run.next_item_id;
    CHECK(!dcdc::collect_loot(run, catalogue));
    CHECK(run.loot.has_value());
    CHECK_EQ(run.next_item_id, next_item);
    CHECK(run.loadout.armor.has_value());
    if (run.loadout.armor) CHECK_EQ(run.loadout.armor->definition, std::string("spiked_vest"));
}

// The loot path's one equipment choice: a collected coat replaces the bought common vest, the old
// item and its instances leave, and the rare 3/2 multiplier is part of the next floor's hit.
void test_loot_replaces_the_body_item_and_applies_on_the_next_floor() {
    const std::vector<dcdc::Floor> floors{
        make_arena({"#######", "#.....#", "#######"}, {1, 1}, {5, 1},
                   {dcdc::Spawn{"sentinel", {2, 1}}, dcdc::Spawn{"warden", {3, 1}, true}}),
        make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                   {dcdc::Spawn{"warden", {2, 1}, true}})};
    {
        const auto control = arena_simulation(floors);
        control->step({dcdc::SelectCharacter{"wanderer"}});
        clear_boss_floor(*control);
        control->step({dcdc::AdvanceFloor{}});
        control->step({dcdc::AttackAt{1, 0}});
        CHECK_EQ(boss_hp(control->view()), 11); // blade 3 + keen_edge 2
    }

    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    CHECK_EQ(simulation->view().coins, 7u);
    simulation->step({dcdc::BuyOffer{"spiked_vest"}});
    CHECK(simulation->view().armor.has_value());
    if (simulation->view().armor) CHECK_EQ(simulation->view().armor->item_id, 3u);

    // The boss blocks the only approach; after it falls, walk to the drop at (4,1).
    simulation->step({dcdc::SetMovement{1, 0}});
    for (int tick = 0; tick < 36; ++tick) {
        simulation->step({});
        const dcdc::GameView view = simulation->view();
        const dcdc::ActorView* player = view.player_id ? find_actor(view, *view.player_id) : nullptr;
        if (player && view.loot && player->x == view.loot->x && player->y == view.loot->y) break;
    }
    simulation->step({dcdc::PickUpLoot{}});

    const dcdc::GameView picked = simulation->view();
    CHECK(!picked.loot);
    CHECK(picked.armor.has_value());
    if (picked.armor) {
        CHECK_EQ(picked.armor->item_id, 4u); // after blade 1, wand 2 and the vest 3
        CHECK_EQ(picked.armor->definition, std::string("duelist_coat"));
        CHECK_EQ(picked.armor->rarity, std::string("rare"));
    }

    simulation->step({dcdc::AdvanceFloor{}});
    CHECK_EQ(simulation->view().floor_id.value_or(0), dcdc::Id{2});
    CHECK(!simulation->view().loot); // the drop belongs to floor one
    simulation->step({dcdc::AttackAt{1, 0}});
    // blade 3 + keen_edge 2 = 5, then the coat's 3/2 makes 7; the replaced vest's +1 is gone.
    CHECK_EQ(boss_hp(simulation->view()), 9);
}

void test_focusing_lens_is_bought_once_and_carries_across_floors() {
    // Control: no purchase. Blade 3 + keen_edge 2 removes five from the second-floor warden.
    {
        const auto control = arena_simulation(armor_arena());
        control->step({dcdc::SelectCharacter{"wanderer"}});
        clear_boss_floor(*control);
        control->step({dcdc::AdvanceFloor{}});
        control->step({dcdc::AttackAt{1, 0}});
        CHECK_EQ(boss_hp(control->view()), 11);
    }

    const auto simulation = arena_simulation(armor_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(simulation->view().acquired_passives.empty());
    // A purchase outside the window spends nothing and acquires nothing.
    simulation->step({dcdc::BuyOffer{"focusing_lens"}});
    CHECK_EQ(simulation->view().coins, 0u);
    CHECK(simulation->view().acquired_passives.empty());

    clear_boss_floor(*simulation);
    CHECK_EQ(simulation->view().coins, 7u);
    CHECK(offer_price(simulation->view(), "focusing_lens") == 6u);
    simulation->step({dcdc::BuyOffer{"focusing_lens"}});
    const dcdc::GameView bought = simulation->view();
    CHECK_EQ(bought.coins, 1u);
    CHECK_EQ(bought.acquired_passives.size(), static_cast<std::size_t>(1));
    if (bought.acquired_passives.size() == 1) {
        CHECK_EQ(bought.acquired_passives[0].item_id, 3u); // after the two starting weapons
        CHECK_EQ(bought.acquired_passives[0].definition, std::string("focusing_lens"));
    }
    CHECK(offer_price(bought, "focusing_lens") == std::nullopt);

    // A repeat is invalid and spends nothing; the owned definition is the authority.
    simulation->step({dcdc::BuyOffer{"focusing_lens"}});
    CHECK_EQ(simulation->view().coins, 1u);
    CHECK_EQ(simulation->view().acquired_passives.size(), static_cast<std::size_t>(1));

    simulation->step({dcdc::AdvanceFloor{}});
    CHECK_EQ(simulation->view().acquired_passives.size(), static_cast<std::size_t>(1));
    CHECK(offer_price(simulation->view(), "focusing_lens") == std::nullopt); // shop closed
    // Blade 3 + keen_edge 2 = 5, then the 3/2 multiplier: 7.
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(boss_hp(simulation->view()), 9);
    // Wand 2 + keen_edge 2 = 4, then 3/2: 6.
    simulation->step({dcdc::SelectWeapon{1}});
    advance(*simulation, 18);
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(boss_hp(simulation->view()), 3);
}

// Every rejection leaves the balance, both allocators and the loadout untouched, and a
// catalogue without the passive hides the offer.
void test_focusing_lens_rejections_allocate_nothing() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const std::vector<dcdc::Floor> floors = armor_arena();
    auto fresh = [&catalogue, &floors]() {
        dcdc::Run run = dcdc::start_run(1, 1, catalogue.actors.at("wanderer"), catalogue,
                                        floors.front(), 2);
        run.floor_cleared = true;
        return run;
    };

    // Closed window.
    {
        dcdc::Run run = fresh();
        run.floor_cleared = false;
        run.coins = 6;
        CHECK(!dcdc::buy_offer(run, catalogue, "focusing_lens"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK(run.loadout.passives.empty());
    }
    // Short balance, unknown offer and a catalogue without the passive.
    {
        dcdc::Run run = fresh();
        run.coins = 5;
        CHECK(!dcdc::buy_offer(run, catalogue, "focusing_lens"));
        CHECK_EQ(run.coins, 5u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK(!dcdc::buy_offer(run, catalogue, "monocle"));
        std::vector<dcdc::ShopOfferView> offers;
        dcdc::Catalogue bare = catalogue;
        bare.passives.erase("focusing_lens");
        dcdc::describe_shop(run, bare, offers);
        for (const dcdc::ShopOfferView& offer : offers) {
            CHECK(offer.id != std::string("focusing_lens"));
        }
        CHECK(!dcdc::buy_offer(run, bare, "focusing_lens"));
    }
    // Without a live player the offer is hidden and the purchase spends nothing.
    {
        dcdc::Run run = fresh();
        run.world.entities.erase(run.player_id);
        run.coins = 6;
        std::vector<dcdc::ShopOfferView> offers;
        dcdc::describe_shop(run, catalogue, offers);
        for (const dcdc::ShopOfferView& offer : offers) {
            CHECK(offer.id != std::string("focusing_lens"));
        }
        CHECK(!dcdc::buy_offer(run, catalogue, "focusing_lens"));
        CHECK_EQ(run.coins, 6u);
    }
    // The accepted purchase installs the modifier once with a run-local identity that survives
    // a floor change and never rerolls; a duplicate consumes nothing.
    {
        dcdc::Run run = fresh();
        run.coins = 6;
        CHECK(dcdc::buy_offer(run, catalogue, "focusing_lens"));
        CHECK_EQ(run.loadout.passives.size(), static_cast<std::size_t>(1));
        if (run.loadout.passives.size() != 1) return;
        const dcdc::Item& passive = run.loadout.passives.front();
        CHECK_EQ(passive.id, 3u);
        CHECK_EQ(passive.definition, std::string("focusing_lens"));
        CHECK_EQ(passive.modifier_instances.size(), static_cast<std::size_t>(1));
        if (passive.modifier_instances.empty()) return;
        CHECK_EQ(passive.modifier_instances.front().definition, std::string("blade_focus"));
        CHECK_EQ(passive.modifier_instances.front().instance_id, 1u);
        CHECK_EQ(passive.modifier_instances.front().owner, 3u); // item-owned, like a weapon
        CHECK_EQ(run.next_item_id, 4u);
        CHECK_EQ(run.next_effect_id, 2u);
        CHECK_EQ(run.coins, 0u);

        CHECK(!dcdc::buy_offer(run, catalogue, "focusing_lens"));
        CHECK_EQ(run.loadout.passives.size(), static_cast<std::size_t>(1));
        CHECK_EQ(run.next_item_id, 4u);

        // Funded duplicate: the shop is open and the player is alive, so the refusal proves the
        // ownership gate rather than a short balance. Coins, inventory and both allocators stay
        // exactly where the first purchase left them.
        run.coins = 6;
        const dcdc::Id owned_item = run.loadout.passives.front().id;
        const dcdc::Id owned_effect = run.loadout.passives.front().modifier_instances.front().instance_id;
        const dcdc::Id before_next_item = run.next_item_id;
        const dcdc::Id before_next_effect = run.next_effect_id;
        CHECK(!dcdc::buy_offer(run, catalogue, "focusing_lens"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.loadout.passives.size(), static_cast<std::size_t>(1));
        CHECK_EQ(run.loadout.passives.front().id, owned_item);
        CHECK_EQ(run.loadout.passives.front().modifier_instances.front().instance_id, owned_effect);
        CHECK_EQ(run.next_item_id, before_next_item);
        CHECK_EQ(run.next_effect_id, before_next_effect);
        run.coins = 0;

        dcdc::advance_floor(run, catalogue, floors.back());
        CHECK_EQ(run.loadout.passives.size(), static_cast<std::size_t>(1));
        CHECK_EQ(run.loadout.passives.front().id, 3u);
        CHECK_EQ(run.loadout.passives.front().modifier_instances.front().instance_id, 1u);
    }
}

// Floor one pays 13 coins (four sentinels and the boss), so both run-long purchases fit in one
// window; floor two holds two wardens for a primary and an arc root.
std::vector<dcdc::Floor> passive_magic_arena() {
    const std::vector<std::string> row{"#########", "#.......#", "#########"};
    const std::vector<std::string> pair{"#####", "#...#", "#...#", "#####"};
    return {make_arena(row, {1, 1}, {7, 1},
                       {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{3, 1}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{4, 1}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{5, 1}},
                        dcdc::Spawn{"warden", dcdc::Tile{6, 1}, true}}),
            make_arena(pair, {1, 1}, {3, 1},
                       {dcdc::Spawn{"warden", dcdc::Tile{3, 1}},
                        dcdc::Spawn{"warden", dcdc::Tile{2, 2}}})};
}

// One gathered build feeds both magic roots, so the 3/2 applies to each of them exactly once,
// while the character ability keeps its fixed catalogue damage.
void test_focusing_lens_applies_to_both_magic_roots() {
    const auto simulation = arena_simulation(passive_magic_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    CHECK_EQ(simulation->view().coins, 13u);
    simulation->step({dcdc::BuyOffer{"focusing_lens"}});
    CHECK_EQ(simulation->view().coins, 7u);
    // The staff replaces the active blade slot and carries no modifier of its own.
    simulation->step({dcdc::BuyOffer{"ember_staff"}});
    CHECK_EQ(simulation->view().coins, 1u);
    simulation->step({dcdc::AdvanceFloor{}});

    simulation->step({dcdc::AttackAt{1, 0}});
    const dcdc::GameView cast = simulation->view();
    // Staff 3 + keen_edge 2 = 5, then 3/2 = 7 for the primary and for the arc.
    CHECK_EQ(actor_hp(cast, 7), 9);
    CHECK_EQ(actor_hp(cast, 8), 9);

    // Sunder is fixed at 2 for each target inside radius 2, so the passive never scales it:
    // both wardens lose exactly two each, not three each from the 3/2 multiplier.
    const int before_ability = actor_hp(cast, 7) + actor_hp(cast, 8);
    simulation->step({dcdc::UseAbility{}});
    const dcdc::GameView ability = simulation->view();
    const int after_ability = actor_hp(ability, 7) + actor_hp(ability, 8);
    CHECK_EQ(before_ability - after_ability, 4);
}

// --- Rolled weapon: ashen_edge -------------------------------------------------------

// The roll is locked: the same seed and item ID always select the same pool entry, and the
// shipped vectors cover both entries. These values are documented in the weapon contract.
void test_weapon_roll_vectors_are_locked() {
    CHECK_EQ(dcdc::roll_modifier_index(1, 3, 2), static_cast<std::size_t>(1)); // blade_focus
    CHECK_EQ(dcdc::roll_modifier_index(4, 3, 2), static_cast<std::size_t>(0)); // whetted_edge
    CHECK_EQ(dcdc::roll_modifier_index(1, 4, 2), static_cast<std::size_t>(0));
    CHECK_EQ(dcdc::roll_modifier_index(2, 4, 2), static_cast<std::size_t>(1));
    CHECK_EQ(dcdc::roll_modifier_index(1, 3, 4), static_cast<std::size_t>(3));
    CHECK_EQ(dcdc::roll_modifier_index(1, 3, 2), dcdc::roll_modifier_index(1, 3, 2));
}

// The purchase replaces only the active slot, keeps the other slot and the selected index,
// publishes the item identity with its rolled modifier, and cannot happen twice.
void test_ashen_edge_replaces_only_the_active_slot() {
    const auto simulation = arena_simulation(armor_arena(), "", 1);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::SelectWeapon{1}}); // the slot choice is the whole interaction
    CHECK(offer_price(simulation->view(), "ashen_edge") == std::nullopt); // shop shut
    simulation->step({dcdc::BuyOffer{"ashen_edge"}});
    CHECK_EQ(simulation->view().coins, 0u);

    clear_boss_floor(*simulation);
    const dcdc::GameView opened = simulation->view();
    CHECK_EQ(opened.coins, 7u); // sentinel 2 + boss 5
    CHECK(offer_price(opened, "ashen_edge") == 6u);
    simulation->step({dcdc::BuyOffer{"ashen_edge"}});
    const dcdc::GameView bought = simulation->view();
    CHECK_EQ(bought.coins, 1u);
    CHECK_EQ(bought.active_weapon_slot, 1);
    CHECK_EQ(bought.weapons.size(), static_cast<std::size_t>(2));
    if (bought.weapons.size() == 2) {
        CHECK_EQ(bought.weapons[0].definition, std::string("blade")); // inactive slot kept
        CHECK_EQ(bought.weapons[0].item_id, 1u);
        CHECK(bought.weapons[0].modifiers.empty());
        CHECK_EQ(bought.weapons[1].definition, std::string("ashen_edge"));
        CHECK_EQ(bought.weapons[1].item_id, 3u); // after blade 1 and wand 2
        CHECK_EQ(bought.weapons[1].damage, 4);
        CHECK(bought.weapons[1].kind == dcdc::WeaponKind::melee);
        CHECK_EQ(bought.weapons[1].range, 1);
        CHECK_EQ(bought.weapons[1].cooldown_ticks, 12u);
        CHECK_EQ(bought.weapons[1].modifiers.size(), static_cast<std::size_t>(1));
        if (!bought.weapons[1].modifiers.empty()) {
            CHECK_EQ(bought.weapons[1].modifiers.front(), std::string("blade_focus"));
        }
    }
    // The held definition withdraws the offer; a repeat spends nothing and changes nothing.
    CHECK(offer_price(bought, "ashen_edge") == std::nullopt);
    simulation->step({dcdc::BuyOffer{"ashen_edge"}});
    CHECK_EQ(simulation->view().coins, 1u);
    CHECK_EQ(simulation->view().active_weapon_slot, 1);
}

// Flat sources add before the rolled multiplier: passive 2 + sharpen 1 + armor 1 + profile 1
// join base 4 to 9, then blade_focus (3/2) makes 13. The replaced blade contributes nothing,
// and both bought items keep their identities across floors.
void test_ashen_edge_flat_sources_apply_before_the_rolled_multiplier() {
    remove_profile();
    dcdc::commit_reward(kProfilePath,
                        dcdc::RewardGrant{"older-run", 1, dcdc::RewardKind::upgrade, "vigor"});
    dcdc::SimulationConfig config = expedition_config(g_content_directory, 1, 1);
    config.profile_path = kProfilePath;
    config.floors = 5;
    const auto simulation = dcdc::make_arena_simulation(config, weapon_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});

    clear_boss_floor(*simulation);                      // floor 1: 7 coins
    simulation->step({dcdc::BuyOffer{"sharpen"}});      // 2 coins, +1 flat for the run
    simulation->step({dcdc::AdvanceFloor{}});

    clear_boss_floor(*simulation);                      // floor 2: 7 coins
    simulation->step({dcdc::BuyOffer{"ashen_edge"}});   // item 3, seed 1 -> blade_focus
    simulation->step({dcdc::AdvanceFloor{}});

    clear_boss_floor(*simulation);                      // floor 3: 6 coins
    simulation->step({dcdc::BuyOffer{"spiked_vest"}});  // item 4, +1 flat
    simulation->step({dcdc::AdvanceFloor{}});

    clear_boss_floor(*simulation);                      // floor 4: 5 coins, unused
    simulation->step({dcdc::AdvanceFloor{}});           // floor 5 keeps the warden alive

    const dcdc::GameView armed = simulation->view();
    CHECK_EQ(armed.floor_id.value_or(0), dcdc::Id{5});
    CHECK_EQ(armed.coins, 5u);
    CHECK(armed.armor.has_value());
    if (armed.armor) CHECK_EQ(armed.armor->item_id, 4u);
    CHECK_EQ(armed.weapons.size(), static_cast<std::size_t>(2));
    if (armed.weapons.size() == 2) {
        CHECK_EQ(armed.weapons[0].definition, std::string("ashen_edge"));
        CHECK_EQ(armed.weapons[0].item_id, 3u);
        CHECK_EQ(armed.weapons[1].definition, std::string("wand"));
    }

    simulation->step({dcdc::AttackAt{1, 0}});
    // 4 + keen_edge 2 + sharpen 1 + spiked_plate 1 + vigor 1 = 9, then 9 * 3 / 2 = 13.
    CHECK_EQ(boss_hp(simulation->view()), 3);
    remove_profile();
}

// A controlled catalogue whose only purchasable weapon declares both the definition's own
// `modifiers` and a `roll_pool`; data/README.md documents both fields on one weapon.
std::string modifier_catalogue(const std::string& base) {
    const std::string weapon =
        "{\"id\":\"ashen_edge\",\"kind\":\"melee\",\"damage\":4,\"range\":1,\"cooldown_ticks\":12,"
        "\"modifiers\":[\"" + base + "\"],\"roll_pool\":[\"whetted_edge\"]}";
    return "{\"version\":1,"
           "\"modifiers\":["
           "{\"id\":\"blade_focus\",\"kind\":\"multiplier\",\"numerator\":3,\"denominator\":2},"
           "{\"id\":\"whetted_edge\",\"kind\":\"flat\",\"flat\":1}],"
           "\"weapons\":["
           "{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":3,\"range\":1,\"cooldown_ticks\":12},"
           "{\"id\":\"wand\",\"kind\":\"ranged\",\"damage\":2,\"range\":5,\"cooldown_ticks\":18}," +
           weapon +
           "],"
           "\"passives\":[{\"id\":\"keen_edge\",\"damage_bonus\":2}],"
           "\"actors\":["
           "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,"
           "\"weapons\":[\"blade\",\"wand\"],\"passives\":[\"keen_edge\"]},"
           "{\"id\":\"sentinel\",\"kind\":\"enemy\",\"initial_hp\":5,\"attack_damage\":1,"
           "\"attack_range\":1,\"attack_cooldown_ticks\":60},"
           "{\"id\":\"warden\",\"kind\":\"enemy\",\"initial_hp\":16,\"attack_damage\":2,"
           "\"attack_range\":1,\"attack_cooldown_ticks\":45}]}";
}

// A purchase keeps the definition's own modifiers and appends the one rolled entry, each
// installed exactly once with fresh monotonic instance IDs that a floor change preserves.
// Base blade_focus with a rolled whetted_edge measures (4 + keen_edge 2 + whetted 1) * 3/2 = 10;
// a definition naming whetted_edge in both lists measures the intentional stack 4 + 2 + 1 + 1 = 8
// with two distinct instances, so repeated references stay legal and separate.
void test_ashen_edge_keeps_its_definition_modifiers() {
    struct Case {
        const char* directory;
        const char* base;
        std::vector<std::string> modifiers;
        int remaining_boss_hp;
    };
    const std::vector<Case> cases{
        {"dcdc_modifier_roll_content", "blade_focus", {"blade_focus", "whetted_edge"}, 6},
        {"dcdc_modifier_stack_content", "whetted_edge", {"whetted_edge", "whetted_edge"}, 8},
    };

    for (const Case& entry : cases) {
        const std::string directory = entry.directory;
        std::remove((directory + "/catalogue.json").c_str());
        remove_directory(directory);
        if (!make_directory(directory)) {
            std::cerr << "engine_tests.cpp: cannot create " << directory << " for the modifier check\n";
            ++g_failures;
            continue;
        }
        write_text(directory + "/catalogue.json", modifier_catalogue(entry.base));

        // The accepted purchase allocates one item and one instance per installed modifier.
        const dcdc::Catalogue catalogue = dcdc::load_catalogue(directory);
        const std::vector<dcdc::Floor> floors = armor_arena();
        dcdc::Run run = dcdc::start_run(1, 1, catalogue.actors.at("wanderer"), catalogue,
                                        floors.front(), 2);
        run.floor_cleared = true;
        run.coins = 6;
        CHECK(dcdc::buy_offer(run, catalogue, "ashen_edge"));
        CHECK_EQ(run.coins, 0u);
        CHECK_EQ(run.next_item_id, 4u);
        CHECK_EQ(run.loadout.weapons[0]->id, 3u);
        CHECK(run.loadout.weapons[0]->modifiers == entry.modifiers);
        CHECK_EQ(run.loadout.weapons[0]->modifier_instances.size(), entry.modifiers.size());
        std::vector<dcdc::Id> instances;
        for (std::size_t index = 0; index < run.loadout.weapons[0]->modifier_instances.size(); ++index) {
            const dcdc::ModifierInstance& instance = run.loadout.weapons[0]->modifier_instances[index];
            CHECK_EQ(instance.definition, entry.modifiers[index]);
            CHECK_EQ(instance.owner, run.loadout.weapons[0]->id);
            instances.push_back(instance.instance_id);
        }
        CHECK_EQ(instances.size(), entry.modifiers.size()); // every instance exactly once
        const std::set<dcdc::Id> unique(instances.begin(), instances.end());
        CHECK_EQ(unique.size(), instances.size());
        for (std::size_t index = 1; index < instances.size(); ++index) {
            CHECK(instances[index] > instances[index - 1]); // monotonic, never reused
        }
        CHECK_EQ(run.next_effect_id, instances.back() + 1);

        dcdc::advance_floor(run, catalogue, floors.back());
        CHECK(run.loadout.weapons[0]->modifiers == entry.modifiers);
        CHECK_EQ(run.loadout.weapons[0]->modifier_instances.front().instance_id, instances.front());

        // The published record keeps the catalogue base and both modifiers; the measured hit
        // proves the whole build reaches the shipped damage path.
        const auto simulation = arena_simulation(armor_arena(), directory, 1);
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        clear_boss_floor(*simulation);
        CHECK(offer_price(simulation->view(), "ashen_edge") == 6u);
        simulation->step({dcdc::BuyOffer{"ashen_edge"}});
        const dcdc::GameView bought = simulation->view();
        CHECK_EQ(bought.weapons.size(), static_cast<std::size_t>(2));
        if (bought.weapons.size() == 2) {
            CHECK_EQ(bought.weapons[0].definition, std::string("ashen_edge"));
            CHECK_EQ(bought.weapons[0].damage, 4); // the catalogue base, unchanged
            CHECK(bought.weapons[0].modifiers == entry.modifiers);
            CHECK(bought.weapons[1].modifiers.empty());
        }
        simulation->step({dcdc::AdvanceFloor{}});
        simulation->step({dcdc::AttackAt{1, 0}});
        CHECK_EQ(boss_hp(simulation->view()), entry.remaining_boss_hp);

        std::remove((directory + "/catalogue.json").c_str());
        remove_directory(directory);
    }
}

// Every rejection leaves the balance, both allocators and the loadout untouched. A catalogue
// weapon without a roll pool cannot honour the offer and is not even listed.
void test_ashen_edge_rejections_allocate_nothing() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const std::vector<dcdc::Floor> floors = armor_arena();
    auto fresh = [&catalogue, &floors]() {
        dcdc::Run run = dcdc::start_run(1, 1, catalogue.actors.at("wanderer"), catalogue,
                                        floors.front(), 2);
        run.floor_cleared = true;
        return run;
    };

    // Closed window.
    {
        dcdc::Run run = fresh();
        run.floor_cleared = false;
        run.coins = 6;
        CHECK(!dcdc::buy_offer(run, catalogue, "ashen_edge"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK_EQ(run.next_effect_id, 1u);
    }
    // Short balance.
    {
        dcdc::Run run = fresh();
        run.coins = 5;
        CHECK(!dcdc::buy_offer(run, catalogue, "ashen_edge"));
        CHECK_EQ(run.coins, 5u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK_EQ(run.next_effect_id, 1u);
        CHECK_EQ(run.loadout.weapons[0]->definition, std::string("blade"));
    }
    // Replacing an empty active slot is not a purchase.
    {
        dcdc::Run run = fresh();
        run.coins = 6;
        run.loadout.weapons[run.loadout.active_slot].reset();
        CHECK(!dcdc::buy_offer(run, catalogue, "ashen_edge"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK_EQ(run.next_effect_id, 1u);
    }
    // Without a live player the offer is hidden, not merely refused.
    {
        dcdc::Run run = fresh();
        run.coins = 6;
        run.world.entities.erase(run.player_id);
        std::vector<dcdc::ShopOfferView> offers;
        dcdc::describe_shop(run, catalogue, offers);
        for (const dcdc::ShopOfferView& offer : offers) {
            CHECK(offer.id != std::string("ashen_edge"));
        }
        CHECK(!dcdc::buy_offer(run, catalogue, "ashen_edge"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK_EQ(run.next_effect_id, 1u);
    }
    // A weapon without a roll pool is neither offered nor sold as a rolled weapon.
    {
        dcdc::Catalogue bare = catalogue;
        bare.weapons.at("ashen_edge").roll_pool.clear();
        dcdc::Run run = fresh();
        run.coins = 6;
        std::vector<dcdc::ShopOfferView> offers;
        dcdc::describe_shop(run, bare, offers);
        for (const dcdc::ShopOfferView& offer : offers) {
            CHECK(offer.id != std::string("ashen_edge"));
        }
        CHECK(!dcdc::buy_offer(run, bare, "ashen_edge"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK_EQ(run.next_effect_id, 1u);
    }
    // An accepted purchase takes exactly one item and one effect ID; a repeat is refused and
    // the carried item keeps both identities across the floor change.
    {
        dcdc::Run run = fresh();
        run.coins = 6;
        CHECK(dcdc::buy_offer(run, catalogue, "ashen_edge"));
        CHECK_EQ(run.coins, 0u);
        CHECK_EQ(run.next_item_id, 4u);
        CHECK_EQ(run.next_effect_id, 2u); // the starting build installs no effect
        CHECK_EQ(run.loadout.weapons[0]->id, 3u);
        CHECK_EQ(run.loadout.weapons[0]->modifier_instances.size(), static_cast<std::size_t>(1));
        const dcdc::Id item = run.loadout.weapons[0]->id;
        const dcdc::Id effect = run.loadout.weapons[0]->modifier_instances.at(0).instance_id;
        CHECK(!dcdc::buy_offer(run, catalogue, "ashen_edge"));
        CHECK_EQ(run.coins, 0u);
        CHECK_EQ(run.next_item_id, 4u);
        CHECK_EQ(run.next_effect_id, 2u);
        CHECK_EQ(run.loadout.weapons[0]->id, item);
        CHECK_EQ(run.loadout.weapons[0]->modifier_instances.at(0).instance_id, effect);

        dcdc::advance_floor(run, catalogue, floors.back());
        CHECK_EQ(run.loadout.weapons[0]->id, item);
        CHECK_EQ(run.loadout.weapons[0]->modifiers.size(), static_cast<std::size_t>(1));
        if (!run.loadout.weapons[0]->modifiers.empty()) {
            // The stored roll travels with the item: describing or changing floors never rerolls.
            CHECK_EQ(run.loadout.weapons[0]->modifiers.front(), std::string("blade_focus"));
        }
        CHECK_EQ(run.loadout.weapons[0]->modifier_instances.at(0).instance_id, effect);
        CHECK_EQ(run.loadout.weapons[1]->definition, std::string("wand"));
    }
}

// A new run restores the starting loadout, item IDs and the offer.
void test_ashen_edge_resets_with_a_new_run() {
    const auto simulation = arena_simulation(armor_arena(), "", 1);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    simulation->step({dcdc::BuyOffer{"ashen_edge"}});
    CHECK_EQ(simulation->view().weapons.at(0).definition, std::string("ashen_edge"));
    simulation->step({dcdc::AdvanceFloor{}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);

    simulation->step({dcdc::ReturnToSelection{}});
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    const dcdc::GameView fresh = simulation->view();
    CHECK_EQ(fresh.weapons.size(), static_cast<std::size_t>(2));
    if (fresh.weapons.size() == 2) {
        CHECK_EQ(fresh.weapons[0].definition, std::string("blade"));
        CHECK_EQ(fresh.weapons[0].item_id, 1u);
        CHECK_EQ(fresh.weapons[1].definition, std::string("wand"));
        CHECK_EQ(fresh.weapons[1].item_id, 2u);
    }
    clear_boss_floor(*simulation);
    CHECK(offer_price(simulation->view(), "ashen_edge") == 6u);
}

// --- Magic weapon: ember_staff -------------------------------------------------------

// One controlled catalogue: the staff, the wand control and keen_edge 2, so every measured hit
// is base + passives on both roots.
std::string magic_catalogue(const std::string& second_weapon) {
    return "{\"version\":1,"
           "\"weapons\":["
           "{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":3,\"range\":1,\"cooldown_ticks\":12},"
           "{\"id\":\"ember_staff\",\"kind\":\"magic\",\"damage\":3,\"range\":4,"
           "\"cooldown_ticks\":24},"
           "{\"id\":\"wand\",\"kind\":\"ranged\",\"damage\":2,\"range\":5,"
           "\"cooldown_ticks\":18}],"
           "\"passives\":[{\"id\":\"keen_edge\",\"damage_bonus\":2}],"
           "\"actors\":["
           "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,"
           "\"weapons\":[\"blade\",\"" + second_weapon + "\"],\"passives\":[\"keen_edge\"]},"
           "{\"id\":\"sentinel\",\"kind\":\"enemy\",\"initial_hp\":5,\"attack_damage\":1,"
           "\"attack_range\":1,\"attack_cooldown_ticks\":60},"
           "{\"id\":\"warden\",\"kind\":\"enemy\",\"initial_hp\":16,\"attack_damage\":1,"
           "\"attack_range\":1,\"attack_cooldown_ticks\":45}]}";
}

// The same catalogue with the echo installed on the player and two 6-health targets: the echo's
// one point per root decides whether each root removes 6 or 5.
std::string magic_echo_catalogue() {
    return "{\"version\":1,"
           "\"triggers\":[{\"id\":\"hit_echo\",\"event\":\"hit_dealt\","
           "\"target\":\"event_target\",\"damage\":1}],"
           "\"weapons\":["
           "{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":3,\"range\":1,\"cooldown_ticks\":12},"
           "{\"id\":\"ember_staff\",\"kind\":\"magic\",\"damage\":3,\"range\":4,"
           "\"cooldown_ticks\":24}],"
           "\"passives\":[{\"id\":\"keen_edge\",\"damage_bonus\":2}],"
           "\"actors\":["
           "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,"
           "\"weapons\":[\"blade\",\"ember_staff\"],\"passives\":[\"keen_edge\"],"
           "\"triggers\":[\"hit_echo\"]},"
           "{\"id\":\"sentinel\",\"kind\":\"enemy\",\"initial_hp\":6,\"attack_damage\":1,"
           "\"attack_range\":1,\"attack_cooldown_ticks\":600},"
           "{\"id\":\"warden\",\"kind\":\"enemy\",\"initial_hp\":6,\"attack_damage\":1,"
           "\"attack_range\":1,\"attack_cooldown_ticks\":600}]}";
}

// Write a controlled catalogue into this test's own scratch directory and load it. False means
// the directory could not be created; the caller then skips instead of loading shipped content.
bool load_magic_catalogue(const std::string& directory, const std::string& json,
                          dcdc::Catalogue* out) {
    std::remove((directory + "/catalogue.json").c_str());
    remove_directory(directory);
    if (!make_directory(directory)) {
        std::cerr << "engine_tests.cpp: cannot create " << directory << " for the magic check\n";
        ++g_failures;
        return false;
    }
    write_text(directory + "/catalogue.json", json);
    *out = dcdc::load_catalogue(directory);
    return true;
}

void remove_magic_catalogue(const std::string& directory) {
    std::remove((directory + "/catalogue.json").c_str());
    remove_directory(directory);
}

// Player (1,1); a clear four-tile ray along row one; the far arc candidate sits behind the wall
// at (6,1), two Manhattan tiles from a primary at (5,1).
std::vector<dcdc::Floor> magic_pair_arena(const std::vector<dcdc::Spawn>& spawns) {
    const std::vector<std::string> rows{"#########", "#.....#.#", "#.......#", "#.......#",
                                        "#########"};
    return {make_arena(rows, {1, 1}, {7, 1}, spawns)};
}

// The cast: the ranged ray primary resolves first, then one arc to the nearest other live enemy
// within two Manhattan tiles. The wall at (6,1) does not stop the arc, and the one gathered
// build (keen_edge 2) reaches both roots.
void test_ember_staff_chain_cast_through_a_wall() {
    const std::string directory = "dcdc_magic_chain_content";
    dcdc::Catalogue catalogue;
    if (!load_magic_catalogue(directory, magic_catalogue("ember_staff"), &catalogue)) return;
    const auto simulation = arena_simulation(
        magic_pair_arena({dcdc::Spawn{"sentinel", dcdc::Tile{5, 1}},
                          dcdc::Spawn{"warden", dcdc::Tile{7, 1}}}),
        directory);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::SelectWeapon{1}});
    const dcdc::GameView armed = simulation->view();
    CHECK(armed.active_weapon_slot == 1);
    CHECK_EQ(armed.weapons.size(), static_cast<std::size_t>(2));
    if (armed.weapons.size() == 2) {
        CHECK(armed.weapons[1].kind == dcdc::WeaponKind::magic);
        CHECK_EQ(armed.weapons[1].definition, std::string("ember_staff"));
        CHECK_EQ(armed.weapons[1].damage, 3);
        CHECK_EQ(armed.weapons[1].range, 4);
        CHECK_EQ(armed.weapons[1].cooldown_ticks, 24u);
    }

    simulation->step({dcdc::AttackAt{1, 0}});
    const dcdc::GameView cast = simulation->view();
    CHECK(find_actor(cast, 2) == nullptr); // sentinel 5 - (base 3 + keen_edge 2)
    const dcdc::ActorView* arc = find_actor(cast, 3);
    CHECK(arc != nullptr);
    if (arc != nullptr) CHECK_EQ(arc->hp, 11); // 16 - 5, through the wall
    CHECK_EQ(cast.coins, 2u);
    CHECK_EQ(cast.ticks_until_attack, 24u); // one cast, one cadence

    // Only the ACTIVE slot casts: the staff equipped in slot 1 does nothing while the blade in
    // slot 0 strikes the adjacent sentinel, and the distant warden keeps every point.
    {
        const std::vector<std::string> rows{"#######", "#.....#", "#######"};
        const auto blade = arena_simulation(
            {make_arena(rows, {1, 1}, {4, 1}, {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}},
                                                dcdc::Spawn{"warden", dcdc::Tile{4, 1}}})},
            directory);
        blade->step({dcdc::SelectCharacter{"wanderer"}});
        blade->step({dcdc::AttackAt{1, 0}});
        const dcdc::GameView view = blade->view();
        CHECK(find_actor(view, 2) == nullptr); // blade 3 + keen_edge 2
        const dcdc::ActorView* far = find_actor(view, 3);
        CHECK(far != nullptr && far->hp == 16);
        CHECK_EQ(view.ticks_until_attack, 12u); // the blade cadence, not the staff's
    }

    // Control: the ranged wand stops at the first enemy on the same map and never arcs.
    const std::string wand_directory = "dcdc_magic_wand_content";
    if (load_magic_catalogue(wand_directory, magic_catalogue("wand"), &catalogue)) {
        const auto control = arena_simulation(
            magic_pair_arena({dcdc::Spawn{"sentinel", dcdc::Tile{5, 1}},
                              dcdc::Spawn{"warden", dcdc::Tile{7, 1}}}),
            wand_directory);
        control->step({dcdc::SelectCharacter{"wanderer"}});
        control->step({dcdc::SelectWeapon{1}});
        control->step({dcdc::AttackAt{1, 0}});
        const dcdc::GameView wand = control->view();
        const dcdc::ActorView* sentinel = find_actor(wand, 2);
        const dcdc::ActorView* untouched = find_actor(wand, 3);
        CHECK(sentinel != nullptr && sentinel->hp == 1); // wand 2 + keen_edge 2
        CHECK(untouched != nullptr && untouched->hp == 16);
        CHECK_EQ(wand.ticks_until_attack, 18u);
        remove_magic_catalogue(wand_directory);
    }
    remove_magic_catalogue(directory);
}

// Arc selection: nearest first, ties by ascending entity ID, walls ignored, caster and dead
// entities excluded. The ordered pair is [primary, arc], never a global ascending pass.
void test_ember_staff_arc_choice_is_nearest_then_id() {
    const std::string directory = "dcdc_magic_target_content";
    dcdc::Catalogue catalogue;
    if (!load_magic_catalogue(directory, magic_catalogue("ember_staff"), &catalogue)) return;

    // Two candidates at Manhattan 2 from the primary: the lower entity ID wins the tie.
    {
        const auto simulation = arena_simulation(
            magic_pair_arena({dcdc::Spawn{"sentinel", dcdc::Tile{5, 1}},
                              dcdc::Spawn{"warden", dcdc::Tile{5, 3}},  // id 3
                              dcdc::Spawn{"warden", dcdc::Tile{7, 1}}}), // id 4, same distance
            directory);
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        simulation->step({dcdc::SelectWeapon{1}});
        simulation->step({dcdc::AttackAt{1, 0}});
        const dcdc::GameView view = simulation->view();
        const dcdc::ActorView* tied = find_actor(view, 3);
        const dcdc::ActorView* other = find_actor(view, 4);
        CHECK(tied != nullptr && tied->hp == 11);
        CHECK(other != nullptr && other->hp == 16);
    }
    // A nearer enemy wins even when it carries the higher entity ID.
    {
        const auto simulation = arena_simulation(
            magic_pair_arena({dcdc::Spawn{"sentinel", dcdc::Tile{5, 1}},
                              dcdc::Spawn{"warden", dcdc::Tile{5, 3}},  // id 3, distance 2
                              dcdc::Spawn{"warden", dcdc::Tile{5, 2}}}), // id 4, distance 1
            directory);
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        simulation->step({dcdc::SelectWeapon{1}});
        simulation->step({dcdc::AttackAt{1, 0}});
        const dcdc::GameView view = simulation->view();
        const dcdc::ActorView* near = find_actor(view, 4);
        const dcdc::ActorView* far = find_actor(view, 3);
        CHECK(near != nullptr && near->hp == 11);
        CHECK(far != nullptr && far->hp == 16);
    }
    // The helper's ordered pair puts the primary first although the arc has the lower ID, and a
    // dead arc, a dead primary or the caster itself is never selected.
    {
        const std::vector<dcdc::Floor> floors =
            magic_pair_arena({dcdc::Spawn{"warden", dcdc::Tile{5, 2}},   // id 2, the arc
                              dcdc::Spawn{"sentinel", dcdc::Tile{5, 1}}}); // id 3, the primary
        dcdc::Run run = dcdc::start_run(1, 1, catalogue.actors.at("wanderer"), catalogue,
                                        floors.front());
        const std::vector<dcdc::Id> chain = dcdc::chain_targets(run.world, run.player_id, 3, 2);
        CHECK_EQ(chain.size(), static_cast<std::size_t>(2));
        if (chain.size() == 2) {
            CHECK_EQ(chain[0], 3u);
            CHECK_EQ(chain[1], 2u);
        }
        run.world.entities.at(2).hp = 0;
        CHECK_EQ(dcdc::chain_targets(run.world, run.player_id, 3, 2).size(),
                 static_cast<std::size_t>(1));
        run.world.entities.at(2).hp = 16;
        CHECK_EQ(dcdc::chain_targets(run.world, 2, 3, 2).size(), static_cast<std::size_t>(1));
        run.world.entities.at(3).hp = 0;
        CHECK(dcdc::chain_targets(run.world, run.player_id, 3, 2).empty());
    }
    remove_magic_catalogue(directory);
}

// Each root is its own resolve_effects call, so the echo fires once per root: 3 + keen_edge 2 +
// hit_echo 1 = 6 defeats both 6-health targets, the arc defeat pays its coins and the arc boss
// defeat opens the exit.
void test_ember_staff_roots_fire_triggers_and_clear_the_boss() {
    const std::string directory = "dcdc_magic_roots_content";
    dcdc::Catalogue catalogue;
    if (!load_magic_catalogue(directory, magic_echo_catalogue(), &catalogue)) return;
    const auto simulation = arena_simulation(
        magic_pair_arena({dcdc::Spawn{"sentinel", dcdc::Tile{5, 1}},
                          dcdc::Spawn{"warden", dcdc::Tile{7, 1}, true}}),
        directory);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::SelectWeapon{1}});
    simulation->step({dcdc::AttackAt{1, 0}});
    const dcdc::GameView view = simulation->view();
    CHECK(find_actor(view, 2) == nullptr);
    CHECK(find_actor(view, 3) == nullptr);
    CHECK_EQ(view.coins, 7u); // sentinel 2 + boss 5
    CHECK(view.exit_available);
    CHECK_EQ(view.ticks_until_attack, 24u);
    remove_magic_catalogue(directory);
}

// Three short floors with the real shop: floor one pays seven coins and buys sharpen, floor two
// pays five more and buys the staff into the active ranged slot, and the first staff cast on
// floor three removes 3 + keen_edge 2 + sharpen 1 = 6 from the adjacent warden.
std::vector<dcdc::Floor> magic_purchase_arena() {
    const std::vector<std::string> rows{"######", "#....#", "######"};
    return {make_arena(rows, {1, 1}, {4, 1},
                       {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{3, 1}, true}}),
            make_arena(rows, {1, 1}, {4, 1}, {dcdc::Spawn{"sentinel", dcdc::Tile{3, 1}, true}}),
            make_arena(rows, {1, 1}, {4, 1}, {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};
}

void test_ember_staff_purchase_route_applies_sharpen() {
    const auto simulation = arena_simulation(magic_purchase_arena(), "", 1, 1, 3);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    CHECK_EQ(simulation->view().coins, 7u);
    simulation->step({dcdc::BuyOffer{"sharpen"}});
    CHECK_EQ(simulation->view().coins, 2u);
    simulation->step({dcdc::AdvanceFloor{}});
    clear_boss_floor(*simulation);
    CHECK_EQ(simulation->view().coins, 7u);
    simulation->step({dcdc::SelectWeapon{1}});
    CHECK(offer_price(simulation->view(), "ember_staff") == 6u);
    simulation->step({dcdc::BuyOffer{"ember_staff"}});
    const dcdc::GameView armed = simulation->view();
    CHECK_EQ(armed.coins, 1u);
    CHECK_EQ(armed.active_weapon_slot, 1);
    CHECK_EQ(armed.weapons.size(), static_cast<std::size_t>(2));
    if (armed.weapons.size() == 2) {
        CHECK_EQ(armed.weapons[0].definition, std::string("blade"));
        CHECK_EQ(armed.weapons[1].definition, std::string("ember_staff"));
        CHECK_EQ(armed.weapons[1].item_id, 3u);
        CHECK_EQ(armed.weapons[1].damage, 3);
        CHECK_EQ(armed.weapons[1].range, 4);
        CHECK_EQ(armed.weapons[1].cooldown_ticks, 24u);
        CHECK(armed.weapons[1].kind == dcdc::WeaponKind::magic);
        CHECK(armed.weapons[1].modifiers.empty());
    }
    simulation->step({dcdc::AdvanceFloor{}});
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(boss_hp(simulation->view()), 10); // 16 - (3 + 2 + 1)
    CHECK_EQ(simulation->view().ticks_until_attack, 24u);
}

// The shipped staff offer: price 6, listed last, bought into the ACTIVE slot with no roll, and
// one run-scoped ledger shared with ashen_edge refuses every later rebuy across floors.
void test_ember_staff_shop_offer_and_ledger() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    CHECK_EQ(catalogue.weapons.size(), static_cast<std::size_t>(4));
    const dcdc::WeaponDefinition& staff = catalogue.weapons.at("ember_staff");
    CHECK(staff.kind == dcdc::WeaponKind::magic);
    CHECK_EQ(staff.damage, 3);
    CHECK_EQ(staff.range, 4);
    CHECK_EQ(staff.cooldown_ticks, 24u);
    CHECK(staff.roll_pool.empty());

    const std::vector<dcdc::Floor> floors = armor_arena();
    dcdc::Run run = dcdc::start_run(1, 1, catalogue.actors.at("wanderer"), catalogue,
                                    floors.front(), 2);
    run.floor_cleared = true;
    run.coins = 12;
    std::vector<dcdc::ShopOfferView> offers;
    dcdc::describe_shop(run, catalogue, offers);
    CHECK(!offers.empty());
    if (!offers.empty()) {
        CHECK_EQ(offers.back().id, std::string("ember_staff"));
        CHECK_EQ(offers.back().price, 6u);
    }

    // The slot choice is the whole interaction: the active slot is replaced, the other item is
    // untouched and the staff installs no modifier instance because it declares no pool.
    run.loadout.active_slot = 1;
    CHECK(dcdc::buy_offer(run, catalogue, "ember_staff"));
    CHECK_EQ(run.coins, 6u);
    CHECK_EQ(run.next_item_id, 4u);
    CHECK_EQ(run.loadout.weapons[1]->id, 3u);
    CHECK_EQ(run.loadout.weapons[1]->definition, std::string("ember_staff"));
    CHECK(run.loadout.weapons[1]->modifiers.empty());
    CHECK(run.loadout.weapons[1]->modifier_instances.empty());
    CHECK_EQ(run.loadout.weapons[0]->definition, std::string("blade"));
    CHECK(run.loadout.weapons[0]->id == 1u);
    CHECK(run.purchased_weapons == std::vector<std::string>{"ember_staff"});

    // A replacement by the other weapon offer keeps the ledger closed for the whole run, also
    // after the floor change; a refused rebuy allocates nothing and spends nothing.
    CHECK(dcdc::buy_offer(run, catalogue, "ashen_edge"));
    CHECK_EQ(run.loadout.weapons[1]->definition, std::string("ashen_edge"));
    const dcdc::Id item_after = run.next_item_id;
    const unsigned coins_after = run.coins;
    dcdc::advance_floor(run, catalogue, floors.back());
    run.floor_cleared = true;
    dcdc::describe_shop(run, catalogue, offers);
    for (const dcdc::ShopOfferView& offer : offers) {
        CHECK(offer.id != std::string("ember_staff"));
        CHECK(offer.id != std::string("ashen_edge"));
    }
    CHECK(!dcdc::buy_offer(run, catalogue, "ember_staff"));
    CHECK_EQ(run.coins, coins_after);
    CHECK_EQ(run.next_item_id, item_after);
}

// Every rejection leaves the balance, both allocators and the loadout untouched, and an absent
// catalogue definition hides the offer entirely.
void test_ember_staff_rejections_allocate_nothing() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const std::vector<dcdc::Floor> floors = armor_arena();
    auto fresh = [&catalogue, &floors]() {
        dcdc::Run run = dcdc::start_run(1, 1, catalogue.actors.at("wanderer"), catalogue,
                                        floors.front(), 2);
        run.floor_cleared = true;
        return run;
    };

    // Closed window.
    {
        dcdc::Run run = fresh();
        run.floor_cleared = false;
        run.coins = 6;
        CHECK(!dcdc::buy_offer(run, catalogue, "ember_staff"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK_EQ(run.next_effect_id, 1u);
    }
    // Short balance.
    {
        dcdc::Run run = fresh();
        run.coins = 5;
        CHECK(!dcdc::buy_offer(run, catalogue, "ember_staff"));
        CHECK_EQ(run.coins, 5u);
        CHECK_EQ(run.next_item_id, 3u);
        CHECK_EQ(run.loadout.weapons[0]->definition, std::string("blade"));
    }
    // Replacing an empty active slot is not a purchase.
    {
        dcdc::Run run = fresh();
        run.coins = 6;
        run.loadout.weapons[run.loadout.active_slot].reset();
        CHECK(!dcdc::buy_offer(run, catalogue, "ember_staff"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
    }
    // Without a live player the offer is hidden, not merely refused.
    {
        dcdc::Run run = fresh();
        run.coins = 6;
        run.world.entities.erase(run.player_id);
        std::vector<dcdc::ShopOfferView> offers;
        dcdc::describe_shop(run, catalogue, offers);
        for (const dcdc::ShopOfferView& offer : offers) {
            CHECK(offer.id != std::string("ember_staff"));
        }
        CHECK(!dcdc::buy_offer(run, catalogue, "ember_staff"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
    }
    // A catalogue without the definition neither offers nor sells it.
    {
        dcdc::Catalogue bare = catalogue;
        bare.weapons.erase("ember_staff");
        dcdc::Run run = fresh();
        run.coins = 6;
        std::vector<dcdc::ShopOfferView> offers;
        dcdc::describe_shop(run, bare, offers);
        for (const dcdc::ShopOfferView& offer : offers) {
            CHECK(offer.id != std::string("ember_staff"));
        }
        CHECK(!dcdc::buy_offer(run, bare, "ember_staff"));
        CHECK_EQ(run.coins, 6u);
        CHECK_EQ(run.next_item_id, 3u);
    }
}

// vanguard has one blade slot and no wand: the active-slot rule still sells the staff into it.
void test_ember_staff_is_buyable_by_vanguard() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const std::vector<dcdc::Floor> floors = armor_arena();
    dcdc::Run run = dcdc::start_run(1, 1, catalogue.actors.at("vanguard"), catalogue,
                                    floors.front(), 2);
    run.floor_cleared = true;
    run.coins = 6;
    CHECK(dcdc::buy_offer(run, catalogue, "ember_staff"));
    CHECK_EQ(run.coins, 0u);
    CHECK_EQ(run.next_item_id, 3u); // item 2 was allocated and consumed by the purchase
    CHECK_EQ(run.loadout.weapons[0]->id, 2u);
    CHECK_EQ(run.loadout.weapons[0]->definition, std::string("ember_staff"));
    CHECK(!run.loadout.weapons[1].has_value());
    CHECK(run.loadout.active_slot == 0);
}

// A new run restores blade and wand, item IDs and the offer, because the ledger is run-scoped.
void test_ember_staff_resets_with_a_new_run() {
    const auto simulation = arena_simulation(armor_arena(), "", 1);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::SelectWeapon{1}});
    clear_boss_floor(*simulation);
    CHECK(offer_price(simulation->view(), "ember_staff") == 6u);
    simulation->step({dcdc::BuyOffer{"ember_staff"}});
    CHECK_EQ(simulation->view().weapons.at(1).definition, std::string("ember_staff"));
    simulation->step({dcdc::AdvanceFloor{}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);

    simulation->step({dcdc::ReturnToSelection{}});
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    const dcdc::GameView fresh = simulation->view();
    CHECK_EQ(fresh.weapons.size(), static_cast<std::size_t>(2));
    if (fresh.weapons.size() == 2) {
        CHECK_EQ(fresh.weapons[0].definition, std::string("blade"));
        CHECK_EQ(fresh.weapons[0].item_id, 1u);
        CHECK_EQ(fresh.weapons[1].definition, std::string("wand"));
        CHECK_EQ(fresh.weapons[1].item_id, 2u);
    }
    clear_boss_floor(*simulation);
    CHECK(offer_price(simulation->view(), "ember_staff") == 6u);
}

// Without a live player the echo is hidden from the window and a purchase spends nothing.
void test_hit_echo_hides_without_a_live_player() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const dcdc::ActorDefinition& wanderer = catalogue.actors.at("wanderer");
    const std::vector<std::string> rows{"#####", "#...#", "#####"};
    dcdc::Run run = dcdc::start_run(1, 3, wanderer, catalogue,
                                   make_arena(rows, {1, 1}, {3, 1},
                                              {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}}), 5);
    run.world.entities.erase(run.player_id);
    run.floor_cleared = true;
    run.coins = 5;

    std::vector<dcdc::ShopOfferView> offers;
    dcdc::describe_shop(run, catalogue, offers);
    for (const dcdc::ShopOfferView& offer : offers) CHECK(offer.id != std::string("hit_echo"));
    CHECK(!dcdc::buy_offer(run, catalogue, "hit_echo"));
    CHECK_EQ(run.coins, 5u);
}

void test_full_health_hides_bandage_but_keeps_sharpen() {
    const std::string directory = "dcdc_shop_content";
    std::remove((directory + "/catalogue.json").c_str());
    remove_directory(directory);
    if (!make_directory(directory)) {
        std::cerr << "engine_tests.cpp: cannot create " << directory << " for the shop check\n";
        ++g_failures;
        return;
    }
    // A boss with five health: one hit clears it before it can resolve its own attack, so the
    // player keeps full health.
    write_text(directory + "/catalogue.json",
               "{\"version\":1,"
               "\"weapons\":[{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":5,\"range\":1,\"cooldown_ticks\":12}],"
               "\"actors\":["
               "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"]},"
               "{\"id\":\"warden\",\"kind\":\"enemy\",\"initial_hp\":5,\"attack_damage\":1,"
               "\"attack_range\":1,\"attack_cooldown_ticks\":45}]}");

    const std::vector<dcdc::Floor> floors{make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                                                     {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};
    const auto simulation = arena_simulation(floors, directory);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::AttackAt{1, 0}});
    const dcdc::GameView view = simulation->view();
    CHECK_EQ(view.player_health, 10); // the boss died before its attack resolved
    CHECK_EQ(view.coins, 5u);
    CHECK(offers_are(view, {{"sharpen", 5}}));
    CHECK(offer_price(view, "bandage") == std::nullopt);
    // This fixture catalogue defines no trigger, so the echo is neither offered nor sold.
    CHECK(offer_price(view, "hit_echo") == std::nullopt);
    simulation->step({dcdc::BuyOffer{"hit_echo"}});
    CHECK_EQ(simulation->view().coins, 5u);
    CHECK_EQ(simulation->view().player_health, 10);

    // The hidden offer cannot be bought.
    simulation->step({dcdc::BuyOffer{"bandage"}});
    CHECK_EQ(simulation->view().coins, 5u);
    CHECK_EQ(simulation->view().player_health, 10);

    std::remove((directory + "/catalogue.json").c_str());
    remove_directory(directory);
}

void test_a_lost_run_pays_no_coins() {
    const std::vector<dcdc::Floor> floors{make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                                                     {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    for (int tick = 0; tick < 2000 && simulation->view().phase == dcdc::Phase::running; ++tick) {
        simulation->step({});
    }
    CHECK(simulation->view().phase == dcdc::Phase::defeat);
    CHECK_EQ(simulation->view().coins, 0u); // only defeated enemies pay
    CHECK(simulation->view().shop_offers.empty());
}

void test_player_death_is_defeat() {
    // Two adjacent wardens out-damage the player's 10 health inside one ability cooldown, so the
    // defeat view still carries a running countdown when the player leaves the world.
    const std::vector<dcdc::Floor> floors{make_arena({"#####", "#...#", "#...#", "#####"}, {1, 1},
                                                     {3, 1},
                                                     {dcdc::Spawn{"warden", dcdc::Tile{2, 1}},
                                                      dcdc::Spawn{"warden", dcdc::Tile{1, 2}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::UseAbility{}});
    CHECK_EQ(simulation->view().ticks_until_ability, 180u);
    for (int tick = 0; tick < 2000 && simulation->view().phase == dcdc::Phase::running; ++tick) {
        simulation->step({});
    }
    const dcdc::GameView view = simulation->view();
    CHECK(view.phase == dcdc::Phase::defeat);
    CHECK_EQ(view.player_health, 0);
    CHECK(find_actor(view, 1) == nullptr);
    // The ability is derived from the live player, so a defeat publishes none; the run's own
    // countdown survives the terminal phase instead of being zeroed.
    CHECK(!view.ability.has_value());
    CHECK(view.ticks_until_ability > 0);
    // A new run starts armed with a fresh ability and a fresh countdown.
    simulation->step({dcdc::ReturnToSelection{}});
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(simulation->view().ability.has_value());
    CHECK_EQ(simulation->view().ticks_until_ability, 0u);
}

std::vector<std::string> record_expedition(unsigned participants) {
    const std::vector<dcdc::Floor> floors{make_arena(
        {"#########", "#.......#", "#.......#", "#.......#", "#########"}, {1, 1}, {7, 3},
        {dcdc::Spawn{"sentinel", dcdc::Tile{5, 1}}, dcdc::Spawn{"sentinel", dcdc::Tile{6, 2}},
         dcdc::Spawn{"sentinel", dcdc::Tile{3, 3}}, dcdc::Spawn{"warden", dcdc::Tile{7, 2}, true}})};
    const auto simulation = arena_simulation(floors, "", 11, participants);
    std::vector<std::string> states;
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    states.push_back(canonical(simulation->view()));
    for (int tick = 0; tick < 240; ++tick) {
        std::vector<dcdc::Command> batch;
        if (tick % 7 == 3) batch.push_back(dcdc::SelectWeapon{1});
        if (tick % 7 == 5) batch.push_back(dcdc::SelectWeapon{0});
        if (tick % 5 == 0) batch.push_back(dcdc::AttackAt{1, 0});
        if (tick % 11 == 0) batch.push_back(dcdc::AttackAt{0, 1});
        if (tick % 6 == 0) batch.push_back(dcdc::SetMovement{1, 0});
        simulation->step(batch);
        states.push_back(canonical(simulation->view()));
    }
    return states;
}

void test_participant_counts_are_equivalent() {
    const std::vector<std::string> single = record_expedition(1);
    const std::vector<std::string> pair = record_expedition(2);
    const std::vector<std::string> quad = record_expedition(4);
    CHECK_EQ(single.size(), pair.size());
    CHECK_EQ(single.size(), quad.size());
    unsigned mismatches = 0;
    for (std::size_t index = 0; index < single.size(); ++index) {
        if (single[index] != pair[index]) ++mismatches;
        if (single[index] != quad[index]) ++mismatches;
    }
    CHECK_EQ(mismatches, 0u);
}

// Walk a generated expedition with the shared BFS helper. `use_shop` spends real shop coins
// when the window opens: a bandage when health is missing, then a sharpen when affordable.
bool drive_expedition(std::uint64_t seed, std::size_t& ticks_used,
                      dcdc::Id floors = dcdc::kExpeditionFloors, bool use_shop = false) {
    dcdc::SimulationConfig config = expedition_config(g_content_directory, seed, 1);
    config.floors = static_cast<unsigned>(floors);
    const auto simulation = dcdc::make_simulation(config);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    std::optional<dcdc::SetMovement> held;

    for (std::size_t tick = 0; tick < 40000; ++tick) {
        const dcdc::GameView view = simulation->view();
        if (view.phase == dcdc::Phase::victory) {
            ticks_used = tick;
            return true;
        }
        if (view.phase == dcdc::Phase::defeat || !view.floor || !view.player_id) {
            std::cerr << "generated expedition: lost on floor " << view.floor_id.value_or(0)
                      << " with health " << view.player_health << " at tick " << tick << "\n";
            return false;
        }

        const dcdc::ActorView* player = find_actor(view, *view.player_id);
        if (player == nullptr) return false;

        if (view.exit_available) {
            held.reset();
            if (use_shop) {
                std::vector<dcdc::Command> purchases;
                const std::optional<unsigned> bandage = offer_price(view, "bandage");
                if (bandage && view.player_health < 10 && view.coins >= *bandage) {
                    purchases.push_back(dcdc::BuyOffer{"bandage"});
                }
                const std::optional<unsigned> sharpen = offer_price(view, "sharpen");
                if (sharpen && view.coins >= *sharpen) purchases.push_back(dcdc::BuyOffer{"sharpen"});
                if (!purchases.empty()) {
                    simulation->step(purchases);
                    continue;
                }
            }
            simulation->step({dcdc::AdvanceFloor{}});
            continue;
        }

        const dcdc::ActorView* adjacent = nullptr;
        for (const dcdc::ActorView& actor : view.entities) {
            if (actor.kind != dcdc::ActorKind::enemy) continue;
            if (std::abs(actor.x - player->x) + std::abs(actor.y - player->y) != 1) continue;
            if (adjacent == nullptr || actor.id < adjacent->id) adjacent = &actor;
        }
        if (adjacent != nullptr) {
            simulation->step({dcdc::AttackAt{adjacent->x - player->x, adjacent->y - player->y}});
            continue;
        }

        const dcdc::ActorView* boss = find_boss(view);
        if (boss == nullptr) {
            simulation->step({});
            continue;
        }
        // The route search is shared with the host suite; see engine/src/test_navigation.hpp.
        std::optional<dcdc::SetMovement> direction;
        if (const std::optional<dcdc::test::Step> step =
                dcdc::test::first_step(view.floor->rows, player->x, player->y, boss->x, boss->y)) {
            direction = dcdc::SetMovement{step->dx, step->dy};
        }
        std::vector<dcdc::Command> batch;
        if (!direction) {
            simulation->step(batch);
            continue;
        }
        if (!held || held->dx != direction->dx || held->dy != direction->dy) {
            batch.push_back(*direction);
            held = direction;
        }
        simulation->step(batch);
    }
    ticks_used = 40000;
    return false;
}

void test_generated_expedition_completes() {
    std::size_t ticks = 0;
    const bool won = drive_expedition(5, ticks);
    CHECK(won);
    std::cout << "generated expedition: seed 5 finished in " << ticks << " ticks\n";
}

// The documented five-floor route. It is a fixed seed with the real shop, never a balance
// change: floors one to four are walked with the same reference character and the same
// catalogue, and the shop is the only help the route takes.
constexpr std::uint64_t kFiveFloorSeed = 28;

void test_generated_five_floor_expedition_completes() {
    std::size_t ticks = 0;
    const bool won = drive_expedition(kFiveFloorSeed, ticks, 5, true);
    CHECK(won);
    std::cout << "generated five-floor expedition: seed " << kFiveFloorSeed << " finished in "
              << ticks << " ticks\n";
}


// --- Permanent profile integration -----------------------------------------------

dcdc::SimulationConfig profile_config(std::uint64_t seed) {
    dcdc::SimulationConfig config = expedition_config(g_content_directory, seed, 1);
    config.profile_path = kProfilePath;
    return config;
}

// Two tiny floors with a warden boss next to the entry, so a run reaches victory quickly.
std::vector<dcdc::Floor> boss_arena() {
    const std::vector<std::string> rows{"#####", "#...#", "#####"};
    return {make_arena(rows, {1, 1}, {3, 1}, {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}}),
            make_arena(rows, {1, 1}, {3, 1}, {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};
}

// Floor one pays seven coins before the first window: one sentinel (2) and the warden (5).
// Floor two holds the warden next to the entry for the damage comparison.
std::vector<dcdc::Floor> armor_arena() {
    return {make_arena({"######", "#....#", "######"}, {1, 1}, {4, 1},
                       {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}},
                        dcdc::Spawn{"warden", dcdc::Tile{3, 1}, true}}),
            make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                       {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};
}

// Five floors for the damage-order proof: floor one pays seven coins, each later boss five,
// and the final floor holds a warden next to the entry. The sentinel bosses die in one hit, so
// the route needs no healing and cannot be decided by enemy damage.
std::vector<dcdc::Floor> weapon_arena() {
    const std::vector<std::string> rows{"#####", "#...#", "#####"};
    return {make_arena({"######", "#....#", "######"}, {1, 1}, {4, 1},
                       {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{3, 1}, true}}),
            make_arena(rows, {1, 1}, {3, 1}, {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}, true}}),
            make_arena(rows, {1, 1}, {3, 1}, {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}, true}}),
            make_arena(rows, {1, 1}, {3, 1}, {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}, true}}),
            make_arena(rows, {1, 1}, {3, 1}, {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};
}

// Attack the floor's live boss until it dies or the run ends, clearing any adjacent enemy and
// walking to the boss when it is not yet in reach. One call therefore also carries a five-floor
// run through the final encounter the floor boss summons, which arrives on the floor boss tile
// rather than beside the player.
void clear_boss_floor(dcdc::Simulation& simulation) {
    for (int tick = 0; tick < 4000; ++tick) {
        const dcdc::GameView view = simulation.view();
        if (view.phase != dcdc::Phase::running || view.exit_available) return;
        if (!view.floor || !view.player_id) return;
        const dcdc::ActorView* player = find_actor(view, *view.player_id);
        if (player == nullptr) return;
        const dcdc::ActorView* adjacent = nullptr;
        for (const dcdc::ActorView& actor : view.entities) {
            if (actor.kind != dcdc::ActorKind::enemy) continue;
            if (std::abs(actor.x - player->x) + std::abs(actor.y - player->y) != 1) continue;
            if (adjacent == nullptr || actor.id < adjacent->id) adjacent = &actor;
        }
        if (adjacent != nullptr) {
            simulation.step({dcdc::AttackAt{adjacent->x - player->x, adjacent->y - player->y}});
            continue;
        }
        const dcdc::ActorView* boss = find_boss(view);
        if (boss == nullptr) return;
        if (const std::optional<dcdc::test::Step> step =
                dcdc::test::first_step(view.floor->rows, player->x, player->y, boss->x, boss->y)) {
            simulation.step({dcdc::SetMovement{step->dx, step->dy}});
        } else {
            simulation.step({});
        }
    }
}

// --- Active ability: sunder ----------------------------------------------------------

// Entry (2,2). Four sentinels sit at Manhattan distance 2, diagonals included, and one sits
// at distance 3; only the first group is inside sunder's radius 2.
std::vector<dcdc::Floor> ability_arena() {
    const std::vector<std::string> rows{"#######", "#.....#", "#.....#", "#.....#", "#.....#",
                                        "#######"};
    return {make_arena(rows, {2, 2}, {5, 4},
                       {dcdc::Spawn{"sentinel", dcdc::Tile{2, 4}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{3, 3}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{1, 1}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{5, 2}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{3, 1}}})};
}

void test_ability_targets_are_live_and_ordered() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    dcdc::World world;
    world.entities.emplace(1, dcdc::spawn_entity(1, catalogue.actors.at("wanderer"), {2, 2}));
    const dcdc::ActorDefinition& sentinel = catalogue.actors.at("sentinel");
    world.entities.emplace(7, dcdc::spawn_entity(7, sentinel, {2, 4})); // distance 2
    world.entities.emplace(3, dcdc::spawn_entity(3, sentinel, {3, 3})); // distance 2, diagonal
    world.entities.emplace(4, dcdc::spawn_entity(4, sentinel, {1, 1})); // distance 2, diagonal
    world.entities.emplace(9, dcdc::spawn_entity(9, sentinel, {5, 2})); // distance 3
    world.entities.at(4).hp = 0;                                       // dead: never a target

    const std::vector<dcdc::Id> targets = dcdc::ability_targets(world, 1, 2);
    CHECK_EQ(targets.size(), static_cast<std::size_t>(2));
    if (targets.size() == 2) {
        CHECK_EQ(targets[0], dcdc::Id{3}); // ascending entity ID
        CHECK_EQ(targets[1], dcdc::Id{7});
    }
}

void test_ability_damages_radius_two_with_fixed_damage() {
    const auto simulation = arena_simulation(ability_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    dcdc::GameView view = simulation->view();
    CHECK(view.ability.has_value());
    if (view.ability) {
        CHECK_EQ(view.ability->definition, std::string("sunder"));
        CHECK_EQ(view.ability->damage, 2);
        CHECK_EQ(view.ability->radius, 2);
        CHECK_EQ(view.ability->cooldown_ticks, 180u);
    }
    CHECK_EQ(view.ticks_until_ability, 0u);

    simulation->step({dcdc::UseAbility{}});
    view = simulation->view();
    // The wanderer's keen_edge (+2) applies to a weapon hit, never to the ability: exactly 2.
    CHECK_EQ(actor_hp(view, 2), 3);
    CHECK_EQ(actor_hp(view, 3), 3);
    CHECK_EQ(actor_hp(view, 4), 3);
    CHECK_EQ(actor_hp(view, 5), 5); // distance 3 is outside the radius
    CHECK_EQ(actor_hp(view, 6), 3);
    CHECK_EQ(view.ticks_until_ability, 180u);
    CHECK_EQ(view.ticks_until_attack, 0u); // independent of the weapon cadence

    // A second request while the ability is cooling down is a consumed no-op.
    simulation->step({dcdc::UseAbility{}});
    view = simulation->view();
    CHECK_EQ(view.ticks_until_ability, 179u);
    CHECK_EQ(actor_hp(view, 2), 3);
    CHECK_EQ(actor_hp(view, 5), 5);
}

void test_ability_cooldown_is_independent_and_resets() {
    // A sealed enemy beyond radius 2 cannot reach the player, so the clock can be advanced
    // without combat noise while the cooldown drains.
    const std::vector<std::string> rows{"#######", "#..#..#", "#######"};
    const std::vector<dcdc::Floor> floors{
        make_arena(rows, {1, 1}, {4, 1}, {dcdc::Spawn{"sentinel", dcdc::Tile{4, 1}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::UseAbility{}});
    CHECK_EQ(simulation->view().ticks_until_ability, 180u);
    CHECK_EQ(actor_hp(simulation->view(), 2), 5); // no target in radius: the use still fires

    // The readiness gate runs in the combat phase after that tick's decrement, exactly like
    // the weapon cadence: 179 ticks after the use the request is still rejected, and the
    // request on tick 180 is accepted. The period is exactly 180 ticks, never 181.
    advance(*simulation, 178);
    CHECK_EQ(simulation->view().ticks_until_ability, 2u);
    simulation->step({dcdc::UseAbility{}}); // tick 179 after the use: still cooling down
    CHECK_EQ(simulation->view().ticks_until_ability, 1u);
    CHECK_EQ(actor_hp(simulation->view(), 2), 5);
    simulation->step({dcdc::UseAbility{}}); // tick 180 after the use: ready, new cadence
    CHECK_EQ(simulation->view().ticks_until_ability, 180u);
    CHECK_EQ(actor_hp(simulation->view(), 2), 5);

    // The floor transition and a new run reset the cadence exactly like the weapon clock.
    const auto run = arena_simulation(boss_arena());
    run->step({dcdc::SelectCharacter{"wanderer"}});
    run->step({dcdc::UseAbility{}});
    CHECK_EQ(actor_hp(run->view(), 2), 14); // warden 16 - 2; keen_edge is not applied
    clear_boss_floor(*run);
    CHECK(run->view().exit_available);
    run->step({dcdc::AdvanceFloor{}});
    CHECK_EQ(run->view().floor_id.value_or(0), dcdc::Id{2});
    CHECK_EQ(run->view().ticks_until_ability, 0u);
    run->step({dcdc::UseAbility{}});
    CHECK_EQ(run->view().ticks_until_ability, 180u);
    clear_boss_floor(*run);
    CHECK(run->view().phase == dcdc::Phase::victory);

    const unsigned terminal_cooldown = run->view().ticks_until_ability;
    run->step({dcdc::UseAbility{}}); // terminal phases ignore the command
    CHECK_EQ(run->view().ticks_until_ability, terminal_cooldown);
    run->step({dcdc::ReturnToSelection{}});
    run->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK_EQ(run->view().ticks_until_ability, 0u);
}

// --- Active ability: cleave (vanguard) -------------------------------------------------

// Entry (2,2). The boss warden is adjacent east, a sentinel is adjacent north, and two
// sentinels sit outside radius 1: one diagonal (Manhattan 2) and one at distance 2.
std::vector<dcdc::Floor> cleave_arena() {
    const std::vector<std::string> rows{"#######", "#.....#", "#.....#", "#.....#",
                                        "#.....#", "#######"};
    return {make_arena(rows, {2, 2}, {5, 4},
                       {dcdc::Spawn{"warden", dcdc::Tile{3, 2}, true},
                        dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{3, 3}},
                        dcdc::Spawn{"sentinel", dcdc::Tile{4, 2}}}),
            make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                       {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};
}

void test_vanguard_cleave_is_fixed_and_close_quarters() {
    remove_profile();
    // A committed victory profile: the unlock plus one vigor level, so a weapon hit would gain
    // the permanent point and cleave must not.
    dcdc::commit_reward(kProfilePath,
                        dcdc::RewardGrant{"older-run", 1, dcdc::RewardKind::upgrade, "vigor"});
    dcdc::commit_reward(kProfilePath,
                        dcdc::RewardGrant{"older-run", 2, dcdc::RewardKind::unlock, "vanguard"});

    const auto simulation = dcdc::make_arena_simulation(profile_config(7), cleave_arena());
    simulation->step({dcdc::SelectCharacter{"vanguard"}});
    dcdc::GameView view = simulation->view();
    CHECK(view.phase == dcdc::Phase::running);
    CHECK_EQ(view.player_health, 14);
    CHECK(view.ability.has_value());
    if (view.ability) {
        CHECK_EQ(view.ability->definition, std::string("cleave"));
        CHECK_EQ(view.ability->damage, 5);
        CHECK_EQ(view.ability->radius, 1);
        CHECK_EQ(view.ability->cooldown_ticks, 240u);
    }
    CHECK_EQ(view.ticks_until_ability, 0u);

    simulation->step({dcdc::UseAbility{}});
    view = simulation->view();
    // Fixed 5: the adjacent warden drops 16 -> 11, not 16 -> 12 as blade 3 + vigor 1 would.
    CHECK_EQ(actor_hp(view, 2), 11);
    CHECK(find_actor(view, 3) == nullptr); // the other adjacent enemy took the same fixed 5
    CHECK_EQ(actor_hp(view, 4), 5);        // diagonal: Manhattan 2, outside radius 1
    CHECK_EQ(actor_hp(view, 5), 5);        // distance 2, outside radius 1
    CHECK_EQ(view.ticks_until_ability, 240u);
    CHECK_EQ(view.ticks_until_attack, 0u);

    // A second request while cooling down is a consumed no-op.
    simulation->step({dcdc::UseAbility{}});
    view = simulation->view();
    CHECK_EQ(view.ticks_until_ability, 239u);
    CHECK_EQ(actor_hp(view, 2), 11);

    // The floor transition resets the cadence and keeps the character's ability.
    clear_boss_floor(*simulation);
    CHECK(simulation->view().exit_available);
    simulation->step({dcdc::AdvanceFloor{}});
    view = simulation->view();
    CHECK_EQ(view.floor_id.value_or(0), dcdc::Id{2});
    CHECK_EQ(view.ticks_until_ability, 0u);
    CHECK(view.ability.has_value());
    if (view.ability) CHECK_EQ(view.ability->definition, std::string("cleave"));
    remove_profile();
}

void test_ability_runs_actor_triggers_and_awards_the_defeat() {
    const std::string directory = "dcdc_ability_content";
    remove_directory(directory);
    if (!make_directory(directory)) {
        std::cerr << "engine_tests.cpp: cannot create " << directory << " for the ability check\n";
        ++g_failures;
        return;
    }
    write_text(directory + "/catalogue.json",
               "{\"version\":1,"
               "\"triggers\":[{\"id\":\"hit_echo\",\"event\":\"hit_dealt\","
               "\"target\":\"event_target\",\"damage\":1}],"
               "\"abilities\":[{\"id\":\"sunder\",\"damage\":2,\"radius\":2,\"cooldown_ticks\":180}],"
               "\"weapons\":[{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":3,\"range\":1,"
               "\"cooldown_ticks\":12}],"
               "\"actors\":["
               "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"],"
               "\"ability\":\"sunder\",\"triggers\":[\"hit_echo\"]},"
               "{\"id\":\"warden\",\"kind\":\"enemy\",\"initial_hp\":3,\"attack_damage\":1,"
               "\"attack_range\":1,\"attack_cooldown_ticks\":60}]}");
    const std::vector<dcdc::Floor> floors{
        make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1},
                   {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}})};
    const auto simulation = arena_simulation(floors, directory);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    simulation->step({dcdc::UseAbility{}});
    const dcdc::GameView view = simulation->view();
    // Root 2 plus the player's own hit_echo 1 leaves the warden at zero: the shared effects
    // path fired the actor trigger, finalize removed it, paid five coins and opened the exit.
    CHECK(find_actor(view, 2) == nullptr);
    CHECK_EQ(view.coins, 5u);
    CHECK(view.exit_available);

    std::remove((directory + "/catalogue.json").c_str());
    remove_directory(directory);
}

void test_runs_without_a_profile_have_no_reward_key() {
    const auto simulation = arena_simulation(boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(simulation->view().run_key.empty());
    CHECK(!file_exists(kProfilePath));
}

void test_fixture_scenario_never_opens_the_profile() {
    remove_profile();
    dcdc::SimulationConfig config;
    config.content_directory = g_content_directory;
    config.seed = 1;
    config.profile_path = kProfilePath; // The fixture ignores a configured profile.
    const std::unique_ptr<dcdc::Simulation> simulation = dcdc::make_simulation(config);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(simulation->view().phase == dcdc::Phase::running);
    CHECK(simulation->view().run_key.empty());
    CHECK(!file_exists(kProfilePath));
    remove_profile();
}

void test_profile_upgrade_applies_from_the_first_attack() {
    remove_profile();
    // A profile from two earlier victories: every level adds one point of attack damage.
    dcdc::commit_reward(kProfilePath, dcdc::RewardGrant{"older-run", 1, dcdc::RewardKind::upgrade, "vigor"});
    dcdc::commit_reward(kProfilePath, dcdc::RewardGrant{"older-run", 2, dcdc::RewardKind::upgrade, "vigor"});

    const auto simulation = dcdc::make_arena_simulation(profile_config(4), boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK_EQ(simulation->view().run_key, std::string("run-1"));
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(actor_hp(simulation->view(), 2), 9); // warden 16 - (blade 3 + keen_edge 2 + 2 levels)
    remove_profile();
}

void test_victory_grants_one_upgrade_that_the_next_run_applies() {
    remove_profile();
    {
        const auto simulation = dcdc::make_arena_simulation(profile_config(21), boss_arena());
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        const dcdc::GameView start = simulation->view();
        CHECK_EQ(start.run_key, std::string("run-1"));
        CHECK_EQ(start.player_health, 10); // The empty profile does not change the run.

        simulation->step({dcdc::AttackAt{1, 0}});
        CHECK_EQ(actor_hp(simulation->view(), 2), 11); // blade 3 plus keen_edge 2, no upgrade yet

        clear_boss_floor(*simulation);
        CHECK(simulation->view().exit_available);
        simulation->step({dcdc::AdvanceFloor{}});
        clear_boss_floor(*simulation);
        CHECK(simulation->view().phase == dcdc::Phase::victory);
    }

    const dcdc::Profile earned = dcdc::load_profile(kProfilePath);
    CHECK_EQ(earned.unlocks.count("vanguard"), static_cast<std::size_t>(1));
    CHECK(earned.upgrades.count("vigor") == 1);
    if (earned.upgrades.count("vigor") == 1) CHECK_EQ(earned.upgrades.at("vigor"), 1);

    // Replaying the same delivery is harmless: the grant key already committed.
    dcdc::commit_reward(kProfilePath, dcdc::RewardGrant{"run-1", 1, dcdc::RewardKind::upgrade, "vigor"});
    const dcdc::Profile after_duplicate = dcdc::load_profile(kProfilePath);
    if (after_duplicate.upgrades.count("vigor") == 1) {
        CHECK_EQ(after_duplicate.upgrades.at("vigor"), 1);
    }

    // A new process-level simulation reads the same profile: new key, earned damage applied.
    {
        const auto next = dcdc::make_arena_simulation(profile_config(21), boss_arena());
        next->step({dcdc::SelectCharacter{"wanderer"}});
        const dcdc::GameView view = next->view();
        CHECK_EQ(view.run_key, std::string("run-2"));
        next->step({dcdc::AttackAt{1, 0}});
        CHECK_EQ(actor_hp(next->view(), 2), 10); // 3 + 2 + one permanent point
    }
    remove_profile();
}

void test_victory_retries_an_unallocated_run_key() {
    remove_profile();
    (void)dcdc::load_profile(kProfilePath);
    CHECK(set_writable(kProfilePath, false));
    const auto simulation = dcdc::make_arena_simulation(profile_config(9), boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(simulation->view().run_key.empty());
    clear_boss_floor(*simulation);
    simulation->step({dcdc::AdvanceFloor{}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);
    CHECK(set_writable(kProfilePath, true));
    advance(*simulation, 121);
    CHECK_EQ(simulation->view().run_key, std::string("run-1"));
    CHECK_EQ(dcdc::load_profile(kProfilePath).upgrades["vigor"], 1);
    remove_profile();
}

void test_profile_write_failure_keeps_the_run_and_retries() {
    remove_profile();
    const auto simulation = dcdc::make_arena_simulation(profile_config(9), boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().exit_available);
    simulation->step({dcdc::AdvanceFloor{}});

    // Read-only stands in for a locked or broken profile database when the reward is due.
    CHECK(set_writable(kProfilePath, false));
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory); // The failure never stops play.
    CHECK(simulation->view().run_key.empty() == false);
    CHECK(set_writable(kProfilePath, true));

    // The grant is pending, not lost: the retry records it once writing is possible again.
    CHECK(dcdc::load_profile(kProfilePath).upgrades.empty());
    advance(*simulation, 61);
    const dcdc::Profile recorded = dcdc::load_profile(kProfilePath);
    CHECK(recorded.upgrades.count("vigor") == 1);
    if (recorded.upgrades.count("vigor") == 1) CHECK_EQ(recorded.upgrades.at("vigor"), 1);
    remove_profile();
}

// An unallocated victory reward outlives the run that earned it. Restarting into a new run must
// not discard it, recovering the profile must give it the earlier run's key, and the recovered
// key must never become the live run's identity nor be delivered twice.
void test_pending_reward_survives_a_restart_and_keeps_the_new_identity() {
    remove_profile();
    (void)dcdc::load_profile(kProfilePath);
    CHECK(set_writable(kProfilePath, false)); // Every write fails, so no run key can be allocated.

    const auto simulation = dcdc::make_arena_simulation(profile_config(9), boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    const dcdc::GameView first = simulation->view();
    CHECK_EQ(first.run_id.value_or(0), dcdc::Id{1});
    CHECK(first.run_key.empty());

    // Run 1 wins with an unallocated grant, so the ledger still holds nothing.
    clear_boss_floor(*simulation);
    simulation->step({dcdc::AdvanceFloor{}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);
    CHECK(simulation->view().run_key.empty());
    CHECK(dcdc::load_profile(kProfilePath).upgrades.empty());

    // Restart while writes still fail: the new run has its own identity and no key of its own.
    simulation->step({dcdc::ReturnToSelection{}});
    CHECK(simulation->view().phase == dcdc::Phase::selection);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    const dcdc::GameView second = simulation->view();
    CHECK(second.phase == dcdc::Phase::running);
    CHECK_EQ(second.run_id.value_or(0), dcdc::Id{2});
    CHECK(second.run_key.empty());
    CHECK(dcdc::load_profile(kProfilePath).upgrades.empty());

    // Writes recover while run 2 is live: the pending run-1 grant gets a key and commits once.
    CHECK(set_writable(kProfilePath, true));
    advance(*simulation, 61); // spans the 60-tick retry cadence
    const dcdc::Profile recorded = dcdc::load_profile(kProfilePath);
    CHECK(recorded.upgrades.count("vigor") == 1);
    if (recorded.upgrades.count("vigor") == 1) CHECK_EQ(recorded.upgrades.at("vigor"), 1);

    // The recovered grant belongs to run 1, not to whichever run happens to be live.
    const dcdc::GameView live = simulation->view();
    CHECK(live.phase == dcdc::Phase::running);
    CHECK_EQ(live.run_id.value_or(0), dcdc::Id{2});
    CHECK(live.run_key.empty());

    // Another retry window must not deliver it again: the level stays at one.
    advance(*simulation, 61);
    const dcdc::Profile settled = dcdc::load_profile(kProfilePath);
    CHECK_EQ(settled.upgrades.size(), static_cast<std::size_t>(1));
    if (settled.upgrades.count("vigor") == 1) CHECK_EQ(settled.upgrades.at("vigor"), 1);
    CHECK(simulation->view().phase == dcdc::Phase::running);
    remove_profile();
}

// --- Configurable expedition length: a bounded 2..5 floors ------------------------

// Five arenas: floors one to four hold a one-hit sentinel boss, floor five a warden, so the
// shop windows and the final fight are reached without touching catalogue balance.
std::vector<dcdc::Floor> five_floor_arena() {
    const std::vector<std::string> rows{"#####", "#...#", "#####"};
    std::vector<dcdc::Floor> floors;
    for (int floor = 1; floor <= 4; ++floor) {
        floors.push_back(make_arena(rows, {1, 1}, {3, 1},
                                    {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}, true}}));
    }
    floors.push_back(make_arena(rows, {1, 1}, {3, 1},
                                {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}}));
    return floors;
}

std::string expect_simulation_error(const dcdc::SimulationConfig& config, bool& threw) {
    threw = false;
    try {
        (void)dcdc::make_simulation(config);
    } catch (const std::runtime_error& error) {
        threw = true;
        return error.what();
    }
    return "";
}

void test_floor_count_is_bounded() {
    // Out-of-range counts are rejected at construction, naming the field and the value.
    for (std::uint64_t floors : {1u, 6u}) {
        dcdc::SimulationConfig config = expedition_config(g_content_directory, 1, 1);
        config.floors = static_cast<unsigned>(floors);
        bool threw = false;
        const std::string message = expect_simulation_error(config, threw);
        CHECK(threw);
        CHECK(message.find("floors") != std::string::npos);
        CHECK(message.find(std::to_string(floors)) != std::string::npos);
    }

    // Every supported count is accepted, including the two that now exist naturally.
    for (std::uint64_t floors : {2u, 3u, 4u, 5u}) {
        dcdc::SimulationConfig config = expedition_config(g_content_directory, 1, 1);
        config.floors = static_cast<unsigned>(floors);
        bool threw = false;
        (void)expect_simulation_error(config, threw);
        CHECK(!threw);
    }

    // The arena factory holds the same bound, so an invalid config cannot slip in that way.
    dcdc::SimulationConfig config = expedition_config(g_content_directory, 1, 1);
    config.floors = 6;
    bool threw = false;
    try {
        (void)dcdc::make_arena_simulation(config, five_floor_arena());
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

// Three and four floors are ordinary configurations: a shop window on every floor but the
// last, then victory on the configured final boss with no exit and no shop.
void test_three_and_four_floor_runs_end_on_their_final_boss() {
    for (dcdc::Id floor_count : {dcdc::Id{3}, dcdc::Id{4}}) {
        const std::vector<std::string> rows{"#####", "#...#", "#####"};
        std::vector<dcdc::Floor> floors;
        for (dcdc::Id floor = 1; floor <= floor_count; ++floor) {
            floors.push_back(make_arena(rows, {1, 1}, {3, 1},
                                        {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}, true}}));
        }
        const auto simulation = arena_simulation(floors, "", 1, 1, floor_count);
        simulation->step({dcdc::SelectCharacter{"wanderer"}});

        for (dcdc::Id floor = 1; floor < floor_count; ++floor) {
            clear_boss_floor(*simulation);
            const dcdc::GameView cleared = simulation->view();
            CHECK(cleared.phase == dcdc::Phase::running);
            CHECK_EQ(cleared.floor_id.value_or(0), floor);
            CHECK(cleared.exit_available);
            CHECK(!cleared.shop_offers.empty());
            simulation->step({dcdc::AdvanceFloor{}});
            CHECK_EQ(simulation->view().floor_id.value_or(0), floor + 1);
        }

        clear_boss_floor(*simulation);
        const dcdc::GameView won = simulation->view();
        CHECK(won.phase == dcdc::Phase::victory);
        CHECK_EQ(won.floor_id.value_or(0), floor_count);
        CHECK(won.shop_offers.empty());
        CHECK_EQ(won.run_id.value_or(0), dcdc::Id{1});
    }
}

// The five-floor lifecycle without a profile: a real shop window after each of floors one to
// four, each sharpen withdrawn from its own window, carried health, coins, loadout, active
// slot and entity IDs, and exactly one terminal victory.
void test_five_floor_arena_lifecycle() {
    const auto simulation = arena_simulation(five_floor_arena(), "", 1, 1, 5);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    dcdc::GameView view = simulation->view();
    CHECK(view.phase == dcdc::Phase::running);
    CHECK_EQ(view.floor_id.value_or(0), dcdc::Id{1});
    CHECK_EQ(view.run_id.value_or(0), dcdc::Id{1});
    CHECK_EQ(view.player_health, 10);
    CHECK(!view.exit_available);
    CHECK(view.shop_offers.empty());

    const dcdc::Id run_id = view.run_id.value_or(0);
    dcdc::Id highest_entity = view.player_id.value_or(0);
    unsigned sharpen_bought = 0;
    for (dcdc::Id floor = 1; floor <= 4; ++floor) {
        const unsigned coins_before = view.coins;
        clear_boss_floor(*simulation);
        view = simulation->view();
        CHECK(view.phase == dcdc::Phase::running);
        CHECK_EQ(view.floor_id.value_or(0), floor);
        CHECK(view.exit_available);
        CHECK_EQ(view.coins, coins_before + 5);
        // Full health hides the bandage, so the window is sharpen, the run-wide echo and
        // the unaffordable body armor (availability never depends on the balance).
        CHECK(offers_are(view,
                         {{"sharpen", 5}, {"hit_echo", 5}, {"spiked_vest", 6}, {"ashen_edge", 6},
                      {"focusing_lens", 6}, {"ember_staff", 6}}));

        // The real shop: five coins buy the sharpen and withdraw it from this window only.
        simulation->step({dcdc::BuyOffer{"sharpen"}});
        view = simulation->view();
        CHECK_EQ(view.coins, coins_before);
        CHECK(offers_are(view,
                         {{"hit_echo", 5}, {"spiked_vest", 6}, {"ashen_edge", 6},
                          {"focusing_lens", 6}, {"ember_staff", 6}}));
        ++sharpen_bought;
        simulation->step({dcdc::BuyOffer{"sharpen"}}); // a spent offer cannot be bought twice
        CHECK_EQ(simulation->view().coins, coins_before);

        // The floor's spawns are new actors above every earlier identifier.
        for (const dcdc::ActorView& actor : view.entities) {
            if (actor.kind == dcdc::ActorKind::player) continue;
            CHECK(actor.id > highest_entity);
            highest_entity = actor.id;
        }

        simulation->step({dcdc::AdvanceFloor{}});
        view = simulation->view();
        CHECK_EQ(view.floor_id.value_or(0), floor + 1);
        CHECK_EQ(view.run_id.value_or(0), run_id);
        CHECK_EQ(view.player_health, 10);
        CHECK_EQ(view.coins, coins_before);
        CHECK_EQ(view.weapons.size(), static_cast<std::size_t>(2));
        CHECK(view.active_weapon_slot == 0);
        CHECK(!view.exit_available);
        CHECK(view.shop_offers.empty());
    }

    // Floor five: every sharpen bought so far applies to the first hit of the final fight.
    simulation->step({dcdc::AttackAt{1, 0}});
    view = simulation->view();
    CHECK_EQ(boss_hp(view), 16 - (5 + static_cast<int>(sharpen_bought)));

    clear_boss_floor(*simulation);
    view = simulation->view();
    CHECK(view.phase == dcdc::Phase::victory);
    CHECK_EQ(view.floor_id.value_or(0), dcdc::Id{5});
    CHECK_EQ(view.run_id.value_or(0), run_id);
    // The fifth floor boss pays 5 and the final encounter's boss pays another 5.
    CHECK_EQ(view.coins, 10u);
    CHECK(view.shop_offers.empty());

    // A finished run ignores the exit command and stays on its final floor.
    simulation->step({dcdc::AdvanceFloor{}});
    CHECK(simulation->view().phase == dcdc::Phase::victory);
    CHECK_EQ(simulation->view().floor_id.value_or(0), dcdc::Id{5});
}

// The default count keeps the shipped behavior: the same arenas end at the second boss.
void test_default_two_floor_control() {
    const auto simulation = arena_simulation(five_floor_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().exit_available);
    simulation->step({dcdc::AdvanceFloor{}});
    CHECK_EQ(simulation->view().floor_id.value_or(0), dcdc::Id{2});

    clear_boss_floor(*simulation);
    const dcdc::GameView view = simulation->view();
    CHECK(view.phase == dcdc::Phase::victory);
    CHECK_EQ(view.floor_id.value_or(0), dcdc::Id{2});
    CHECK(view.shop_offers.empty());
}

// The run itself carries the floor count, the player's installed effect instances and the
// build across a floor change; only the configured final floor has no exit.
void test_run_carries_identity_and_effects_across_floors() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const dcdc::ActorDefinition& wanderer = catalogue.actors.at("wanderer");
    const std::vector<std::string> rows{"#####", "#...#", "#####"};
    const auto arena = [&rows]() {
        return make_arena(rows, {1, 1}, {3, 1}, {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}});
    };

    dcdc::Run run = dcdc::start_run(7, 3, wanderer, catalogue, arena(), 5);
    CHECK_EQ(run.floor_count, dcdc::Id{5});
    CHECK_EQ(run.floor_id, dcdc::Id{1});
    CHECK(!dcdc::exit_unlocked(run));
    run.floor_cleared = true;
    CHECK(dcdc::exit_unlocked(run));
    CHECK(dcdc::shop_open(run));

    // Install one real trigger instance on the player before the change. The wanderer ships
    // none, so without this the counter below could only stay put because nothing existed;
    // this is the production call the shop purchase and the loaded weapons use.
    dcdc::Entity& player_entity = run.world.entities.at(run.player_id);
    dcdc::install_triggers(catalogue, run.player_id, {"hit_echo"}, run.next_effect_id,
                           player_entity.triggers);
    CHECK_EQ(player_entity.triggers.size(), std::size_t{1});
    const dcdc::Id effect_ids_before = run.next_effect_id;
    const dcdc::Id carried_instance = player_entity.triggers.front().instance_id;
    CHECK_EQ(player_entity.triggers.front().definition, std::string("hit_echo"));
    CHECK(effect_ids_before > dcdc::Id{1});
    const dcdc::Id highest_entity = run.next_entity_id - 1;
    run.coins = 9;
    run.weapon_damage_bonus = 2;
    run.loadout.active_slot = 1;
    run.world.entities.at(run.player_id).hp = 7;

    dcdc::advance_floor(run, catalogue, arena());
    CHECK_EQ(run.floor_id, dcdc::Id{2});
    CHECK_EQ(run.floor_count, dcdc::Id{5});
    CHECK_EQ(run.coins, 9u);
    CHECK_EQ(run.weapon_damage_bonus, 2);
    CHECK(run.loadout.active_slot == 1);
    CHECK_EQ(run.world.entities.at(run.player_id).hp, 7);
    CHECK(!dcdc::exit_unlocked(run));
    // The player's installed effect instances survive the change: no ID is reissued for it.
    const dcdc::Entity& carried_player = run.world.entities.at(run.player_id);
    CHECK_EQ(carried_player.triggers.size(), std::size_t{1});
    CHECK_EQ(carried_player.triggers.front().instance_id, carried_instance);
    CHECK_EQ(carried_player.triggers.front().definition, std::string("hit_echo"));
    CHECK_EQ(run.next_effect_id, effect_ids_before);
    for (const auto& entry : run.world.entities) {
        if (entry.first == run.player_id) continue;
        CHECK(entry.first > highest_entity);
    }

    // The final floor opens no exit and no shop, whatever its cleared state says.
    run.floor_id = 5;
    run.floor_cleared = true;
    CHECK(!dcdc::exit_unlocked(run));
    CHECK(!dcdc::shop_open(run));

    // The default run is still the shipped two-floor expedition.
    const dcdc::Run shipped = dcdc::start_run(8, 3, wanderer, catalogue, arena());
    CHECK_EQ(shipped.floor_count, dcdc::kExpeditionFloors);
    CHECK_EQ(shipped.floor_count, dcdc::Id{2});
}

// A five-floor victory grants the vigor upgrade at ordinal 1 and the vanguard unlock at
// ordinal 2, and only on the last floor; the four earlier windows commit nothing.
void test_five_floor_victory_grants_one_reward() {
    remove_profile();
    dcdc::SimulationConfig config = profile_config(21);
    config.floors = 5;
    {
        const auto simulation = dcdc::make_arena_simulation(config, five_floor_arena());
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        CHECK_EQ(simulation->view().run_key, std::string("run-1"));

        for (int floor = 1; floor <= 4; ++floor) {
            clear_boss_floor(*simulation);
            CHECK(simulation->view().exit_available);
            CHECK(dcdc::load_profile(kProfilePath).upgrades.empty());
            simulation->step({dcdc::AdvanceFloor{}});
        }
        clear_boss_floor(*simulation);
        CHECK(simulation->view().phase == dcdc::Phase::victory);
    }

    const dcdc::Profile earned = dcdc::load_profile(kProfilePath);
    CHECK_EQ(earned.unlocks.count("vanguard"), static_cast<std::size_t>(1));
    CHECK(earned.upgrades.count("vigor") == 1);
    if (earned.upgrades.count("vigor") == 1) CHECK_EQ(earned.upgrades.at("vigor"), 1);

    // Replaying the same delivery is harmless: the grant key already committed.
    dcdc::commit_reward(kProfilePath, dcdc::RewardGrant{"run-1", 1, dcdc::RewardKind::upgrade, "vigor"});
    CHECK_EQ(dcdc::load_profile(kProfilePath).upgrades.at("vigor"), 1);

    // A later run in a new simulation reads the committed level and applies it from its first
    // attack: the warden keeps 10 of its 16 health instead of 11.
    const auto next = dcdc::make_arena_simulation(profile_config(21), boss_arena());
    next->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK_EQ(next->view().run_key, std::string("run-2"));
    next->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(actor_hp(next->view(), 2), 16 - (5 + 1));
    remove_profile();
}

void test_five_floor_defeat_grants_nothing() {
    remove_profile();
    dcdc::SimulationConfig config = profile_config(21);
    config.floors = 5;
    const std::vector<std::string> rows{"#####", "#...#", "#####"};
    std::vector<dcdc::Floor> floors;
    for (int floor = 1; floor <= 5; ++floor) {
        floors.push_back(make_arena(rows, {1, 1}, {3, 1},
                                    {dcdc::Spawn{"sentinel", dcdc::Tile{2, 1}}}));
    }
    {
        const auto simulation = dcdc::make_arena_simulation(config, floors);
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        for (int tick = 0; tick < 2000 && simulation->view().phase == dcdc::Phase::running; ++tick) {
            simulation->step({});
        }
        CHECK(simulation->view().phase == dcdc::Phase::defeat);
        CHECK_EQ(simulation->view().floor_id.value_or(0), dcdc::Id{1});
    }
    CHECK(dcdc::load_profile(kProfilePath).upgrades.empty());
    CHECK(dcdc::load_profile(kProfilePath).unlocks.empty());
    remove_profile();
}

// The five-floor expedition's last floor boss summons one distinct final boss on the same
// floor. The transition stays in the running phase, the arrival is the floor's own boss tile
// (reachable and deterministic), and victory plus its coins stay gated on that boss.
void test_five_floor_final_encounter_transition() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const dcdc::ActorDefinition& ascendant = catalogue.actors.at("warden_ascendant");
    const auto simulation = arena_simulation(five_floor_arena(), "", 1, 1, 5);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    for (int floor = 1; floor <= 4; ++floor) {
        clear_boss_floor(*simulation);
        CHECK(simulation->view().exit_available);
        simulation->step({dcdc::AdvanceFloor{}});
    }

    const unsigned coins_before = simulation->view().coins;
    // Kill only the fifth floor's warden; it is the existing floor boss definition.
    for (int tick = 0; tick < 200; ++tick) {
        const dcdc::GameView view = simulation->view();
        const dcdc::ActorView* boss = find_boss(view);
        if (boss == nullptr || boss->definition != "warden") break;
        simulation->step({dcdc::AttackAt{1, 0}});
    }

    dcdc::GameView view = simulation->view();
    CHECK(view.phase == dcdc::Phase::running);
    CHECK_EQ(view.floor_id.value_or(0), dcdc::Id{5});
    CHECK(!view.exit_available);
    // The live run records the encounter's own entity identity.
    const dcdc::TestLiveState live = dcdc::live_state(*simulation);
    CHECK(live.run != nullptr);
    if (live.run != nullptr) CHECK(live.run->final_boss_id != 0);
    CHECK(view.shop_offers.empty());
    CHECK_EQ(view.coins, coins_before + 5); // the floor boss still pays its boss coins
    unsigned bosses = 0;
    const dcdc::ActorView* final_boss = nullptr;
    for (const dcdc::ActorView& actor : view.entities) {
        if (!actor.boss) continue;
        ++bosses;
        final_boss = &actor;
    }
    CHECK_EQ(bosses, 1u);
    CHECK(final_boss != nullptr);
    if (final_boss != nullptr) {
        CHECK_EQ(final_boss->definition, std::string("warden_ascendant"));
        CHECK(final_boss->kind == dcdc::ActorKind::enemy);
        CHECK_EQ(final_boss->x, 3); // the floor's boss tile, kept free by generation
        CHECK_EQ(final_boss->y, 1);
        CHECK_EQ(final_boss->hp, ascendant.initial_hp);
        CHECK(final_boss->id > 1);
        const dcdc::ActorView* player = find_actor(view, *view.player_id);
        CHECK(player != nullptr);
        if (player != nullptr) {
            CHECK(dcdc::test::first_step(view.floor->rows, player->x, player->y, final_boss->x,
                                         final_boss->y)
                      .has_value());
        }
    }

    // The extra boss pays its own boss coins when it falls; only then does the run end.
    clear_boss_floor(*simulation);
    view = simulation->view();
    CHECK(view.phase == dcdc::Phase::victory);
    CHECK_EQ(view.floor_id.value_or(0), dcdc::Id{5});
    CHECK_EQ(view.coins, coins_before + 10);
    CHECK(view.shop_offers.empty());
    CHECK(find_boss(view) == nullptr);
}

// The same encounter's defeat path: the run ends in defeat while the final boss is alive and
// grants nothing, so an unfinished encounter can never pay a victory reward.
void test_five_floor_final_encounter_defeat_grants_nothing() {
    remove_profile();
    dcdc::SimulationConfig config = profile_config(21);
    config.floors = 5;
    const auto simulation = dcdc::make_arena_simulation(config, five_floor_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    for (int floor = 1; floor <= 4; ++floor) {
        clear_boss_floor(*simulation);
        simulation->step({dcdc::AdvanceFloor{}});
    }
    for (int tick = 0; tick < 200; ++tick) {
        const dcdc::GameView view = simulation->view();
        const dcdc::ActorView* boss = find_boss(view);
        if (boss == nullptr || boss->definition != "warden") break;
        simulation->step({dcdc::AttackAt{1, 0}});
    }
    const dcdc::ActorView* final_boss = find_boss(simulation->view());
    CHECK(final_boss != nullptr);
    if (final_boss != nullptr) CHECK_EQ(final_boss->definition, std::string("warden_ascendant"));

    // Stand still and let the extra boss finish the fight.
    for (int tick = 0; tick < 2000 && simulation->view().phase == dcdc::Phase::running; ++tick) {
        simulation->step({});
    }
    const dcdc::GameView lost = simulation->view();
    CHECK(lost.phase == dcdc::Phase::defeat);
    CHECK_EQ(lost.floor_id.value_or(0), dcdc::Id{5});
    CHECK(dcdc::load_profile(kProfilePath).upgrades.empty());
    CHECK(dcdc::load_profile(kProfilePath).unlocks.empty());
    remove_profile();
}

// Victory and its permanent rewards stay gated on the final boss: killing only the fifth
// floor's warden commits nothing, and the extra boss's death commits the usual two grants
// exactly once under the same run key.
void test_five_floor_final_encounter_gates_the_reward() {
    remove_profile();
    dcdc::SimulationConfig config = profile_config(21);
    config.floors = 5;
    {
        const auto simulation = dcdc::make_arena_simulation(config, five_floor_arena());
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        CHECK_EQ(simulation->view().run_key, std::string("run-1"));
        for (int floor = 1; floor <= 4; ++floor) {
            clear_boss_floor(*simulation);
            simulation->step({dcdc::AdvanceFloor{}});
        }
        for (int tick = 0; tick < 200; ++tick) {
            const dcdc::GameView view = simulation->view();
            const dcdc::ActorView* boss = find_boss(view);
            if (boss == nullptr || boss->definition != "warden") break;
            simulation->step({dcdc::AttackAt{1, 0}});
        }
        CHECK(simulation->view().phase == dcdc::Phase::running);
        CHECK(dcdc::load_profile(kProfilePath).upgrades.empty());
        CHECK(dcdc::load_profile(kProfilePath).unlocks.empty());

        clear_boss_floor(*simulation);
        CHECK(simulation->view().phase == dcdc::Phase::victory);
        CHECK_EQ(simulation->view().run_key, std::string("run-1"));
    }

    const dcdc::Profile earned = dcdc::load_profile(kProfilePath);
    CHECK_EQ(earned.unlocks.count("vanguard"), static_cast<std::size_t>(1));
    CHECK(earned.upgrades.count("vigor") == 1);
    if (earned.upgrades.count("vigor") == 1) CHECK_EQ(earned.upgrades.at("vigor"), 1);
    CHECK_EQ(earned.upgrades.size(), static_cast<std::size_t>(1));
    remove_profile();
}

// --- Victory character unlock ---------------------------------------------------

bool lists_character(const dcdc::GameView& view, const std::string& definition) {
    return std::find(view.characters.begin(), view.characters.end(), definition) !=
           view.characters.end();
}

// The catalogue's unlock-gated character is neither listed nor selectable without a profile
// unlock; a run without a profile and a freshly opened empty profile behave identically.
void test_locked_vanguard_stays_hidden_without_an_unlock() {
    {
        const auto unprofiled = arena_simulation(boss_arena());
        CHECK(unprofiled->view().characters == std::vector<std::string>{"wanderer"});
        unprofiled->step({dcdc::SelectCharacter{"vanguard"}});
        CHECK(unprofiled->view().phase == dcdc::Phase::selection);
        CHECK(!unprofiled->view().run_id);
        unprofiled->step({dcdc::SelectCharacter{"wanderer"}});
        CHECK(unprofiled->view().phase == dcdc::Phase::running);
        CHECK(!lists_character(unprofiled->view(), "vanguard"));
    }

    remove_profile();
    const auto empty_profile = dcdc::make_arena_simulation(profile_config(21), boss_arena());
    CHECK(empty_profile->view().characters == std::vector<std::string>{"wanderer"});
    empty_profile->step({dcdc::SelectCharacter{"vanguard"}});
    CHECK(empty_profile->view().phase == dcdc::Phase::selection);
    CHECK(!empty_profile->view().run_id);
    empty_profile->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(empty_profile->view().phase == dcdc::Phase::running);
    remove_profile();
}

// A profile victory commits both grants once: the unchanged vigor upgrade and the character
// unlock. The selection republished after returnToSelection lists both, and the unlocked
// character starts from its own catalogue definition while the permanent bonus still applies.
void test_victory_unlocks_vanguard_for_a_later_selection() {
    remove_profile();
    const auto simulation = dcdc::make_arena_simulation(profile_config(21), boss_arena());
    CHECK(simulation->view().characters == std::vector<std::string>{"wanderer"});
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().exit_available);
    CHECK(dcdc::load_profile(kProfilePath).unlocks.empty()); // a non-final boss grants nothing
    simulation->step({dcdc::AdvanceFloor{}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);
    CHECK(lists_character(simulation->view(), "vanguard"));

    const dcdc::Profile earned = dcdc::load_profile(kProfilePath);
    CHECK_EQ(earned.unlocks.count("vanguard"), static_cast<std::size_t>(1));
    CHECK(earned.upgrades.count("vigor") == 1);

    // Replaying both deliveries is idempotent: one key, one unlock, one level.
    dcdc::commit_reward(kProfilePath, dcdc::RewardGrant{"run-1", 1, dcdc::RewardKind::upgrade, "vigor"});
    dcdc::commit_reward(kProfilePath, dcdc::RewardGrant{"run-1", 2, dcdc::RewardKind::unlock, "vanguard"});
    const dcdc::Profile replay = dcdc::load_profile(kProfilePath);
    CHECK_EQ(replay.unlocks.count("vanguard"), static_cast<std::size_t>(1));
    CHECK_EQ(replay.upgrades.at("vigor"), 1);

    simulation->step({dcdc::ReturnToSelection{}});
    const dcdc::GameView selection = simulation->view();
    CHECK(selection.phase == dcdc::Phase::selection);
    CHECK(lists_character(selection, "wanderer"));
    CHECK(lists_character(selection, "vanguard"));

    // Vanguard starts at 14 HP with its single blade and no passive. One permanent vigor level
    // still adds its damage: blade 3 + vigor 1 removes four from the warden.
    simulation->step({dcdc::SelectCharacter{"vanguard"}});
    const dcdc::GameView start = simulation->view();
    CHECK(start.phase == dcdc::Phase::running);
    CHECK_EQ(start.player_health, 14);
    CHECK_EQ(start.weapons.size(), static_cast<std::size_t>(1));
    if (!start.weapons.empty()) CHECK_EQ(start.weapons.front().definition, std::string("blade"));
    CHECK_EQ(start.active_weapon_slot, 0);
    simulation->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(actor_hp(simulation->view(), 2), 12); // warden 16 - (blade 3 + vigor 1)
    remove_profile();
}

// The unlock survives a host restart on the same profile, and a selection attempt re-reads the
// profile so an unlock committed while this process was selecting is published and usable.
void test_unlock_survives_a_restart_and_a_profile_refresh() {
    remove_profile();
    {
        const auto first = dcdc::make_arena_simulation(profile_config(21), boss_arena());
        first->step({dcdc::SelectCharacter{"wanderer"}});
        clear_boss_floor(*first);
        first->step({dcdc::AdvanceFloor{}});
        clear_boss_floor(*first);
        CHECK(first->view().phase == dcdc::Phase::victory);
    }

    // A fresh process reads the same file before selection and offers the unlocked character.
    const auto restarted = dcdc::make_arena_simulation(profile_config(21), boss_arena());
    CHECK(lists_character(restarted->view(), "vanguard"));
    restarted->step({dcdc::SelectCharacter{"vanguard"}});
    CHECK(restarted->view().phase == dcdc::Phase::running);
    CHECK_EQ(restarted->view().player_health, 14);
    CHECK(restarted->view().ability.has_value()); // vanguard now declares cleave
    if (restarted->view().ability) {
        CHECK_EQ(restarted->view().ability->definition, std::string("cleave"));
        CHECK_EQ(restarted->view().ability->damage, 5);
    }
    CHECK_EQ(restarted->view().ticks_until_ability, 0u);
    restarted->step({dcdc::AttackAt{1, 0}});
    CHECK_EQ(actor_hp(restarted->view(), 2), 12); // the earned vigor level applies again

    remove_profile();
    const auto live = dcdc::make_arena_simulation(profile_config(21), boss_arena());
    CHECK(!lists_character(live->view(), "vanguard"));
    dcdc::commit_reward(kProfilePath, dcdc::RewardGrant{"other-run", 1, dcdc::RewardKind::unlock, "vanguard"});
    live->step({dcdc::SelectCharacter{"vanguard"}});
    CHECK(live->view().phase == dcdc::Phase::running);
    CHECK(lists_character(live->view(), "vanguard"));
    remove_profile();
}

// A failed victory delivery keeps both grants pending; the retry commits the unlock at ordinal
// 2 with the upgrade at ordinal 1 and the pair shares the single allocated run key.
void test_victory_unlock_retries_with_the_upgrade() {
    remove_profile();
    (void)dcdc::load_profile(kProfilePath);
    CHECK(set_writable(kProfilePath, false)); // no run key can be allocated at victory
    const auto simulation = dcdc::make_arena_simulation(profile_config(9), boss_arena());
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK(simulation->view().run_key.empty());
    clear_boss_floor(*simulation);
    simulation->step({dcdc::AdvanceFloor{}});
    clear_boss_floor(*simulation);
    CHECK(simulation->view().phase == dcdc::Phase::victory);
    CHECK(dcdc::load_profile(kProfilePath).unlocks.empty());
    CHECK(dcdc::load_profile(kProfilePath).upgrades.empty());
    CHECK(set_writable(kProfilePath, true));

    advance(*simulation, 61);
    const dcdc::Profile recorded = dcdc::load_profile(kProfilePath);
    CHECK_EQ(recorded.unlocks.count("vanguard"), static_cast<std::size_t>(1));
    CHECK(recorded.upgrades.count("vigor") == 1);
    if (recorded.upgrades.count("vigor") == 1) CHECK_EQ(recorded.upgrades.at("vigor"), 1);
    CHECK_EQ(simulation->view().run_key, std::string("run-1"));
    remove_profile();
}

} // namespace

// --- Ranged enemy: the archer -------------------------------------------------------

// A world with the given rows, the entry at (1, 1) and an open boss tile on the first row.
dcdc::World archer_world(const std::vector<std::string>& rows) {
    dcdc::World world;
    world.floor.grid.rows = rows;
    world.floor.entry = {1, 1};
    world.floor.boss = {static_cast<int>(rows.front().size()) - 2, 1};
    return world;
}

void test_enemy_can_strike_rule() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const dcdc::ActorDefinition& wanderer = catalogue.actors.at("wanderer");
    const dcdc::ActorDefinition& archer = catalogue.actors.at("archer");
    const dcdc::ActorDefinition& sentinel = catalogue.actors.at("sentinel");
    const std::vector<std::string> open{"########", "#......#", "########"};
    const std::vector<std::string> walled{"########", "#..#...#", "########"};
    const std::vector<std::string> room{"#######", "#.....#", "#.....#", "#.....#", "#######"};

    {
        dcdc::World world = archer_world(open);
        world.entities.emplace(1, dcdc::spawn_entity(1, wanderer, {1, 1}));
        world.entities.emplace(2, dcdc::spawn_entity(2, archer, {5, 1}));
        CHECK(dcdc::enemy_can_strike(world, 2, 1)); // exactly four tiles on an open row
        world.entities.at(2).position = {6, 1};
        CHECK(!dcdc::enemy_can_strike(world, 2, 1)); // one tile beyond the reach
    }
    {
        dcdc::World world = archer_world(walled);
        world.entities.emplace(1, dcdc::spawn_entity(1, wanderer, {1, 1}));
        world.entities.emplace(2, dcdc::spawn_entity(2, archer, {4, 1}));
        CHECK(!dcdc::enemy_can_strike(world, 2, 1)); // a wall stands between them
        dcdc::World clear = archer_world(open);
        clear.entities.emplace(1, dcdc::spawn_entity(1, wanderer, {1, 1}));
        clear.entities.emplace(2, dcdc::spawn_entity(2, archer, {4, 1}));
        CHECK(dcdc::enemy_can_strike(clear, 2, 1)); // the same tiles without the wall
    }
    {
        dcdc::World world = archer_world(room);
        world.entities.emplace(1, dcdc::spawn_entity(1, wanderer, {1, 1}));
        world.entities.emplace(2, dcdc::spawn_entity(2, archer, {3, 3}));
        CHECK_EQ(dcdc::tile_distance({1, 1}, {3, 3}), 4);
        CHECK(!dcdc::enemy_can_strike(world, 2, 1)); // diagonal: in distance, off the ray
    }
    {
        dcdc::World world = archer_world(open);
        world.entities.emplace(1, dcdc::spawn_entity(1, wanderer, {1, 1}));
        world.entities.emplace(2, dcdc::spawn_entity(2, archer, {5, 1}));
        world.entities.at(1).hp = 0;
        CHECK(!dcdc::enemy_can_strike(world, 2, 1)); // a dead target is no target
        world.entities.at(1).hp = 10;
        world.entities.at(2).hp = 0;
        CHECK(!dcdc::enemy_can_strike(world, 2, 1)); // a dead attacker cannot strike
        CHECK(!dcdc::enemy_can_strike(world, 2, 99)); // missing target
        CHECK(!dcdc::enemy_can_strike(world, 99, 1)); // missing attacker
    }
    {
        // Range 1 keeps its old rule: adjacent cardinal strikes, adjacent diagonal not.
        dcdc::World world = archer_world(room);
        world.entities.emplace(1, dcdc::spawn_entity(1, wanderer, {1, 1}));
        world.entities.emplace(2, dcdc::spawn_entity(2, sentinel, {2, 1}));
        world.entities.emplace(3, dcdc::spawn_entity(3, sentinel, {2, 2}));
        CHECK(dcdc::enemy_can_strike(world, 2, 1));
        CHECK(!dcdc::enemy_can_strike(world, 3, 1));
    }
}

void test_archer_strikes_along_an_open_ray() {
    const std::vector<std::string> rows{"##########", "#........#", "##########"};
    const std::vector<dcdc::Floor> floors{
        make_arena(rows, {1, 1}, {8, 1}, {dcdc::Spawn{"archer", dcdc::Tile{5, 1}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK_EQ(simulation->view().player_health, 10);

    // The first decision strikes from exactly four tiles away.
    advance(*simulation, 1); // tick 2
    CHECK_EQ(simulation->view().player_health, 9);

    // It holds the ray for the whole cadence instead of closing in.
    advance(*simulation, 119); // tick 121
    CHECK_EQ(simulation->view().player_health, 9);
    const dcdc::ActorView* archer = find_actor(simulation->view(), 2);
    CHECK(archer != nullptr);
    if (archer != nullptr) {
        CHECK_EQ(archer->x, 5);
        CHECK_EQ(archer->y, 1);
    }

    // Exactly 120 ticks after the first strike the next lands, then a third.
    advance(*simulation, 1); // tick 122
    CHECK_EQ(simulation->view().player_health, 8);
    advance(*simulation, 119); // tick 241
    CHECK_EQ(simulation->view().player_health, 8);
    advance(*simulation, 1); // tick 242
    CHECK_EQ(simulation->view().player_health, 7);
}

void test_archer_ray_requires_a_clear_cardinal_line() {
    // A wall on the row keeps the archer from ever striking, because the ray only stops
    // at the player and it does not route around the wall.
    {
        const std::vector<dcdc::Floor> floors{make_arena(
            {"########", "#..#...#", "#......#", "########"}, {1, 1}, {6, 1},
            {dcdc::Spawn{"archer", dcdc::Tile{4, 1}}})};
        const auto simulation = arena_simulation(floors);
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        advance(*simulation, 240);
        CHECK_EQ(simulation->view().player_health, 10);
    }
    // Manhattan distance 4 was enough for the old distance-only reach; a diagonal is not.
    {
        const std::vector<dcdc::Floor> floors{make_arena(
            {"#######", "#.....#", "#.....#", "#.....#", "#######"}, {1, 1}, {5, 3},
            {dcdc::Spawn{"archer", dcdc::Tile{3, 3}}})};
        const auto simulation = arena_simulation(floors);
        simulation->step({dcdc::SelectCharacter{"wanderer"}});
        advance(*simulation, 5);
        CHECK_EQ(simulation->view().player_health, 10);
    }
}

// Two arena floors. Floor 1 is a warden beside the entry and falls to four blade hits; the
// run leaves it on tick 41, so tick 42 - the first tick of floor 2 - is a movement tick, the
// only kind on which the player's step precedes an enemy strike the frozen decision formed.
// Floor 2 holds one archer, three tiles from the entry on the same row, with a fresh cadence.
std::unique_ptr<dcdc::Simulation> archer_floor_opening_on_a_movement_tick() {
    const std::vector<dcdc::Floor> floors{
        make_arena({"####", "#..#", "####"}, {1, 1}, {2, 1},
                   {dcdc::Spawn{"warden", dcdc::Tile{2, 1}, true}}),
        make_arena({"##########", "#........#", "#........#", "##########"}, {2, 1}, {8, 1},
                   {dcdc::Spawn{"archer", dcdc::Tile{5, 1}}})};
    auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    for (int tick = 0; tick < 60 && !simulation->view().exit_available; ++tick) {
        simulation->step({dcdc::AttackAt{1, 0}});
    }
    CHECK(simulation->view().exit_available);
    CHECK_EQ(simulation->view().tick, dcdc::Id{38}); // four hits; the warden pays one 2-damage strike
    CHECK_EQ(simulation->view().player_health, 8);
    advance(*simulation, 2); // ticks 39 and 40
    simulation->step({dcdc::AdvanceFloor{}}); // tick 41 carries the run onto floor 2
    CHECK_EQ(simulation->view().floor_id.value_or(0), dcdc::Id{2});
    CHECK_EQ(simulation->view().tick, dcdc::Id{41});
    return simulation;
}

const dcdc::ActorView* find_archer(const dcdc::GameView& view) {
    for (const dcdc::ActorView& actor : view.entities) {
        if (actor.definition == "archer") return &actor;
    }
    return nullptr;
}

// The resolution re-check through the real Simulation. The tick-start decision turns a clear
// three-tile row into an attack intent; the player then steps perpendicular, which leaves him
// four tiles away - still inside the archer's range - and off the row, so the resolver, which
// re-checks the shared predicate after movement, declines the strike. A distance-only re-check
// would have dealt the damage.
void test_archer_strike_is_rechecked_after_movement() {
    {
        // Control: the same tick with the player holding still. This proves the intent and the
        // ready cadence are real, so the cancellation below is the ray and not the timing.
        const auto control = archer_floor_opening_on_a_movement_tick();
        control->step({}); // tick 42
        const dcdc::GameView view = control->view();
        CHECK_EQ(view.tick, dcdc::Id{42});
        CHECK_PLAYER_AT(view, 2, 1);
        CHECK_EQ(view.player_health, 7); // the archer's shot resolves
    }

    const auto simulation = archer_floor_opening_on_a_movement_tick();
    simulation->step({dcdc::SetMovement{0, 1}}); // tick 42, the player moves before combat
    const dcdc::GameView view = simulation->view();
    CHECK_EQ(view.tick, dcdc::Id{42});
    CHECK_PLAYER_AT(view, 2, 2);
    const dcdc::ActorView* archer = find_archer(view);
    CHECK(archer != nullptr);
    if (archer != nullptr) {
        CHECK_EQ(archer->x, 5);
        CHECK_EQ(archer->y, 1);
        // Four tiles away and inside range, but no longer on the archer's row.
        CHECK_EQ(std::abs(archer->x - 2) + std::abs(archer->y - 2), 4);
    }
    CHECK_EQ(view.player_health, 8); // no damage: the strike was cancelled, not landed
}

// --- Travelling enemy shot: the slinger --------------------------------------------------

// The shot is telegraphed on the shooter's tile, then moves one tile per tick to the player and
// reaches health through the same effects resolver every other hit uses.
void test_projectile_shot_telegraphs_and_hits_through_the_resolver() {
    const std::vector<dcdc::Floor> floors{make_arena(
        {"##########", "#........#", "##########"}, {1, 1}, {8, 1},
        {dcdc::Spawn{"slinger", dcdc::Tile{5, 1}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    CHECK_EQ(simulation->view().player_health, 10);

    advance(*simulation, 1); // tick 2: the first decision fires from four tiles away
    const dcdc::GameView fired = simulation->view();
    CHECK_EQ(fired.projectiles.size(), static_cast<std::size_t>(1));
    if (fired.projectiles.size() == 1) {
        const dcdc::ProjectileView& shot = fired.projectiles[0];
        CHECK_EQ(shot.owner, dcdc::Id{2});
        CHECK_EQ(shot.x, 5);
        CHECK_EQ(shot.y, 1);
        CHECK_EQ(shot.dx, -1);
        CHECK_EQ(shot.dy, 0);
        CHECK_EQ(shot.telegraph_ticks, 30u);
        CHECK_EQ(shot.lifetime_ticks, 8u);
    }
    CHECK_EQ(fired.player_health, 10); // the telegraph deals no damage

    // Thirty ticks of telegraph hold the shot on the shooter's tile.
    advance(*simulation, 30); // tick 32
    const dcdc::GameView wound = simulation->view();
    CHECK_EQ(wound.projectiles.size(), static_cast<std::size_t>(1));
    if (wound.projectiles.size() == 1) {
        CHECK_EQ(wound.projectiles[0].x, 5);
        CHECK_EQ(wound.projectiles[0].telegraph_ticks, 0u);
    }
    CHECK_EQ(wound.player_health, 10);

    // One tile per tick for four ticks, then the resolver removes one health.
    advance(*simulation, 4); // tick 36
    const dcdc::GameView hit = simulation->view();
    CHECK_EQ(hit.tick, dcdc::Id{36});
    CHECK_EQ(hit.player_health, 9);
    CHECK(hit.projectiles.empty());
}

// A moving target steps off the fixed line before impact: the shot keeps travelling and misses.
void test_projectile_misses_a_moving_target() {
    const std::vector<dcdc::Floor> floors{make_arena(
        {"##########", "#........#", "#........#", "##########"}, {1, 1}, {8, 1},
        {dcdc::Spawn{"slinger", dcdc::Tile{5, 1}}})};
    const auto simulation = arena_simulation(floors);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});

    advance(*simulation, 1); // tick 2: the shot is telegraphed down the row
    CHECK_EQ(simulation->view().projectiles.size(), static_cast<std::size_t>(1));
    advance(*simulation, 27); // tick 29, one step before the movement tick
    simulation->step({dcdc::SetMovement{0, 1}}); // tick 30: step off the row
    CHECK_PLAYER_AT(simulation->view(), 1, 2);

    // The bolt reaches the row tile the player left, then leaves through the wall behind it.
    advance(*simulation, 10); // tick 40
    const dcdc::GameView view = simulation->view();
    CHECK_EQ(view.player_health, 10);
    CHECK(view.projectiles.empty());
}

// Travel and collision own no damage: the helper reports the outcome and the caller resolves it.
void test_projectile_travel_stops_at_walls_and_expires() {
    dcdc::World world = archer_world({"#######", "#....##", "#######"});

    dcdc::Projectile telegraphed;
    telegraphed.position = {4, 1};
    telegraphed.dx = 1;
    telegraphed.lifetime_ticks = 5;
    telegraphed.telegraph_ticks = 1;
    dcdc::ProjectileStep step = dcdc::advance_projectile(world, telegraphed, 1);
    CHECK(!step.remove && !step.hit);
    CHECK_EQ(telegraphed.position.x, 4); // the telegraph never moves the shot
    CHECK_EQ(telegraphed.telegraph_ticks, 0u);

    step = dcdc::advance_projectile(world, telegraphed, 1);
    CHECK(step.remove); // (5,1) is solid
    CHECK(!step.hit);

    dcdc::Projectile expiring;
    expiring.position = {1, 1};
    expiring.dx = 1;
    expiring.lifetime_ticks = 1;
    step = dcdc::advance_projectile(world, expiring, 99);
    CHECK(step.remove);
    CHECK(!step.hit);
    CHECK_EQ(expiring.position.x, 2);
    CHECK_EQ(expiring.lifetime_ticks, 0u);
}

// Projectile state belongs to the floor and the run: a transition and a new run start empty.
void test_projectile_state_resets_on_a_floor_change_and_a_new_run() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const dcdc::Floor first = make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1}, {});
    const dcdc::Floor second = make_arena({"#####", "#...#", "#####"}, {1, 1}, {3, 1}, {});
    dcdc::Run run = dcdc::start_run(1, 7, catalogue.actors.at("wanderer"), catalogue, first, 2);
    CHECK(run.world.projectiles.empty());

    dcdc::Projectile shot;
    shot.id = run.next_entity_id++;
    shot.owner = run.next_entity_id++;
    shot.position = {2, 1};
    shot.dx = -1;
    shot.lifetime_ticks = 4;
    run.world.projectiles.emplace(shot.id, shot);
    CHECK_EQ(run.world.projectiles.size(), static_cast<std::size_t>(1));

    dcdc::advance_floor(run, catalogue, second);
    CHECK(run.world.projectiles.empty());

    dcdc::Run fresh = dcdc::start_run(2, 7, catalogue.actors.at("wanderer"), catalogue, first, 2);
    CHECK(fresh.world.projectiles.empty());
}

void test_generation_roster_by_difficulty() {
    const dcdc::Catalogue catalogue = dcdc::load_catalogue(g_content_directory);
    const std::uint64_t seeds[] = {1, 3, 5, 7, 11, 28, 42, 99, 123};
    for (const std::uint64_t seed : seeds) {
        for (unsigned difficulty = 1; difficulty <= 5; ++difficulty) {
            const dcdc::FloorGeneration result = dcdc::generate_floor_with_report(seed, difficulty);
            const dcdc::Floor& floor = result.floor;
            unsigned regulars = 0;
            unsigned sentinels = 0;
            unsigned archers = 0;
            unsigned slingers = 0;
            unsigned bosses = 0;
            for (const dcdc::Spawn& spawn : floor.spawns) {
                if (spawn.boss) {
                    ++bosses;
                    CHECK_EQ(spawn.definition, std::string("warden"));
                    continue;
                }
                ++regulars;
                if (spawn.definition == "sentinel") {
                    ++sentinels;
                } else if (spawn.definition == "archer") {
                    ++archers;
                } else if (spawn.definition == "slinger") {
                    ++slingers;
                } else {
                    CHECK(false);
                }
            }
            CHECK_EQ(regulars + bosses, floor.spawns.size());
            CHECK_EQ(bosses, 1u);
            CHECK_EQ(regulars, 2u + std::min(difficulty, 8u));
            CHECK_EQ(regulars, sentinels + archers + slingers);
            // A default two-floor expedition only reaches difficulties 1 and 2, which keep
            // the sentinel-only roster and the unchanged spawn count. From floor 3 index 2 is
            // the travelling-shot slinger and every odd index the direct-strike archer.
            if (difficulty < 3) {
                CHECK_EQ(archers, 0u);
                CHECK_EQ(slingers, 0u);
            } else {
                CHECK(archers >= 1u);
                CHECK_EQ(slingers, 1u);
            }
            CHECK(dcdc::spawns_are_valid(floor));
            CHECK(dcdc::is_playable(floor));
        }
    }

    // A real run on a later generated floor instantiates one entity per spawn, player first.
    const dcdc::Floor later = dcdc::generate_floor(5, 3);
    dcdc::Run run = dcdc::start_run(1, 5, catalogue.actors.at("wanderer"), catalogue, later, 3);
    CHECK_EQ(run.world.entities.size(), later.spawns.size() + 1);
    unsigned floor_archers = 0;
    for (const dcdc::Spawn& spawn : later.spawns) {
        if (!spawn.boss && spawn.definition == "archer") ++floor_archers;
    }
    unsigned run_archers = 0;
    for (const auto& entry : run.world.entities) {
        if (entry.second.definition == "archer") ++run_archers;
    }
    CHECK(floor_archers >= 1u);
    CHECK_EQ(run_archers, floor_archers);

    // The fallback layout obeys the same postcondition: a zero attempt budget returns it, and
    // from difficulty 3 it still carries one regular archer and one slinger. Floors 1-2 stay
    // sentinel only, and no tile moves because the roster conversion only rewrites definitions.
    for (const std::uint64_t seed : seeds) {
        for (unsigned difficulty = 1; difficulty <= 5; ++difficulty) {
            const dcdc::FloorGeneration fallback =
                dcdc::generate_floor_with_report(seed, difficulty, 0);
            CHECK(fallback.source == dcdc::FloorSource::fallback);
            unsigned archers = 0;
            unsigned slingers = 0;
            for (const dcdc::Spawn& spawn : fallback.floor.spawns) {
                if (spawn.boss) continue;
                if (spawn.definition == "archer") ++archers;
                if (spawn.definition == "slinger") ++slingers;
            }
            if (difficulty < 3) {
                CHECK_EQ(archers, 0u);
                CHECK_EQ(slingers, 0u);
            } else {
                CHECK(archers >= 1u);
                CHECK_EQ(slingers, 1u);
            }
            CHECK(dcdc::spawns_are_valid(fallback.floor));
            CHECK(dcdc::is_playable(fallback.floor));
        }
    }
}

void test_archer_trigger_resolves_through_the_shared_path() {
    const std::string directory = "dcdc_archer_content";
    remove_directory(directory);
    if (!make_directory(directory)) {
        std::cerr << "engine_tests.cpp: cannot create " << directory << " for the archer check\n";
        ++g_failures;
        return;
    }
    write_text(directory + "/catalogue.json",
               "{\"version\":1,"
               "\"triggers\":[{\"id\":\"hit_echo\",\"event\":\"hit_dealt\","
               "\"target\":\"event_target\",\"damage\":1}],"
               "\"weapons\":[{\"id\":\"blade\",\"kind\":\"melee\",\"damage\":3,\"range\":1,"
               "\"cooldown_ticks\":12}],"
               "\"actors\":["
               "{\"id\":\"wanderer\",\"kind\":\"player\",\"initial_hp\":10,\"weapons\":[\"blade\"]},"
               "{\"id\":\"archer\",\"kind\":\"enemy\",\"initial_hp\":4,\"attack_damage\":1,"
               "\"attack_range\":4,\"attack_cooldown_ticks\":120,\"triggers\":[\"hit_echo\"]}]}");
    const std::vector<dcdc::Floor> floors{make_arena(
        {"##########", "#........#", "##########"}, {1, 1}, {8, 1},
        {dcdc::Spawn{"archer", dcdc::Tile{5, 1}}})};
    const auto simulation = arena_simulation(floors, directory);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    // The archer root (1) plus its installed hit_echo (1) reach the player through the
    // same install and effects path the player uses: 10 - 2 = 8.
    advance(*simulation, 1); // tick 2
    CHECK_EQ(simulation->view().player_health, 8);
    std::remove((directory + "/catalogue.json").c_str());
    remove_directory(directory);
}

// --- 1000-action replay over the full canonical simulation state ----------------------------
//
// The published GameView omits enemy cooldowns, installed effect instances, allocation counters,
// purchases and the private input state, so this comparison reads the internal test seam from
// src/test_arena.hpp and never the view path. Every compared simulation loads the catalogue
// itself: no catalogue, run or simulation object is shared between them.

constexpr std::uint64_t kReplaySeed = 7;
constexpr std::size_t kReplayActions = 1000;

std::string read_text(const std::string& path) {
    std::ifstream input(path.c_str(), std::ios::in | std::ios::binary);
    std::ostringstream text;
    text << input.rdbuf();
    return text.str();
}

std::string replay_modifier(const dcdc::ModifierInstance& instance) {
    std::ostringstream out;
    out << instance.instance_id << '@' << instance.owner << ':' << instance.definition;
    if (instance.kind == dcdc::ModifierKind::flat) {
        out << " flat " << instance.flat;
    } else {
        out << " mul " << instance.numerator << '/' << instance.denominator;
    }
    return out.str();
}

std::string replay_trigger(const dcdc::TriggerInstance& instance) {
    std::ostringstream out;
    out << instance.instance_id << '@' << instance.owner << ':' << instance.definition << " event "
        << static_cast<int>(instance.event) << " target " << static_cast<int>(instance.target)
        << " damage " << instance.damage;
    return out.str();
}

std::string replay_item(const dcdc::Item& item) {
    std::ostringstream out;
    out << item.id << ':' << item.definition << " mods[";
    for (const std::string& modifier : item.modifiers) out << modifier << ',';
    out << "] inst[";
    for (const dcdc::ModifierInstance& instance : item.modifier_instances) {
        out << replay_modifier(instance) << ';';
    }
    out << ']';
    return out.str();
}

std::string replay_item(const std::optional<dcdc::Item>& item) {
    return item ? replay_item(*item) : std::string("-");
}

// Canonical text for one committed tick: every field the contract compares, in ID order.
std::string replay_canonical(const dcdc::TestLiveState& live) {
    std::ostringstream out;
    out << "tick " << live.tick << " phase " << static_cast<int>(live.phase) << " held ";
    if (live.input.has_held) {
        out << live.input.held_dx << ',' << live.input.held_dy;
    } else {
        out << '-';
    }
    out << " request_exit " << live.input.request_exit << " request_ability "
        << live.input.ability_requested << " rewards " << live.pending_rewards << " next_run "
        << live.next_run_id << " passive_bonus " << live.passive_damage_bonus << " characters[";
    for (const std::string& character : live.characters) out << character << ',';
    out << "] pending[";
    for (const dcdc::TestPendingAttack& attack : live.input.pending_attacks) {
        out << attack.dx << ',' << attack.dy << ',' << attack.slot << ';';
    }
    out << ']';
    if (live.run == nullptr) return out.str();

    const dcdc::Run& run = *live.run;
    out << "\nrun " << run.id << " floor " << run.floor_id << '/' << run.floor_count << " seed "
        << run.seed << " player " << run.player_id << " next_entity " << run.next_entity_id
        << " next_effect " << run.next_effect_id << " next_item " << run.next_item_id
        << " attack_cd " << run.player_attack_cooldown << " ability_cd "
        << run.player_ability_cooldown << " cleared " << run.floor_cleared << " coins " << run.coins
        << " sharpen " << run.weapon_damage_bonus << " key " << run.reward_key;
    // Only active encounters add the field: a run without one serializes exactly as before, so
    // the historical two-floor trace stays byte-identical.
    if (run.final_boss_id != 0) out << " final_boss " << run.final_boss_id;
    out << " bought[";
    for (const std::string& offer : run.purchased_offers) out << offer << ',';
    out << "] weapons_bought[";
    for (const std::string& definition : run.purchased_weapons) out << definition << ',';
    out << ']';

    out << "\nfloor entry " << run.world.floor.entry.x << ',' << run.world.floor.entry.y
        << " boss " << run.world.floor.boss.x << ',' << run.world.floor.boss.y;
    for (const dcdc::Tile& tile : run.world.floor.mandatory) out << " m" << tile.x << ',' << tile.y;
    for (const dcdc::Spawn& spawn : run.world.floor.spawns) {
        out << " s " << spawn.definition << '@' << spawn.tile.x << ',' << spawn.tile.y
            << (spawn.boss ? " boss" : "");
    }
    for (const std::string& row : run.world.floor.grid.rows) out << "\n " << row;

    for (const auto& entry : run.world.entities) {
        const dcdc::Entity& entity = entry.second;
        out << "\nentity " << entity.id << ' ' << entity.definition << ' '
            << static_cast<int>(entity.kind) << " @" << entity.position.x << ','
            << entity.position.y << " hp " << entity.hp << " dmg " << entity.attack_damage
            << " range " << entity.attack_range << " acd " << entity.attack_cooldown << " cd "
            << entity.cooldown_remaining << " boss " << entity.boss << " triggers[";
        for (const dcdc::TriggerInstance& trigger : entity.triggers) {
            out << replay_trigger(trigger) << ';';
        }
        out << "] modifiers[";
        for (const dcdc::ModifierInstance& modifier : entity.modifiers) {
            out << replay_modifier(modifier) << ';';
        }
        out << ']';
    }

    out << "\nloadout active " << run.loadout.active_slot << " w0 "
        << replay_item(run.loadout.weapons[0]) << " w1 " << replay_item(run.loadout.weapons[1])
        << " armor " << replay_item(run.loadout.armor) << " passives[";
    for (const dcdc::Item& passive : run.loadout.passives) {
        out << replay_item(passive) << ';';
    }
    out << "] passive_instances[";
    for (const dcdc::ModifierInstance& modifier : run.passive_modifiers) {
        out << replay_modifier(modifier) << ';';
    }
    out << ']';
    return out.str();
}

// The canonical replay text names the final-encounter identity only while it is active. A run
// without one therefore keeps the historical bytes, which is what the shipped two-floor tape
// compares, while a five-floor run records the extra entity.
void test_final_encounter_canonical_serialization() {
    const auto simulation = arena_simulation(five_floor_arena(), "", 1, 1, 5);
    simulation->step({dcdc::SelectCharacter{"wanderer"}});
    {
        const dcdc::TestLiveState live = dcdc::live_state(*simulation);
        CHECK(live.run != nullptr);
        if (live.run != nullptr) {
            CHECK_EQ(live.run->final_boss_id, dcdc::Id{0});
            CHECK(replay_canonical(live).find("final_boss ") == std::string::npos);
        }
    }

    for (int floor = 1; floor <= 4; ++floor) {
        clear_boss_floor(*simulation);
        simulation->step({dcdc::AdvanceFloor{}});
    }
    for (int tick = 0; tick < 200; ++tick) {
        const dcdc::GameView view = simulation->view();
        const dcdc::ActorView* boss = find_boss(view);
        if (boss == nullptr || boss->definition != "warden") break;
        simulation->step({dcdc::AttackAt{1, 0}});
    }

    const dcdc::TestLiveState live = dcdc::live_state(*simulation);
    CHECK(live.run != nullptr);
    if (live.run != nullptr) {
        CHECK(live.run->final_boss_id != 0);
        CHECK(replay_canonical(live).find("final_boss " + std::to_string(live.run->final_boss_id)) !=
              std::string::npos);
    }
}

struct ReplayStep {
    dcdc::Phase phase = dcdc::Phase::selection;
    dcdc::Id tick = 0;
    dcdc::Id run_id = 0;
    dcdc::Id floor_id = 0;
    unsigned coins = 0;
    int player_health = 0;
    int player_x = 0;
    int player_y = 0;
    bool held_target_occupied = false;
    std::size_t player_triggers = 0;
    bool echo_installed = false;
    int enemy_health_total = 0;
    // Every live enemy's current health by entity id, in the world map's id order. The echo
    // proof needs one target's full, uncapped drop, which a total alone cannot show.
    std::vector<std::pair<dcdc::Id, int>> enemies;
    int expected_weapon_damage = 0;
    bool exit_available = false;
    unsigned attack_cooldown = 0;
    unsigned ability_cooldown = 0;
    unsigned enemy_cooldown = 0;
    dcdc::Id active_item = 0;
    std::string active_modifier;
    std::size_t purchases = 0;
    // Usually zero on this tape: a weapon bought in any window is never re-offered in the same
    // run, so the run-scoped weapon ledger is compared too.
    std::size_t weapons_bought = 0;
};

ReplayStep replay_fact(const dcdc::TestLiveState& live) {
    ReplayStep fact;
    fact.phase = live.phase;
    fact.tick = live.tick;
    if (live.run == nullptr) return fact;

    const dcdc::Run& run = *live.run;
    fact.run_id = run.id;
    fact.floor_id = run.floor_id;
    fact.coins = run.coins;
    fact.attack_cooldown = run.player_attack_cooldown;
    fact.ability_cooldown = run.player_ability_cooldown;
    fact.purchases = run.purchased_offers.size();
    fact.weapons_bought = run.purchased_weapons.size();
    fact.exit_available = dcdc::exit_unlocked(run);
    for (const auto& entry : run.world.entities) {
        if (entry.first == run.player_id) {
            fact.player_health = entry.second.hp;
            fact.player_x = entry.second.position.x;
            fact.player_y = entry.second.position.y;
            fact.player_triggers = entry.second.triggers.size();
            for (const dcdc::TriggerInstance& trigger : entry.second.triggers) {
                if (trigger.definition == "hit_echo") fact.echo_installed = true;
            }
            // A held direction pointing at a live occupant is the commanded move-into-occupied
            // case; the analysis pairs it with an unchanged position on a movement cadence tick.
            if (live.input.has_held) {
                const int target_x = entry.second.position.x + live.input.held_dx;
                const int target_y = entry.second.position.y + live.input.held_dy;
                for (const auto& occupant : run.world.entities) {
                    if (occupant.first == run.player_id) continue;
                    if (occupant.second.position.x == target_x &&
                        occupant.second.position.y == target_y) {
                        fact.held_target_occupied = true;
                    }
                }
            }
        }
        if (entry.second.kind != dcdc::ActorKind::enemy) continue;
        fact.enemy_health_total += entry.second.hp;
        fact.enemies.emplace_back(entry.first, entry.second.hp);
        if (entry.second.cooldown_remaining > fact.enemy_cooldown) {
            fact.enemy_cooldown = entry.second.cooldown_remaining;
        }
    }
    if (const dcdc::Item* weapon = dcdc::active_weapon(run.loadout)) {
        fact.active_item = weapon->id;
        if (!weapon->modifiers.empty()) fact.active_modifier = weapon->modifiers.front();
        // The damage one weapon hit deals before any hit trigger, in the resolver's order:
        // base, then every flat source (the cached passive bonus the engine adds to each hit,
        // the run's weapon bonus, passive instances and the weapon's own instances), then the
        // multipliers in ascending instance order. This tape carries no armor and the wanderer
        // has no actor modifiers, so those two engine flat sources are empty here. The echo's
        // fixed extra point is checked against this value, so "fired" is measured damage.
        int base = 0;
        if (weapon->definition == "blade") base = 3;
        else if (weapon->definition == "wand") base = 2;
        else if (weapon->definition == "ashen_edge") base = 4;
        int flats = run.weapon_damage_bonus + live.passive_damage_bonus;
        for (const dcdc::ModifierInstance& modifier : run.passive_modifiers) {
            if (modifier.kind == dcdc::ModifierKind::flat) flats += modifier.flat;
        }
        for (const dcdc::ModifierInstance& modifier : weapon->modifier_instances) {
            if (modifier.kind == dcdc::ModifierKind::flat) flats += modifier.flat;
        }
        int damage = base + flats;
        std::vector<const dcdc::ModifierInstance*> multipliers;
        for (const dcdc::ModifierInstance& modifier : weapon->modifier_instances) {
            if (modifier.kind == dcdc::ModifierKind::multiplier) multipliers.push_back(&modifier);
        }
        std::sort(multipliers.begin(), multipliers.end(),
                  [](const dcdc::ModifierInstance* left, const dcdc::ModifierInstance* right) {
                      return left->instance_id < right->instance_id;
                  });
        for (const dcdc::ModifierInstance* modifier : multipliers) {
            damage = damage * modifier->numerator / modifier->denominator;
        }
        fact.expected_weapon_damage = damage;
    }
    return fact;
}

// Optional cross-platform artifact: DCDC_REPLAY_TRACE names an explicit output file, and the
// already-computed canonical records are written in binary mode so every platform
// emits LF. Unset means no write, and the caller owns the path (an ignored build directory).
void write_replay_trace(const std::vector<std::string>& states) {
    const char* path = std::getenv("DCDC_REPLAY_TRACE");
    if (path == nullptr || *path == '\0') return;
    std::ofstream output(path, std::ios::out | std::ios::binary | std::ios::trunc);
    for (const std::string& state : states) output << state << '\n';
    output.close();
    CHECK(output.good());
}

struct ReplayResult {
    std::vector<std::string> states;
    std::vector<ReplayStep> facts;
    // What was actually handed to step(): nonempty batches, individual commands and steps that
    // waited on an empty batch. Counted here, not assumed from the tape length.
    std::size_t batches = 0;
    std::size_t commands = 0;
    std::size_t empty_batches = 0;
};

ReplayResult replay_run(dcdc::Simulation& simulation, const std::vector<dcdc::Command>& tape) {
    ReplayResult result;
    result.states.reserve(tape.size());
    result.facts.reserve(tape.size());
    for (const dcdc::Command& command : tape) {
        const std::vector<dcdc::Command> batch{command};
        ++result.batches;
        result.commands += batch.size();
        if (batch.empty()) ++result.empty_batches;
        simulation.step(batch);
        const dcdc::TestLiveState live = dcdc::live_state(simulation);
        result.states.push_back(replay_canonical(live));
        result.facts.push_back(replay_fact(live));
    }
    return result;
}

// Two supplied arena floors: corridor fights, one boss each, so the tape reaches the shop, the
// floor transition, victory, the reset and a second run without touching generation.
std::vector<dcdc::Floor> replay_floors() {
    const std::vector<std::string> rows{"########################", "#......................#",
                                        "########################"};
    // Six regulars pay twelve coins and the floor-one boss five, so one window affords the rolled
    // weapon (6), the sharpen (5) and the hit echo (5). The boss is the shipped sentinel with the
    // boss flag, so the first window is reached without a long warden fight and the player enters
    // floor two healthy enough to win. Armor (6 more) stays unaffordable and is out of scope.
    const std::vector<dcdc::Spawn> first{
        dcdc::Spawn{"sentinel", dcdc::Tile{8, 1}},  dcdc::Spawn{"sentinel", dcdc::Tile{10, 1}},
        dcdc::Spawn{"sentinel", dcdc::Tile{12, 1}}, dcdc::Spawn{"sentinel", dcdc::Tile{14, 1}},
        dcdc::Spawn{"sentinel", dcdc::Tile{17, 1}}, dcdc::Spawn{"sentinel", dcdc::Tile{20, 1}},
        dcdc::Spawn{"sentinel", dcdc::Tile{22, 1}, true}};
    const std::vector<dcdc::Spawn> second{dcdc::Spawn{"warden", dcdc::Tile{22, 1}, true}};
    return {make_arena(rows, dcdc::Tile{1, 1}, dcdc::Tile{22, 1}, first),
            make_arena(rows, dcdc::Tile{1, 1}, dcdc::Tile{22, 1}, second)};
}

// One 24-action cycle that carries every command class, valid and invalid. The unknown
// character is issued first, so it always lands in the selection phase after a ReturnToSelection
// and the next action starts the run. AdvanceFloor is issued once per 240 actions instead, so a
// shop window always sees every offer and the 180-tick ability cooldown expires inside a single
// floor. The shop slots alternate the rolled weapon with one other offer, so whichever action
// opens a window the seventeen coins buy ashen_edge; the rest cover already-bought, unaffordable
// and unknown refusals.
const std::vector<dcdc::Command>& replay_cycle() {
    static const std::vector<dcdc::Command> cycle{
        dcdc::SelectCharacter{"blacksmith"}, dcdc::SelectCharacter{"wanderer"},
        dcdc::SetMovement{1, 0},             dcdc::AttackAt{1, 0},
        dcdc::AttackAt{0, 0},                dcdc::SelectWeapon{0},
        dcdc::SetMovement{1, 1},             dcdc::UseAbility{},
        dcdc::AttackAt{1, 0},                dcdc::BuyOffer{"ashen_edge"},
        dcdc::BuyOffer{"sharpen"},           dcdc::BuyOffer{"ashen_edge"},
        dcdc::BuyOffer{"hit_echo"},          dcdc::AttackAt{1, 1},
        dcdc::SelectWeapon{1},               dcdc::AttackAt{1, 0},
        dcdc::SetMovement{1, 0},             dcdc::SelectWeapon{9},
        dcdc::SetMovement{0, 0},             dcdc::BuyOffer{"elixir"},
        dcdc::UseAbility{},                  dcdc::SetMovement{0, -1},
        dcdc::AttackAt{-1, 0},               dcdc::ReturnToSelection{},
    };
    return cycle;
}

std::vector<dcdc::Command> replay_tape() {
    std::vector<dcdc::Command> tape;
    tape.reserve(kReplayActions);
    for (std::size_t index = 0; index < kReplayActions; ++index) {
        if (index % 240 == 239) {
            tape.push_back(dcdc::AdvanceFloor{});
        } else {
            tape.push_back(replay_cycle()[index % replay_cycle().size()]);
        }
    }
    return tape;
}

struct ReplayDiff {
    std::size_t step = kReplayActions; // index of the first differing action, or no divergence
    ReplayStep left;
    ReplayStep right;
    std::string left_state;
    std::string right_state;
};

ReplayDiff compare_replays(const std::vector<dcdc::Floor>& floors, const std::string& left_content,
                           const std::vector<dcdc::Command>& left_tape, const std::string& right_content,
                           const std::vector<dcdc::Command>& right_tape, unsigned participants = 1) {
    ReplayDiff diff;
    const auto left = arena_simulation(floors, left_content, kReplaySeed, participants);
    const auto right = arena_simulation(floors, right_content, kReplaySeed, participants);
    const std::size_t steps = std::max(left_tape.size(), right_tape.size());
    for (std::size_t index = 0; index < steps; ++index) {
        if (index < left_tape.size()) left->step({left_tape[index]});
        if (index < right_tape.size()) right->step({right_tape[index]});
        const dcdc::TestLiveState left_live = dcdc::live_state(*left);
        const dcdc::TestLiveState right_live = dcdc::live_state(*right);
        const std::string left_state = replay_canonical(left_live);
        const std::string right_state = replay_canonical(right_live);
        if (left_state == right_state) continue;
        diff.step = index;
        diff.left = replay_fact(left_live);
        diff.right = replay_fact(right_live);
        diff.left_state = left_state;
        diff.right_state = right_state;
        return diff;
    }
    diff.step = steps;
    return diff;
}

// Scratch root for the roll control. It must resolve to a child of the working directory whose
// name starts with this test's own prefix, and never to the shipped content directory or one of
// its children. Cleanup is one owned file plus a non-recursive directory removal, so a wrong
// path is refused before anything is written or deleted.
bool replay_scratch_is_safe(const std::string& path) {
    if (path.empty()) return false;
    std::error_code error;
    const std::filesystem::path scratch =
        std::filesystem::weakly_canonical(std::filesystem::absolute(path), error);
    if (error) return false;
    const std::filesystem::path workspace =
        std::filesystem::weakly_canonical(std::filesystem::absolute("."), error);
    if (error) return false;
    const std::filesystem::path content =
        std::filesystem::weakly_canonical(std::filesystem::absolute(g_content_directory), error);
    if (error) return false;
    if (scratch.filename().string().rfind("dcdc_replay_", 0) != 0) return false;
    if (scratch == workspace || scratch == content) return false;
    const std::filesystem::path inside_workspace = scratch.lexically_relative(workspace);
    if (inside_workspace.empty() || inside_workspace.string().rfind("..", 0) == 0) return false;
    const std::filesystem::path inside_content = scratch.lexically_relative(content);
    if (!inside_content.empty() && inside_content.string().rfind("..", 0) != 0) return false;
    return true;
}

// The shipped catalogue with the ashen_edge roll pool reversed: the same seed and item ID then
// select the other modifier, so the negative control exercises a different actual roll instead
// of merely a different seed field. Returns an empty string when the scratch root cannot be
// created safely; the caller then skips the control. It never falls back to a real path.
std::string reversed_roll_catalogue() {
    const std::string directory = "dcdc_replay_scratch";
    if (!replay_scratch_is_safe(directory)) return std::string();
    remove_file(directory + "/catalogue.json"); // this test's one file, then an empty directory
    remove_directory(directory);
    if (!make_directory(directory)) return std::string();
    if (!replay_scratch_is_safe(directory)) return std::string();
    nlohmann::json content = nlohmann::json::parse(
        read_text(g_content_directory + "/catalogue.json"), nullptr, false);
    if (content.is_discarded()) return std::string();
    bool reversed = false;
    for (auto& weapon : content["weapons"]) {
        if (weapon["id"] != "ashen_edge") continue;
        if (weapon["roll_pool"].size() != 2) continue;
        std::swap(weapon["roll_pool"][0], weapon["roll_pool"][1]);
        reversed = true;
    }
    if (!reversed) return std::string();
    write_text(directory + "/catalogue.json", content.dump(2));
    return directory;
}

// The canonical state without the monotonic tick. Non-vacuity counters use this so a per-step
// tick cannot inflate them; the replay comparison itself stays tick-exact.
std::string replay_body(const std::string& state) {
    const std::size_t phase = state.find(" phase ");
    return phase == std::string::npos ? state : state.substr(phase);
}

void test_replay_of_one_thousand_actions() {
    const std::vector<dcdc::Floor> floors = replay_floors();
    const std::vector<dcdc::Command> tape = replay_tape();
    CHECK_EQ(tape.size(), kReplayActions);

    const auto first = arena_simulation(floors, g_content_directory, kReplaySeed);
    const auto second = arena_simulation(floors, g_content_directory, kReplaySeed);
    const ReplayResult a = replay_run(*first, tape);
    const ReplayResult b = replay_run(*second, tape);

    // Two independently loaded catalogues and simulations must agree at every step.
    std::size_t mismatch = tape.size();
    for (std::size_t index = 0; index < a.states.size() && index < b.states.size(); ++index) {
        if (a.states[index] == b.states[index]) continue;
        mismatch = index;
        break;
    }
    CHECK_EQ(a.states.size(), tape.size());
    CHECK_EQ(mismatch, tape.size());
    if (mismatch < a.states.size()) {
        std::cerr << "engine_tests.cpp: replay diverged at action " << mismatch << "\n  first:  "
                  << a.states[mismatch] << "\n  second: " << b.states[mismatch] << "\n";
    }

    // The same tape at four participants uses the existing worker configuration only.
    const auto concurrent = arena_simulation(floors, g_content_directory, kReplaySeed, 4);
    const ReplayResult c = replay_run(*concurrent, tape);
    std::size_t concurrent_mismatch = tape.size();
    for (std::size_t index = 0; index < a.states.size() && index < c.states.size(); ++index) {
        if (a.states[index] == c.states[index]) continue;
        concurrent_mismatch = index;
        break;
    }
    CHECK_EQ(concurrent_mismatch, tape.size());
    if (concurrent_mismatch < a.states.size()) {
        std::cerr << "engine_tests.cpp: replay diverged with four participants at action "
                  << concurrent_mismatch << "\n  one:  " << a.states[concurrent_mismatch]
                  << "\n  four: " << c.states[concurrent_mismatch] << "\n";
    }

    // Opt-in artifact for the cross-platform byte comparison: the same strings already compared
    // here, never a re-serialization from the view or a hash summary.
    write_replay_trace(a.states);

    std::set<std::string> distinct;
    std::size_t running = 0;
    std::size_t selection = 0;
    std::size_t terminal = 0;
    std::size_t changed = 0;
    std::size_t floor_two = 0;
    std::size_t victories = 0;
    std::size_t defeats = 0;
    std::size_t purchases = 0;
    std::size_t ability_high = 0;
    std::size_t ability_zero = 0;
    std::size_t ability_reused = 0;
    std::size_t attack_high = 0;
    std::size_t enemy_high = 0;
    std::size_t trigger_steps = 0;
    std::size_t echo_fired = 0;
    std::size_t occupied_attempts = 0;
    std::size_t late_run = 0;
    unsigned peak_coins = 0;
    int lowest_health = 10;
    int floor_two_health = 0;
    dcdc::Id last_floor = 0;
    std::size_t accepted_roll = tape.size();
    std::size_t echo_step = tape.size();
    int echo_drop = 0;
    std::vector<std::string> echo_evidence;
    std::set<dcdc::Id> runs;
    for (std::size_t index = 0; index < a.facts.size(); ++index) {
        const ReplayStep& fact = a.facts[index];
        switch (fact.phase) {
        case dcdc::Phase::running: ++running; break;
        case dcdc::Phase::selection: ++selection; break;
        case dcdc::Phase::victory: ++victories; ++terminal; break;
        case dcdc::Phase::defeat: ++defeats; ++terminal; break;
        }
        distinct.insert(replay_body(a.states[index]));
        if (index > 0 && replay_body(a.states[index]) != replay_body(a.states[index - 1])) {
            ++changed;
        }
        if (fact.echo_installed) ++trigger_steps;
        // The echo fired only when its extra point is measured on a surviving target: exactly
        // one enemy lost health, it is still alive afterwards (so the resolver applied the whole
        // operation instead of capping it at the remaining health), and the drop is this
        // weapon's pre-trigger damage plus the echo's fixed one. A killing blow cannot qualify,
        // because its drop is capped at the health it had left.
        if (index > 0) {
            const ReplayStep& previous = a.facts[index - 1];
            if (previous.echo_installed &&
                previous.expected_weapon_damage == fact.expected_weapon_damage &&
                previous.enemies.size() == fact.enemies.size()) {
                int damaged = 0;
                int drop = 0;
                dcdc::Id target = 0;
                int before_hp = 0;
                int after_hp = 0;
                bool same_targets = true;
                for (std::size_t enemy = 0; enemy < fact.enemies.size(); ++enemy) {
                    if (previous.enemies[enemy].first != fact.enemies[enemy].first) {
                        same_targets = false;
                        break;
                    }
                    if (previous.enemies[enemy].second == fact.enemies[enemy].second) continue;
                    ++damaged;
                    target = fact.enemies[enemy].first;
                    before_hp = previous.enemies[enemy].second;
                    after_hp = fact.enemies[enemy].second;
                    drop = before_hp - after_hp;
                }
                if (same_targets && damaged == 1 && after_hp > 0 &&
                    fact.expected_weapon_damage > 0 &&
                    drop == fact.expected_weapon_damage + 1) {
                    ++echo_fired;
                    if (echo_step == tape.size()) {
                        echo_step = index;
                        echo_drop = drop;
                    }
                    echo_evidence.push_back("action " + std::to_string(index) + " enemy " +
                                            std::to_string(target) + " hp " +
                                            std::to_string(before_hp) + "->" +
                                            std::to_string(after_hp) + " drop " +
                                            std::to_string(drop) + " = expected " +
                                            std::to_string(fact.expected_weapon_damage) + " + 1");
                }
            }
        }
        // A commanded move into an occupied tile on a cadence tick that did not move the player.
        if (fact.tick % 6 == 0 && fact.held_target_occupied && index > 0 &&
            fact.player_x == a.facts[index - 1].player_x &&
            fact.player_y == a.facts[index - 1].player_y) {
            ++occupied_attempts;
        }
        if (fact.floor_id >= 2) ++floor_two;
        if (fact.floor_id >= 2 && last_floor < 2 && floor_two_health == 0) {
            floor_two_health = fact.player_health;
        }
        if (fact.floor_id != 0) last_floor = fact.floor_id;
        if (fact.phase == dcdc::Phase::running) lowest_health = std::min(lowest_health, fact.player_health);
        if (fact.run_id >= 2) ++late_run;
        if (fact.run_id != 0) runs.insert(fact.run_id);
        peak_coins = std::max(peak_coins, fact.coins);
        purchases = std::max(purchases, fact.purchases);
        if (!fact.active_modifier.empty() && accepted_roll == tape.size()) accepted_roll = index;
        if (fact.ability_cooldown > 170) ++ability_high;
        if (index > 0 && a.facts[index - 1].ability_cooldown > 0 && fact.ability_cooldown == 0) {
            ++ability_zero;
        }
        if (index > 0 && a.facts[index - 1].ability_cooldown == 0 &&
            fact.ability_cooldown > 170 && ability_zero > 0) {
            ++ability_reused;
        }
        if (fact.attack_cooldown > 0) ++attack_high;
        if (fact.enemy_cooldown > 0) ++enemy_high;
    }

    std::cout << "replay: " << tape.size() << " timeline entries stepped, both simulations identical\n"
              << "  command transport: " << a.batches << " nonempty batches, " << a.commands
              << " individual commands, " << a.empty_batches << " empty wait ticks\n"
              << "  running/selection/terminal steps: " << running << '/' << selection << '/' << terminal
              << "\n  tick-free state changes: " << changed << ", distinct bodies: " << distinct.size()
              << "\n  echo-installed steps: " << trigger_steps << ", echo-fired hits: " << echo_fired
              << " (first at action " << echo_step << ", survivor drop " << echo_drop << " = expected "
              << (echo_step < a.facts.size() ? a.facts[echo_step].expected_weapon_damage : 0)
              << " + 1)"
              << ", blocked occupied-move attempts: " << occupied_attempts << "\n"
              << "  distinct runs: " << runs.size() << ", floor-two steps: " << floor_two
              << ", victories: " << victories << ", defeats: " << defeats << "\n"
              << "  peak coins: " << peak_coins << ", purchases per run: " << purchases
              << "\n  ability cooldown high/expired/reused steps: " << ability_high << '/'
              << ability_zero << '/' << ability_reused << "\n"
              << "  attack-cooldown steps: " << attack_high << ", enemy-cooldown steps: " << enemy_high
              << "\n  first accepted buy with a rolled modifier: action " << accepted_roll
              << "\n  health entering floor two: " << floor_two_health
              << ", lowest running health: " << lowest_health << "\n";
    for (const std::string& evidence : echo_evidence) {
        std::cout << "  echo survivor proof: " << evidence << "\n";
    }

    // Coverage claims read from the tape itself: the unknown character really was consumed in the
    // selection phase without starting a run, and a diagonal movement command really is present.
    bool unknown_selection = false;
    bool diagonal_move = false;
    for (std::size_t index = 0; index < tape.size(); ++index) {
        if (const auto* selection = std::get_if<dcdc::SelectCharacter>(&tape[index])) {
            if (selection->definition == "blacksmith" &&
                a.facts[index].phase == dcdc::Phase::selection && a.facts[index].run_id == 0) {
                unknown_selection = true;
            }
        }
        if (const auto* movement = std::get_if<dcdc::SetMovement>(&tape[index])) {
            if (movement->dx != 0 && movement->dy != 0) diagonal_move = true;
        }
    }
    CHECK(unknown_selection);
    CHECK(diagonal_move);

    // Non-vacuity: the tape must live in a playing run, change state often and reach every
    // branch the contract names. A tape that ends (or idles) in a terminal phase proves nothing.
    // Exactly one nonempty batch per timeline entry, one command in each, no empty wait tick.
    CHECK_EQ(a.batches, tape.size());
    CHECK_EQ(a.commands, tape.size());
    CHECK_EQ(a.empty_batches, 0);
    CHECK(running > 850);
    CHECK(terminal < 80); // each victory waits for the next ReturnToSelection in the cycle
    CHECK(selection < 80);
    CHECK(changed > 300);
    CHECK(distinct.size() > 300);
    CHECK(trigger_steps > 0);
    CHECK(echo_fired > 0);
    CHECK(occupied_attempts > 0);
    CHECK(floor_two > 0);
    CHECK(victories > 0);
    CHECK(runs.size() >= 2);
    CHECK_EQ(late_run > 0, true);
    CHECK(peak_coins >= 17);
    CHECK(purchases >= 3);
    CHECK(accepted_roll < tape.size());
    CHECK(ability_high > 0);
    CHECK(ability_zero > 0);
    CHECK(ability_reused > 0);
    CHECK(attack_high > 0);
    CHECK(enemy_high > 0);
    CHECK(a.facts.back().phase == dcdc::Phase::running);
}

void test_replay_negative_controls() {
    const std::vector<dcdc::Floor> floors = replay_floors();
    const std::vector<dcdc::Command> tape = replay_tape();

    // Locate the first accepted rolled purchase in the baseline: coins drop by six and the
    // active weapon gains an installed modifier.
    const auto baseline = arena_simulation(floors, g_content_directory, kReplaySeed);
    const ReplayResult reference = replay_run(*baseline, tape);
    std::size_t roll_step = tape.size();
    for (std::size_t index = 1; index < reference.facts.size(); ++index) {
        if (reference.facts[index].active_modifier.empty()) continue;
        if (!reference.facts[index - 1].active_modifier.empty()) continue;
        roll_step = index;
        break;
    }
    CHECK(roll_step < tape.size());
    if (roll_step >= tape.size()) return;

    // A: one adjacent movement/attack pair swapped (cycle positions 2 and 3 of a mid-tape
    // cycle). The swapped action's private input disagrees at that same action: one records
    // the held direction, the other a pending attack.
    const std::size_t swap_step = 242;
    std::vector<dcdc::Command> swapped = tape;
    std::swap(swapped[swap_step], swapped[swap_step + 1]);
    const ReplayDiff reorder =
        compare_replays(floors, g_content_directory, tape, g_content_directory, swapped);
    std::cout << "replay control A (swap actions " << swap_step << " and " << swap_step + 1
              << "): first divergence at action " << reorder.step << "\n";
    CHECK_EQ(reorder.step, swap_step);

    // B: the accepted buy is dropped while the action timeline stays aligned, so only the
    // purchase is missing. Coins and the loadout differ at that step.
    std::vector<dcdc::Command> dropped = tape;
    dropped[roll_step] = dcdc::ReturnToSelection{}; // ignored while running: no purchase
    const ReplayDiff drop =
        compare_replays(floors, g_content_directory, tape, g_content_directory, dropped);
    std::cout << "replay control B (drop the buy at action " << roll_step
              << "): first divergence at action " << drop.step << "\n";
    CHECK_EQ(drop.step, roll_step);
    CHECK_EQ(drop.left.coins + 6, drop.right.coins);
    CHECK(!drop.left.active_modifier.empty());
    CHECK(drop.right.active_modifier.empty());

    // C: the same seed, tape and item identity over a catalogue whose roll pool order is
    // reversed. Only the actual rolled modifier may differ. The guard is proved without
    // touching a real path: the shipped directory and its relatives are refused, this test's
    // own scratch name is the only accepted one.
    CHECK(!replay_scratch_is_safe(g_content_directory));
    CHECK(!replay_scratch_is_safe("data"));
    CHECK(!replay_scratch_is_safe(".."));
    CHECK(replay_scratch_is_safe("dcdc_replay_scratch"));
    const std::string reversed = reversed_roll_catalogue();
    CHECK(!reversed.empty() && reversed != g_content_directory);
    if (reversed.empty()) return; // never clean up or read a fallback path
    const ReplayDiff roll = compare_replays(floors, g_content_directory, tape, reversed, tape);
    std::cout << "replay control C (reversed roll pool): first divergence at action " << roll.step
              << " | left " << roll.left.active_modifier << " coins " << roll.left.coins << " item "
              << roll.left.active_item << " | right " << roll.right.active_modifier << " coins "
              << roll.right.coins << " item " << roll.right.active_item << "\n";
    CHECK_EQ(roll.step, roll_step);
    CHECK(!roll.left.active_modifier.empty());
    CHECK(!roll.right.active_modifier.empty());
    CHECK(roll.left.active_modifier != roll.right.active_modifier);
    CHECK_EQ(roll.left.coins, roll.right.coins);
    CHECK_EQ(roll.left.active_item, roll.right.active_item);

    remove_file(reversed + "/catalogue.json"); // the scratch file this test created
    remove_directory(reversed);
}

int main(int argc, char** argv) {
    // The only option is a bounded run: it drops the 10,000-floor campaign and nothing else.
    // Any other argument is the content directory, as before.
    bool skip_generation_campaign = false;
    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "--skip-generation-campaign") {
            skip_generation_campaign = true;
            continue;
        }
        g_content_directory = argument;
    }

    try {
        test_catalogue();
        test_fixture_floor();
        test_can_enter_rules();
        test_initial_selection_view();
        test_selection_starts_fixture_run();
        test_invalid_selection_is_ignored();
        test_movement_reaches_tile();
        test_enemy_blocks_tile();
        test_wall_blocks_tile();
        test_clear_input_stops_movement();
        test_view_is_detached();
        test_replay_is_deterministic();
        test_invalid_catalogue_is_rejected();
        test_generated_floor_shape();
        test_forced_fallback();
        test_is_playable_rejects_isolated_boss();
        test_regression_seed_three_difficulty_one();
        test_enemy_can_strike_rule();
        test_archer_strikes_along_an_open_ray();
        test_archer_ray_requires_a_clear_cardinal_line();
        test_archer_strike_is_rechecked_after_movement();
        test_projectile_shot_telegraphs_and_hits_through_the_resolver();
        test_projectile_misses_a_moving_target();
        test_projectile_travel_stops_at_walls_and_expires();
        test_projectile_state_resets_on_a_floor_change_and_a_new_run();
        test_generation_roster_by_difficulty();
        test_archer_trigger_resolves_through_the_shared_path();
        test_sentinel_on_the_only_approach_blocks_the_boss();
        test_attack_rules_and_weapon_switch();
        test_ranged_attack_out_of_range_is_ignored();
        test_attack_cadence();
        test_passive_bonus_changes_damage();
        test_dead_enemy_does_not_act();
        test_exit_requires_boss_and_carries_player();
        test_coins_start_at_zero_and_each_defeat_pays_once();
        test_boss_pays_five_and_coins_carry_across_floors();
        test_shop_sells_bandage_and_sharpen_once();
        test_sharpen_adds_one_damage_for_the_rest_of_the_run();
        test_hit_echo_is_bought_once_per_run_and_carries_across_floors();
        test_hit_echo_resets_with_a_new_run();
        test_hit_echo_hides_without_a_live_player();
        test_spiked_vest_requires_open_shop_balance_and_player();
        test_spiked_vest_is_bought_once_and_carries_across_floors();
        test_spiked_vest_resets_with_a_new_run();
        test_spiked_vest_identities_are_stable();
        test_loot_drop_is_seeded_and_published();
        test_loot_pickup_uses_the_armor_path();
        test_loot_restriction_refuses_without_loss();
        test_loot_replaces_the_body_item_and_applies_on_the_next_floor();
        test_focusing_lens_is_bought_once_and_carries_across_floors();
        test_focusing_lens_rejections_allocate_nothing();
        test_focusing_lens_applies_to_both_magic_roots();
        test_weapon_roll_vectors_are_locked();
        test_ashen_edge_replaces_only_the_active_slot();
        test_ashen_edge_flat_sources_apply_before_the_rolled_multiplier();
        test_ashen_edge_keeps_its_definition_modifiers();
        test_ashen_edge_rejections_allocate_nothing();
        test_ashen_edge_resets_with_a_new_run();
        test_ember_staff_chain_cast_through_a_wall();
        test_ember_staff_arc_choice_is_nearest_then_id();
        test_ember_staff_roots_fire_triggers_and_clear_the_boss();
        test_ember_staff_purchase_route_applies_sharpen();
        test_ember_staff_shop_offer_and_ledger();
        test_ember_staff_rejections_allocate_nothing();
        test_ember_staff_is_buyable_by_vanguard();
        test_ember_staff_resets_with_a_new_run();
        test_ability_targets_are_live_and_ordered();
        test_ability_damages_radius_two_with_fixed_damage();
        test_ability_cooldown_is_independent_and_resets();
        test_ability_runs_actor_triggers_and_awards_the_defeat();
        test_vanguard_cleave_is_fixed_and_close_quarters();
        test_full_health_hides_bandage_but_keeps_sharpen();
        test_a_lost_run_pays_no_coins();
        test_player_death_is_defeat();
        test_participant_counts_are_equivalent();
        test_generated_expedition_completes();
        test_generated_five_floor_expedition_completes();
        test_floor_count_is_bounded();
        test_three_and_four_floor_runs_end_on_their_final_boss();
        test_five_floor_arena_lifecycle();
        test_default_two_floor_control();
        test_run_carries_identity_and_effects_across_floors();
        test_five_floor_victory_grants_one_reward();
        test_five_floor_defeat_grants_nothing();
        test_five_floor_final_encounter_transition();
    test_final_encounter_canonical_serialization();
        test_five_floor_final_encounter_defeat_grants_nothing();
        test_five_floor_final_encounter_gates_the_reward();
        test_runs_without_a_profile_have_no_reward_key();
        test_fixture_scenario_never_opens_the_profile();
        test_profile_upgrade_applies_from_the_first_attack();
        test_victory_grants_one_upgrade_that_the_next_run_applies();
        test_profile_write_failure_keeps_the_run_and_retries();
        test_victory_retries_an_unallocated_run_key();
        test_pending_reward_survives_a_restart_and_keeps_the_new_identity();
        test_locked_vanguard_stays_hidden_without_an_unlock();
        test_victory_unlocks_vanguard_for_a_later_selection();
        test_unlock_survives_a_restart_and_a_profile_refresh();
        test_victory_unlock_retries_with_the_upgrade();
        test_replay_of_one_thousand_actions();
        test_replay_negative_controls();
        if (skip_generation_campaign) {
            std::cout << "floor generation: campaign skipped\n";
        } else {
            test_generation_of_ten_thousand_floors();
        }
    } catch (const std::exception& error) {
        std::cerr << "engine_tests: unexpected exception: " << error.what() << "\n";
        return 1;
    }

    if (g_failures == 0) {
        std::cout << "dcdc engine tests: all checks passed\n";
        return 0;
    }
    std::cerr << "dcdc engine tests: " << g_failures << " check(s) failed\n";
    return 1;
}
