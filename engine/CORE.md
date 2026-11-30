# Core simulation build and tests

The core advances the fixture and expedition scenarios without a browser or network connection.

## Prerequisites

* CMake 3.16 or newer with Ninja.
* The MSYS2 toolchain under `C:/msys64/mingw64`: GCC 15.2 (`g++.exe`),
  `nlohmann/json` (`mingw-w64-x86_64-nlohmann-json`) and SQLite 3
  (`mingw-w64-x86_64-sqlite3`). The native suites use their own check runner.
* `libsqlite3-0.dll` on `PATH` while the tests run; ninja and CTest inherit the shell's `PATH`.
* A C++17 compiler that provides `std::variant`, `std::optional` and `std::thread`.
  The MinGW.org GCC 6.3 first on `PATH` on this machine does not.
* `nlohmann_json`, SQLite3 and threads are resolved by `core.cmake`, so every configure passes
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

The same executable accepts `--skip-generation-campaign`: it drops only the 10,000-floor
campaign and keeps every other check, for a bounded run. Any other argument is still the
content directory. The campaign runs by default, and `ctest` invokes the suite without the
flag, so the registered entry keeps it.

## Scenarios

`SimulationConfig::scenario` selects the rule set explicitly:

* `Scenario::fixture` (default) keeps the first-delivery movement sandbox: the fixed floor,
  the wanderer and one sentinel, selection, held movement every sixth tick, blocking, and
  detached views. Enemy AI, combat and the exit stay off so the earlier regressions and the
  host/browser fixture scenario keep their exact behavior.
* `Scenario::expedition` runs the expedition: both weapons, combat, enemy AI, bosses, the
  exit and victory/defeat. `floors` selects 2 to 5 floors (default 2); each floor before the
  last opens its exit and shop, and the last boss wins the run. `seed` reproduces the
  generated floors and every decision.

`SimulationConfig::participants` is the number of enemy-intent partitions: `1` evaluates
inline, `2` and `4` evaluate the same partitions on worker threads.

## Native API (`simulation.hpp`)

### Commands

| Command | Meaning | Invalid input |
| --- | --- | --- |
| `SelectCharacter{definition}` | Start the next run on floor 1 | Ignored outside `selection`, for unknown IDs, for enemy definitions and for a character whose catalogue `unlock` the loaded profile does not hold |
| `SetMovement{dx,dy}` | Retain a direction: stationary or one cardinal step | Ignored outside `running`, and at resolution by walls, bounds and occupancy |
| `AttackAt{dx,dy}` | Attack along one cardinal direction | Ignored when stationary, diagonal, when the active slot is empty, when the cadence is still running, and when nothing is in reach. A rejected intent deals no damage and does not consume the cadence |
| `SelectWeapon{slot}` | Choose a weapon slot, zero-based | Ignored for an empty or out-of-range slot |
| `AdvanceFloor{}` | Leave through the exit | Ignored unless the run is running and the current floor's boss is defeated |
| `BuyOffer{offer}` | Buy one shop offer by id | Ignored when the shop is closed, the offer is unknown or already bought, or the balance is short |
| `UseAbility{}` | Use the character's active ability | Ignored outside `running`, by a character without an ability, and while its independent cooldown is still running |
| `ReturnToSelection{}` | Leave a finished expedition | Ignored while the run is still running; the next selection allocates a new run |

Directions are integer tiles from the top left, `x` right and `y` down. Melee weapons hit the
adjacent tile; ranged weapons hit the first live enemy on the ray, stopping at walls, within
the weapon range. Damage is the weapon damage plus the player's passive bonuses, the run's
sharpen bonus and the permanent upgrade bonus read from the profile. An attack sets the active
weapon's cooldown, which is decremented once per tick, so `cooldown_ticks` is the number of
ticks until the next attack. The character ability is separate: it resolves in the same combat
phase after the player's weapon attacks, deals exactly its catalogue `damage` to every live
enemy within `radius` Manhattan tiles in ascending entity ID (diagonals included, distance 3
excluded) with an empty damage build, and sets its own `cooldown_ticks` when it resolves.
Readiness is checked there, after that tick's decrement, exactly like the weapon cadence, so
it is usable again exactly `cooldown_ticks` ticks after a use. No weapon, passive, sharpen,
profile or armor bonus applies to it; the actor's hit and defeat triggers, defeat coins and
finalization still run through the shared effects path.

