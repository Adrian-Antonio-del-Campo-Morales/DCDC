# Core simulation build and tests

The core advances the fixture and expedition scenarios without a browser or network connection.

## Prerequisites

* CMake 3.16 or newer with Ninja.
* The MSYS2 toolchain under `C:/msys64/mingw64`: GCC 15.2 (`g++.exe`),
  `nlohmann/json` (`mingw-w64-x86_64-nlohmann-json`). The native suite uses its own check runner.
* A C++17 compiler that provides `std::variant`, `std::optional` and `std::thread`.
  The MinGW.org GCC 6.3 first on `PATH` on this machine does not.
* `nlohmann_json` and threads are resolved by `core.cmake`, so every configure passes
  `-DCMAKE_PREFIX_PATH="C:/msys64/mingw64"`.

## Building the core

`engine/CMakeLists.txt` includes `core.cmake` when it is present, so the core library, this
suite and the host build in one tree:

```sh
cmake -S engine -B build/host-agent -G Ninja \
      -DCMAKE_CXX_COMPILER="C:/msys64/mingw64/bin/g++.exe" \
      -DCMAKE_PREFIX_PATH="C:/msys64/mingw64" \
      -DCMAKE_BUILD_TYPE=Debug
cmake --build build/host-agent --parallel
ctest --test-dir build/host-agent --output-on-failure
```

That route needs libwebsockets for the host targets; `engine/HOST.md` lists it with the rest of
the host prerequisites. To compile and test the core alone, without those dependencies, use a
temporary driver outside the repository:

```sh
mkdir -p "$TEMP/dcdc-core-driver"
cat > "$TEMP/dcdc-core-driver/CMakeLists.txt" <<'DRIVER'
cmake_minimum_required(VERSION 3.16)
project(dcdc_core_driver CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include("D:/DEVEL/DCDC/engine/core.cmake")
DRIVER
```

Configure, build and test in a separate build directory:

```sh
(
  export PATH="/c/msys64/mingw64/bin:/c/Program Files/CMake/bin:/c/Windows/System32:/c/Windows"
  cmake -S "$(cygpath -m "$TEMP")/dcdc-core-driver" \
        -B "$(cygpath -m "$TEMP")/dcdc-core-driver/build" \
        -G Ninja \
        -DCMAKE_PREFIX_PATH="C:/msys64/mingw64" \
        -DCMAKE_CXX_COMPILER="C:/msys64/mingw64/bin/g++.exe" \
        -DCMAKE_BUILD_TYPE=Release
  cmake --build "$(cygpath -m "$TEMP")/dcdc-core-driver/build"
  ctest --test-dir "$(cygpath -m "$TEMP")/dcdc-core-driver/build" --output-on-failure
)
```

Run the executable directly to read the generation report and the expedition summary, which
`ctest` hides on success:

```sh
"$(cygpath -m "$TEMP")/dcdc-core-driver/build/dcdc_engine_tests.exe"
```

## Scenarios

`SimulationConfig::scenario` selects the rule set explicitly:

* `Scenario::fixture` (default) keeps the first-delivery movement sandbox: the fixed floor,
  the wanderer and one sentinel, selection, held movement every sixth tick, blocking, and
  detached views. Enemy AI, combat and the exit stay off so the earlier regressions and the
  host/browser fixture scenario keep their exact behavior.
* `Scenario::expedition` runs the two-floor game: both weapons, combat, enemy AI, bosses,
  the exit and victory/defeat. `seed` reproduces the generated floors and every decision.

`SimulationConfig::participants` is the number of enemy-intent partitions: `1` evaluates
inline, `2` and `4` evaluate the same partitions on worker threads.

## Native API (`simulation.hpp`)

### Commands