### Public view

`GameView` keeps the first-delivery fields (`phase`, `tick`, `run_id`, `floor_id`, `floor`,
`player_id`, `characters`, `entities`) and adds:

* `characters`: the selectable player definitions: every character without an `unlock` field
  plus those whose declared unlock the loaded profile holds. Without a profile it stays
  `["wanderer"]`; a committed unlock adds `vanguard`. A change forces a host snapshot;

* `weapons`: available slots in slot order, each with `slot`, the run-local `item_id`,
  `definition`, `kind`, `damage` (the catalogue base), `range`, `cooldown_ticks` and the
  item's rolled `modifiers` (empty for a plain weapon). The starting weapons take item IDs 1
  and 2; the engine owns the installed instances;
* `active_weapon_slot`: selected slot, `-1` when the player holds no weapon;
* `player_health`: convenience copy of the player's current hit points;
* `ticks_until_attack`: cadence remaining, `0` when an attack is allowed;
* `ability`: the character's active ability as `{definition, damage, radius, cooldown_ticks}`,
  empty for a character without one. It is independent of the weapon and published in every
  phase;
* `ticks_until_ability`: the ability's own cadence remaining, `0` when it may be used; it
  resets with a floor transition and a new run;
* `exit_available`: true once the floor boss is dead; `AdvanceFloor` is accepted while the
  run is still running (the second boss ends it in victory);
* `coins`: the run's balance; zero in selection and at the start of every run;
* `shop_offers`: `{id, price}` offers available now (bandage, sharpen, the once-per-run
  hit_echo, the once-per-run body armor `spiked_vest`, the once-per-run weapons `ashen_edge`
  and `ember_staff`, and the once-per-run passive `focusing_lens` between the two weapons),
  empty outside a running floor whose boss is defeated;
* `acquiredPassives`: the passive items the run acquired as `{item_id, definition}` in
  acquisition order, empty at the start of a run. Only acquired items are listed; a
  character's innate passives stay part of its definition. Its modifier instances are owned by
  the item identity, like a weapon's, never by the player; the engine owns them and publishes
  the list in every phase;
* `armor`: the equipped body item as `{item_id, definition}`, empty while the run is
  unarmored. `item_id` is the run-local stable item identity: the starting weapons take 1
  and 2; later purchases share the item allocator, so the armor uses the next available ID.
  The engine owns the installed modifier instances;
* `projectiles`: live travelling shots in ascending ID order, each with `id`, `owner`, `x`, `y`,
  the fixed `dx`/`dy` direction, `telegraph_ticks` and `lifetime_ticks`. A snapshot omits the
  list while none exist. The client draws the published tile and never advances the shot.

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
// view.weapons[1].definition == "wand" and damage 2 (the catalogue base);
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

## Core rule modules

`simulation.cpp` keeps the tick schedule, command batch, movement cadence, worker
coordination, finalize and run transitions. The individual rules live in their intended
modules:

* `engine/src/enemies.cpp`: `enemy_can_strike` is the shared strike predicate (both actors
  alive, one cardinal axis, within `attack_range`, no solid tile strictly between; a
  range-1 attacker has no between tile). `decide_enemy` turns one frozen tick-start
  `World` into an `EnemyIntent`: attack when the ray is clear and the cooldown is ready,
  hold while the ray holds, otherwise one dominant-axis step on the sixth-tick enemy
  cadence. `resolve_enemy_attacks` re-checks the same predicate after movement.
* `engine/src/combat.cpp`: `resolve_direct_attack` checks the live source, cardinal direction,
  walls and the first live enemy on the ray within the weapon reach, then returns a `Hit`
  carrying the catalogue base damage. `ability_targets` returns the live enemies within a
  Manhattan radius in ascending entity ID for the character ability.
* `engine/src/projectiles.cpp`: `advance_projectile` owns one travelling shot's tick. It spends
  the telegraph without moving, then moves exactly one cardinal tile, spends one lifetime tick,
  stops on the first solid tile or floor edge and reports a hit only when the target stands on
  the entered tile. It never homes and changes no health; `simulation.cpp` builds the `Hit` and
  resolves it through `effects.cpp`.
* `engine/src/effects.cpp`: `resolve_effects` owns every health change. It applies the flat
  adjustments, the catalogue multipliers and the FIFO trigger queue; see
  [Effects and damage](#effects-and-damage).
* `engine/src/equipment.cpp`: slot lookup, active slot, weapon switch, replacement of one
  occupied weapon slot, the single body armor slot, catalogue resolution of the weapon slot
  captured by an attack command, and the locked purchase roll
  (`roll_modifier_index`: `splitmix64(seed ^ 0x4C4F4F54 ^ item_id) % pool_size`).

## Effects and damage

`catalogue.json` defines `modifiers` (a `flat` adjustment or a `multiplier` with a positive
denominator and a nonnegative numerator) and `triggers` (a fixed 0 to 100 `damage` applied to
`event_source` or `event_target` on `hit_dealt`, `hit_taken`, `defeat_dealt` or
`defeat_taken`). Weapons, passives and actors reference them; `data/README.md` documents the
schema. `engine/include/effects.hpp` publishes the payloads.

Installation: `start_run` and `add_spawns` call `install_triggers` and `install_modifiers` once
per actor and once per weapon instance, allocating run-local instance IDs from
`Run::next_effect_id`. The identity of an installed effect is `{instance_id, owner,
definition}`. The player's trigger, passive and equipped-body-item instances survive a floor
change, a weapon keeps its instances on the item so only the active weapon contributes, and a
hit never allocates. The armor purchase installs its catalogue modifiers on the live player
once and stores the item in `Loadout::armor`; that item is the authority for "already owned".

Damage: the root starts at `Hit::base_damage` plus `DamageBuild::flat_bonus` (passives, profile
levels, sharpen) and the flat modifier instances, then each multiplier instance applies in
ascending instance ID order with `value = value * numerator / denominator`, truncating toward
zero. The value is clamped to zero once, after the last multiplier. Instance IDs decide the
order, never the vector order: base 5 with flat 2, a `1/2` instance and a `3` instance gives 9,
the reversed vector gives 9 too, and swapped instance IDs give 10.

Queue: the root resolves first on one FIFO. Each completed outcome matches the attacker's
`hit_dealt` and victim's `hit_taken` triggers, plus `defeat_dealt` and `defeat_taken` on a
defeat. All matching hit and defeat triggers are merged by ascending instance ID before their
children are appended; event kind has no priority. A child carries the trigger instances used on its
causal path, so an instance fires at most once per path. A trigger's operation deals its own
fixed damage and never re-applies the root build. Queued operations resolve even when the actor
that produced them has died, which is how a boss and the player can die in one chain; the
player's defeat wins because finalize performs the transition once.

Accounting: a defeat is a positive-to-zero transition, never a hit on a corpse, and `applied` is
the health actually removed after the clamp. A zero-damage operation still matches and fires
triggers; a target that is already dead is skipped and fires nothing.

Content failure: the root may process 256 operations including itself. The 257th, a multiplier
with a non-positive denominator, or an overflowing intermediate sets `EffectResolution::ok` to
false with root and trigger provenance. The expedition logs `dcdc effects: ...`, skips the rest
of the tick and ends the run in `Phase::defeat`; later steps accept only `ReturnToSelection`.

## Expedition rules

* Fixed tick order: 1 input (commands in the supplied order, weapon selection applied before
  attacks, one ability request remembered while it is ready), 2 enemy decisions against one
  frozen tick-start snapshot, 3 movement in ascending actor ID (player is ID 1, so the player
  moves first and contested tiles resolve to the lower ID), 4 combat: player attacks in
  intention order, then the ability by ascending target ID, then enemy attacks by actor ID,
  5 finalize: remove defeated entities, mark the boss defeat, evaluate the exit and the run
  outcome once. A resolver content failure after the attacks or the ability aborts the run the
  same way.
* Enemies decide individually: attack when the player stands on a clear cardinal ray within
  `attack_range` and their cooldown is ready, hold the ray while it holds, otherwise step
  toward the player along the dominant axis on every sixth tick. A `slinger` fires instead of
  striking: the shot starts on its tile with the direction fixed from the post-movement
  positions, spends its telegraph, then moves one tile per tick for its finite lifetime. Walls
  consume it and it only checks the player, so stepping off the line dodges it. Its impact is a
  normal `Hit` with the shooter's captured modifiers through the effects resolver. Enemy attacks
  are re-checked against the post-movement ray and cooldowns at resolution time, so a player who
  stepped off the ray or behind a wall avoids the hit. The enemy ray tests walls only, unlike a ranged player attack, which stops at the first live enemy.
* A boss death before the last floor sets `exit_available`; the player chooses when to send
  `AdvanceFloor`. In the shipped five-floor expedition, the fifth Warden's death summons the
  Warden Ascendant with a fresh entity ID. Defeating the Ascendant wins the run. On shorter
  expeditions, defeating the final Warden wins the run. Player death takes precedence, including when the
  Ascendant's retaliation kills the player during a lethal hit.
* `start_run` installs the character's loadout (both weapons, active slot 0) and the floor's
  spawns; `advance_floor` keeps health, loadout and ID allocation.
* Defeated enemies pay coins when they leave in finalize: 2 for a regular enemy and 5 for a
  boss, once each. A running floor's boss death opens the exit and the shop; bandage (4
  coins, 3 HP up to the starting maximum), sharpen (5 coins, +1 damage for the run),
  hit_echo (5 coins, +1 damage on every weapon hit, once per run), spiked_vest (6 coins,
  auto-equips the one body item and adds its flat modifier to every weapon hit, once per
  run), ashen_edge (6 coins, replaces the weapon in the active slot with one modifier rolled
  once at purchase from the catalogue `roll_pool`, once per run), focusing_lens (6 coins,
  appends one passive item with its own identity and installs its `blade_focus` 3/2 modifier
  once, item-owned, once per run, listed before the staff) and ember_staff (6 coins, a
  magic weapon with damage 3, range 4 and a 24-tick cadence that replaces the active-slot
  weapon without rolling, once per run, listed last) are each available in a window, and the
  balance, bonuses and body item carry across a floor change. One run-scoped purchased-weapon
  ledger, never cleared by a floor transition, records both weapon purchases, so a replaced
  weapon is not offered again and no purchase rerolls. A new run starts at zero and unarmored.