| Command | Meaning | Invalid input |
| --- | --- | --- |
| `SelectCharacter{definition}` | Start run 1 on floor 1 | Ignored outside `selection`, for unknown IDs and for enemy definitions |
| `SetMovement{dx,dy}` | Retain a direction: stationary or one cardinal step | Ignored outside `running`, and at resolution by walls, bounds and occupancy |
| `AttackAt{dx,dy}` | Attack along one cardinal direction | Ignored when stationary, diagonal, when the active slot is empty, when the cadence is still running, and when nothing is in reach. A rejected intent deals no damage and does not consume the cadence |
| `SelectWeapon{slot}` | Choose a weapon slot, zero-based | Ignored for an empty or out-of-range slot |
| `AdvanceFloor{}` | Leave through the exit | Ignored unless the current floor's boss is already defeated |

Directions are integer tiles from the top left, `x` right and `y` down. Melee weapons hit the
adjacent tile; ranged weapons hit the first live enemy on the ray, stopping at walls, within
the weapon range. Damage is the weapon damage plus the player's passive bonuses. An attack
sets the active weapon's cooldown, which is decremented once per tick, so `cooldown_ticks`
is the number of ticks until the next attack.

### Public view

`GameView` keeps the first-delivery fields (`phase`, `tick`, `run_id`, `floor_id`, `floor`,
`player_id`, `characters`, `entities`) and adds:

* `weapons`: available slots in slot order, each with `slot`, `definition`, `kind`, `damage`,
  `range` and `cooldown_ticks`;
* `active_weapon_slot`: selected slot, `-1` when the player holds no weapon;
* `player_health`: convenience copy of the player's current hit points;
* `ticks_until_attack`: cadence remaining, `0` when an attack is allowed;
* `exit_available`: true when the floor boss is dead and `AdvanceFloor` is accepted.

Each `ActorView` carries `boss`, so the interface can distinguish the floor boss without
knowing content IDs. `Phase` is `selection`, `running`, `victory` or `defeat`.

### Example: ranged attack with the second weapon

```cpp
dcdc::SimulationConfig config;
config.content_directory = "data";
config.seed = 7;
config.scenario = dcdc::Scenario::expedition;
const std::unique_ptr<dcdc::Simulation> simulation = dcdc::make_simulation(config);

simulation->step({dcdc::SelectCharacter{"wanderer"}});
simulation->step({dcdc::SelectWeapon{1}});   // slot 1 is the ranged "wand"
simulation->step({dcdc::AttackAt{1, 0}});    // fire east along the tile row

const dcdc::GameView view = simulation->view();
// view.weapons[1].definition == "wand", damage 2 + keen_edge 2,
// view.ticks_until_attack == 18, and the first enemy on the ray lost 4 HP.
```

`AttackAt{0, 0}` and `AttackAt{1, 1}` are invalid: they are ignored, deal no damage and leave
`ticks_until_attack` at `0`.

### Example: leaving a cleared floor

```cpp
dcdc::GameView view = simulation->view();
if (view.exit_available) {
    simulation->step({dcdc::AdvanceFloor{}});
    view = simulation->view();
    // view.floor_id == 2; player health, both weapons and the active slot are retained;
    // entity IDs continue from the previous floor and are never reused.
}
```

## Expedition rules

* Fixed tick order: 1 input (commands in the supplied order, weapon selection applied before
  attacks), 2 enemy decisions against one frozen tick-start snapshot, 3 movement in ascending
  actor ID (player is ID 1, so the player moves first and contested tiles resolve to the lower
  ID), 4 combat by actor ID then intention order, 5 finalize: remove defeated entities, mark
  the boss defeat, evaluate the exit and the run outcome once.
* Enemies decide individually: attack when the player is within `attack_range` and their
  cooldown is ready, otherwise step toward the player along the dominant axis on every sixth
  tick. Enemy attacks are re-checked against positions and cooldowns at resolution time, so a
  player who moved out of reach avoids the hit.
* The first boss death sets `exit_available`; the player chooses when to send `AdvanceFloor`.
  The second boss death wins the run. Player death loses it, and a same-tick double death is a
  defeat.