* Enemy decisions are partitioned across `participants` and each partition writes its own
  result slots; results merge in ascending entity ID without locks. One participant evaluates
  inline.

## Content

`engine/src/content.cpp` reads `catalogue.json` from `SimulationConfig::content_directory`
with `nlohmann::json` and rejects invalid data with the file and field. The format is
documented in `data/README.md`. The shipped enemies are `sentinel`, the direct-strike ranged `archer` (4 HP, 1 damage, range 4, 120 ticks), the travelling-shot `slinger` (4 HP, 1 damage, range 4, 150 ticks, 30-tick telegraph, 8-tick lifetime) and the boss `warden`; generated floors 3 and later place the slinger at index 2, archers on odd indexes and sentinels elsewhere, and always carry at least one of each ranged path, the fallback layout included, while floors 1 and 2 and the fixture keep sentinels only. The two active abilities, `sunder` (fixed 2 damage, Manhattan radius 2, 180-tick
cooldown) on the `wanderer` and `cleave` (fixed 5 damage, Manhattan radius 1, 240-tick
cooldown) on `vanguard`, are each declared by exactly one character. The passive `keen_edge` adds a flat damage bonus to the
holder's attacks; the native suite runs the same attack with and without it and compares the
target's health. The optional top-level `armor` array defines body pieces; the shipped
`spiked_vest` carries the flat `spiked_plate` modifier (+1 damage). The shop sells it once per
run for six coins and auto-equips it, so a starting blade hit with `keen_edge` removes 6
instead of 5. The passive, upgrade, floor and profile behavior is otherwise unchanged. The optional top-level examples are `blade_focus` (a `3/2` multiplier),
`hit_echo` (one fixed damage on `hit_dealt`) and `death_backlash` (two damage to the killer
on `defeat_taken`). None is attached to the reference actors, weapons or innate passives, whose
original definitions and starting loadout remain intact. The inter-floor shop sells the echo
once per run and installs it on the player, and its once-per-run `ashen_edge` offer replaces
the active-slot weapon with an item carrying the definition's own modifiers plus one modifier
rolled at purchase from the catalogue `roll_pool`, and installs that list on the item, so a
weapon declaring both fields keeps its authored build and a repeated reference stays a
separate instance. The once-per-run `focusing_lens` offer appends one passive item with its
own identity and installs its catalogue `blade_focus` 3/2 modifier once, owned by that item, so
the passive joins every weapon hit and is never replaced; other acquisition and equipping are
not playable. The magic weapon
`ember_staff` (damage 3, range 4, 24 ticks) completes the weapon set: content accepts the
`magic` kind, the cast is the ranged ray plus one arc to the nearest other live enemy within
two Manhattan tiles of the primary (walls ignored, caster excluded, ties by ascending ID), and
the roots resolve in the ordered pair [primary, arc] from one gathered build. Its shop
purchase installs the definition's own modifiers and rolls nothing, because it declares no
pool. No generated expedition reward or drop grants a modifier or trigger. The
core owner's recorded controlled-catalogue probe exercises real Simulation integration
without adding neutral operations to ordinary gameplay.

## Permanent rewards (SQLite)

`engine/src/metaprogression.cpp` implements the ledger described in the architecture's
permanent rewards section. `load_profile(path)` returns the unlocks by content ID and the
upgrade levels by upgrade ID, creating an empty profile on first use. `allocate_run_key(path)`
returns the next profile-wide `run-<n>` identity from `run_sequence`. `commit_reward(path,
grant)` writes one grant in a single transaction:

* the grant key is `(run_key, ordinal)` with the ordinal starting at 1, so a retried delivery,
  a reconnection or a process restart can replay the same grant harmlessly;
* `reward_grants` keeps one row per key, `profile_state` holds the `run_sequence` counter,
  `unlocks` holds permanent content IDs and `upgrades` holds level counters that rise by one
  per new upgrade grant;
* the key is inserted and its effect applied in the same `BEGIN IMMEDIATE` transaction, so a
  failure rolls both back and the caller retries the same grant;
* a duplicate key is ignored without error and never changes the stored profile.

All three functions throw `std::runtime_error` naming the database path when the file cannot be
opened or a statement fails. `commit_reward` throws `std::invalid_argument` for an empty run key
or content ID, an ordinal below 1, or an ordinal too large for SQLite's integer. Each call opens
and closes its own connection, so nothing but the file survives in the process. Active runs are
not saved; the expedition reads the profile at construction and at every character selection,
allocates one profile-wide `run-<n>` key per run and commits a victory's two grants through
this ledger, retrying a failed delivery every 60 ticks without stopping play: the `vigor`
upgrade at ordinal 1 and the `vanguard` unlock at ordinal 2, sharing the run key. When no key
could be allocated at victory, the first successful allocation is given to every pending grant
of that run. A committed unlock is added to the in-memory profile, and the published character
list is recomputed after every profile read, so the unlocked character is selectable after
`returnToSelection` or a host restart on the same profile. The profile is opened only when
`SimulationConfig::profile_path` is set, which the host does only for the expedition; the
fixture ignores a configured path and never opens a database.

`core.cmake` resolves `SQLite::SQLite3` with `find_package(SQLite3 REQUIRED)` and links it
publicly, so the ledger tests can inspect the schema and force failures with triggers.

## Verification

The native suite covers, in one executable:

* catalogue validation and rejection cases, including armor modifier references, the
  eight-modifier bound, duplicate armor ids and unknown armor fields;
* the fixture regressions: selection, movement to `(2,1)`, the sentinel at `(3,1)` and the wall
  at `(2,2)`, `clear_input`, detached views and replay determinism;
* floor generation: `is_playable` with blocking spawns, boss isolation, the seed 3 / difficulty
  1 regression, forced fallback, and the 10,000-floor campaign
  with an independent flood fill;