* `start_run` installs the character's loadout (both weapons, active slot 0) and the floor's
  spawns; `advance_floor` keeps health, loadout and ID allocation.
* Enemy decisions are partitioned across `participants` and each partition writes its own
  result slots; results merge in ascending entity ID without locks. One participant evaluates
  inline.

## Content

`engine/src/content.cpp` reads `catalogue.json` from `SimulationConfig::content_directory`
with `nlohmann::json` and rejects invalid data with the file and field. The format is
documented in `data/README.md`. The passive `keen_edge` adds a flat damage bonus to the
holder's attacks; the native suite runs the same attack with and without it and compares the
target's health.

## Verification

The native suite covers, in one executable:

* catalogue validation and rejection cases;
* the fixture regressions: selection, movement to `(2,1)`, the sentinel at `(3,1)` and the wall
  at `(2,2)`, `clear_input`, detached views and replay determinism;
* floor generation: `is_playable` with blocking spawns, boss isolation, the seed 3 / difficulty
  1 regression, forced fallback, and the 10,000-floor campaign
  with an independent flood fill;
* the expedition: attack direction and invalid intents, ranged range, weapon switching,
  cadence, dead enemies that do not act, the catalogue passive with and without, the exit
  locked before the boss, health/loadout/active-slot retention and ID continuity across the
  transition, victory, defeat, and 1/2/4 participant equivalence over 240 ticks;
* a full expedition on generated floors, driving the player with BFS, attacking adjacent
  enemies and leaving through the exit.

Last run on this machine (GCC 15.2, Ninja, `C:/msys64/mingw64`):

```
generated expedition: seed 5 finished in 294 ticks
floor generation: 10000 floors across difficulties 1-5
  valid on first attempt: 7693
  needed retries:         2307
  used the fallback:      0
  blocked mandatory goal: 0
  blocked boss:           0
  invalid spawn tiles:    0
  validation mismatches:  0
dcdc engine tests: all checks passed
```

## Notes for the host and browser agents

The extension is additive: existing `GameView` fields, `Command` alternatives and the behavior
of `Scenario::fixture` are unchanged. The host already consumes all of it, so nothing on this
page is pending host work:

* protocol v2 publishes `phase` as `selection`, `running`, `victory` or `defeat` (`phase_name`
  in `engine/src/connection.cpp`). A v2 delta never crosses a phase change: it returns empty and
  the publication falls back to a snapshot, so both terminal phases reach the client as a full
  baseline instead of a changed field.
* v2 snapshots also carry `weapons`, `activeWeaponSlot`, `playerHealth`, `ticksUntilAttack`,
  `exitAvailable` and `boss` on every actor; v2 deltas carry only the fields that changed and
  send `view: null` when none did. `decode_command` accepts `attack`, `selectWeapon` and
  `advanceFloor` alongside the v1 intents.
* protocol v1 still reports every non-selection phase as `"running"` and omits the new fields.
  That is deliberate, not pending work: v1 is accepted only on the fixture host, which has no
  loadout, exit or terminal phase. `engine/HOST.md`, `docs/protocol-v2.md` and
  `contracts/expedition-v2.json` document the wire; the browser picks the end screen from
  `phase`.

`make_arena_simulation` in `engine/src/test_arena.hpp` is internal test support only.
`engine/src/test_navigation.hpp` is the same kind of support: it holds the breadth-first step
both native suites use to walk a published floor (`engine_tests.cpp` inside the engine's tick
loop, `host_tests.cpp` through the WebSocket host), with no dependency on either suite.

## Not implemented here

* Metaprogression (SQLite), shops, armor and the large catalogue remain for another milestone.
* `combat.hpp`, `enemies.hpp` and `effects.hpp` keep their later-milestone declarations; the
  expedition rules currently live in `simulation.cpp`.
* Enemy AI is a greedy step with one perpendicular fallback, not a path search.
* The single passive kind is a flat damage bonus; there are no armor or on-hit effects yet.
* The fixture scenario deliberately keeps enemy AI and combat off.