* the archer: the shared strike predicate (open ray at exactly the range, one tile beyond, a
  wall between, a diagonal, dead and missing actors, range 1 unchanged); a live arena where
  the first strike lands at exactly four tiles, the archer holds while its 120-tick cadence
  runs and the next two strikes land 120 ticks apart; a wall and a diagonal that never
  strike; a real Simulation on a second arena floor where a ready archer three tiles away
  forms the strike intent and the player's perpendicular step on that same movement tick
  leaves him four tiles away but off the row, so the resolver cancels the shot while the
  untouched control run takes it; generation over several seeds and difficulties 1-5 in
  which floors 1-2 hold sentinels only with the unchanged spawn count and every floor from 3
  holds at least one archer, the fallback layout included, plus a real `start_run` that
  instantiates one entity per spawn with an archer; and a controlled catalogue whose archer
  carries `hit_echo` so its shot deals 2;
* the expedition: attack direction and invalid intents, ranged range, weapon switching,
  cadence, dead enemies that do not act, the catalogue passive with and without, the exit
  locked before the boss, health/loadout/active-slot retention and ID continuity across the
  transition, victory, defeat, and 1/2/4 participant equivalence over 240 ticks;
* the inter-floor economy: defeat and boss coins, the shop window and its offers,
  affordability and duplicate purchases, balance carry across the floor change, and a lost run
  paying nothing;
* the rolled weapon: both documented seed/item-ID vectors are locked (seed 1 item 3 ->
  `blade_focus`, seed 4 item 3 -> `whetted_edge`); a purchase replaces the active slot only,
  keeps the inactive weapon and the selected index, publishes item 3 and its one modifier,
  and withdraws the offer because the one run-scoped purchased-weapon ledger records it; a
  controlled catalogue whose
  `ashen_edge` declares a base modifier and a pool proves the kept base plus the roll
  ((4 + 2 + 1) * 3/2 = 10) and the intentional double instance of a repeated reference
  (4 + 2 + 1 + 1 = 8, two distinct instance IDs); a closed shop, a short
  balance, an empty active slot, no live player, a `roll_pool`-less catalogue and a repeat
  all allocate no item or effect ID and spend nothing; flat sources (passive, sharpen, armor,
  profile) add before the 3/2 multiplier (4 + 2 + 1 + 1 + 1 = 9, then 13) while the
  discarded blade contributes nothing; the item and instance IDs survive the floor change
  and a new run restores item 1 and 2 with the offer;
* the magic weapon: content accepts kind `magic` and the shipped record is damage 3, range 4,
  24 ticks with no pool; a controlled arena proves the primary ray plus one arc through a
  wall at two Manhattan tiles with 3 + `keen_edge` 2 on both roots, a wand control that stops
  at the primary, nearest-first selection with an ascending-ID tie-break even when the arc
  has the lower ID, and the ordered pair [primary, arc]; each root is its own effects
  resolution, so with `hit_echo` both 6-HP targets fall, the arc boss defeat pays 5 coins
  (7 total) and opens the exit; a cast with no primary leaves the cadence at 0, a resolved
  cast sets exactly 24, a missing arc still spends it, and the inactive slot never casts;
  the shipped shop lists `ember_staff` last at 6 and buys it into the chosen active slot as
  item 3 with no modifier instance, vanguard buys it into its single slot, and every
  rejection (closed window, short balance, empty slot, no player, absent definition)
  allocates nothing; the ledger keeps both weapon offers withdrawn after `advance_floor`
  even when the item was replaced, and a new run restores the blade, the wand and the offer;
* the body armor: closed, unaffordable, unknown and playerless purchases spend nothing; one
  accepted purchase auto-equips item 3, its installed modifier adds its documented point to
  both weapon slots (5 becomes 6 for blade plus `keen_edge`), it carries across the floor
  change, a new run starts unarmored and can buy it again;
* the active abilities: target selection is live-only and ID-ordered, `sunder` hits distance
  2 with diagonals while distance 3 is outside and applies exactly 2 damage despite
  `keen_edge`, a request 179 ticks after a use is rejected while the one on tick 180 is
  accepted, so the period is exactly 180 ticks, the use still fires with no target in radius,
  an actor's own `hit_echo` trigger and the defeat coin/exit finalization run, the cooldown
  resets with the floor and a new run, and terminal phases ignore it; on an unlocked profile
  `vanguard` publishes `cleave` (5 damage, radius 1, 240 ticks) and an adjacent use removes
  exactly 5 from the boss despite a stored `vigor` level while diagonal and distance-2 enemies
  stay untouched;
* the 1,000-action replay compares the canonical state byte for byte and writes the
  cross-platform trace on request. The current format carries the run-scoped weapon ledger:
  946,337 bytes, SHA-256 864eef8c078e01092727f6fa562adfad7b4cc8c71b91fd2702217f33a7b1406c.
  The earlier pre-magic trace (924,933 bytes, SHA-256
  40012113d7ccd6332b0d817b015679415cf41a97e0198210df1e7eb45f17de04) stays published as dated
  evidence of the older format and is not claimed to match;
* permanent progression: no profile without a path, the fixture never opening one, an earned
  victory surviving a restart and applying from the first hit, run keys unique across runs,
  and a failed commit keeping the run and retrying the same grant;
* a full expedition on generated floors, driving the player with BFS, attacking adjacent
  enemies and leaving through the exit;
* effects: the independent `dcdc_effects_tests` suite registered by `engine/effects-tests.cmake`
  (included from `core.cmake` after the core library) reports 1,000 production resolver
  comparisons, with separate hand cases for lethal chains and queue limits. Its permanent
  controlled-JSON integration checks cover final-floor defeat precedence, retained instance IDs
  and cap-abort recovery; the core owner's probe supplies additional Simulation checks. The normal reference build
  has no attached example effects.

`engine/tests/metaprogression_tests.cpp` is a separate executable and CTest entry,
`dcdc_metaprogression_tests`. It uses a scratch database in the build directory and covers
first-open initialization, unlocks and upgrade levels, duplicate delivery, run and ordinal
scoping, run-key allocation, persistence across reopen, a forced mid-transaction failure that
rolls back and then
retries successfully, invalid grants, and an unusable database path.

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
dcdc metaprogression tests: all checks passed
```

## Host and browser integration

The native host maps the expedition view and commands to protocol v2 and keeps the fixed-floor fixture on v1:

* protocol v2 publishes `phase` as `selection`, `running`, `victory` or `defeat` (`phase_name`
  in `engine/src/connection.cpp`). A v2 delta never crosses a phase change: it returns empty and
  the publication falls back to a snapshot, so both terminal phases reach the client as a full
  baseline instead of a changed field.
* v2 snapshots also carry `weapons`, `activeWeaponSlot`, `playerHealth`, `ticksUntilAttack`,
  `armor`, `acquiredPassives`, `ability`, `ticksUntilAbility`, `exitAvailable`, `coins`, `shopOffers` and `boss` on every
  actor; v2 deltas carry only the fields that changed and send `view: null` when none did.
  `decode_command` accepts `attack`, `selectWeapon`, `advanceFloor`, `buyOffer`, `useAbility`
  and `returnToSelection` alongside the v1 intents. A magic weapon appears in `weapons` with
  `kind: "ranged"` plus the additive optional `magic: true`, so an unchanged strict client
  stays compatible and only a client that reads the flag renders Magic.
* protocol v1 still reports every non-selection phase as `"running"` and omits the new fields.
  That is deliberate, not pending work: v1 is accepted only on the fixture host, which has no
  loadout, exit or terminal phase. `engine/HOST.md`, `docs/protocol-v2.md` and
  `contracts/expedition-v2.json` document the wire; the browser picks the end screen from
  `phase`.

`make_arena_simulation` in `engine/src/test_arena.hpp` is internal test support only.
`engine/src/test_navigation.hpp` is the same kind of support: it holds the breadth-first step
both native suites use to walk a published floor (`engine_tests.cpp` inside the engine's tick
loop, `host_tests.cpp` through the WebSocket host), with no dependency on either suite.

## Current scope limits

* Enemy movement uses a greedy step with one perpendicular fallback.
* Expedition equipment and effect acquisitions come from starting loadouts and the inter-floor shop. The profile ledger handles permanent upgrades and character unlocks.
* The fixture scenario deliberately keeps enemy AI and combat off.

See the [TODO](../TODO.md) for the remaining design and verification work.
