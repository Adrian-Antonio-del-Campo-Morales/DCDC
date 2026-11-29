# Simulation tick performance

This page records the reproducible tick-cost harness and the baseline measured against commit
`b402ae4` (the last commit before the concurrent-core refactor), so a later change can be
compared with the same fixture and protocol. No production, core, test or catalogue file was
changed for this baseline.

## Ownership and files

| Path | Role |
| --- | --- |
| `engine/tools/tick-benchmark.cpp` | Standalone harness: fixture, command stream, timed loop, public-view equivalence, JSON/CSV output. |
| `engine/tools/benchmark.cmake` | Independent CMake include that builds only the `dcdc_tick_benchmark` target. |
| `docs/performance.md` | This page. |
| `.git/performance-report.txt` | Local run report with exact commands, hashes and paths (not versioned). |

Measured artefacts live under the ignored build path in `build/performance/`.

## What is measured

Each latency sample includes a lookup of a prebuilt command batch followed by
`dcdc::Simulation::step`. Command vectors are constructed before timing. The harness:

1. loads the catalogue and builds the arena through the engine's internal
   `make_arena_simulation` factory (setup, outside timing);
2. steps the selection command (outside timing);
3. runs `--warmup` ticks with the same command stream (outside timing);
4. reads the view, then times exactly `--ticks` steps with
   `std::chrono::steady_clock`, recording every per-tick duration;
5. reads the final view after the loop (outside timing);
6. repeats the same setup for `--repetitions`, then writes JSON and CSV.

Catalogue load, floor setup, warmup, `view()`, percentile work and file output are all excluded
from the samples. The harness compares `GameView` states tick by tick in a separate, untimed
pass over the same stream.

Statistics: nearest-rank p50 and p95 over all samples of a configuration, plus mean, min, max,
total measured loop wall time and ticks per second. The outer wall timer also includes
sample recording and loop/clock overhead, so throughput is not calculated from the sum of
per-step samples. The raw per-tick samples are written to
`tick-samples.csv`.

## Fixture

The expedition scenario runs on a synthetic floor supplied through `make_arena_simulation`, so
no generation cost enters the measurement.

* Arena: 361x361 open room with a solid border, entry and unused exit tile. No boss, no floor
  transition.
* Actors: one `wanderer` (player, ID 1) and 99 `sentinel` enemies, for 100 live actors.
* Start: 8 enemies on the adjacent and distance-two tiles, so combat begins immediately. The
  other 91 spawn on Chebyshev rings 60..174 tiles away. At one tile every six ticks they need
  360..1044 ticks to arrive, so movement continues across the window instead of decaying into a
  jammed scrum.
* Commands: `SelectCharacter{wanderer}` at selection; `SetMovement{0,0}` on the first running
  tick (the step check runs once per movement cadence without changing the position); one
  `AttackAt` per tick, with the direction rotating per accepted 12-tick blade attack
  (east, south, west, north). Most attack intents are rejected by the cadence before target
  search, which is the engine's real per-tick input cost.
* Seed/content: fixed seed `20261128` and a fixed catalogue variant.

The fixture keeps the player and enemies alive for the whole window (catalogue HP cap is
100,000; the player takes only a few points per second), so the actor count stays constant and
damage is still applied.

### Content variant

`build/performance/content/catalogue.json` is derived from the pre-effects catalogue committed at
`b402ae4`, with exactly two fields changed:

| Definition | Field | b402ae4 catalogue | Variant |
| --- | --- | --- | --- |
| `wanderer` | `initial_hp` | 10 | 100000 |
| `sentinel` | `initial_hp` | 5 | 100000 |

The `b402ae4` catalogue has no `modifiers` or `triggers` block, so the variant has none either:
it omits both blocks entirely instead of carrying them unattached. Weapons, passives, upgrades,
cooldowns and every other actor field are unchanged. The variant is derived, never edited into
`data/`:

```sh
git show b402ae4:data/catalogue.json > "$TEMP/catalogue-b402ae4.json"

python - <<'PY'
import json, os, pathlib
source = pathlib.Path(os.environ["TEMP"]) / "catalogue-b402ae4.json"
catalogue = json.loads(source.read_text())
for actor in catalogue["actors"]:
    if actor["id"] in ("wanderer", "sentinel"):
        actor["initial_hp"] = 100000
out = pathlib.Path("build/performance/content/catalogue.json")
out.parent.mkdir(parents=True, exist_ok=True)
out.write_text(json.dumps(catalogue, indent=2) + "\n")
PY
```

The current `data/catalogue.json` is not equivalent: it adds new, unused modifier and trigger
definitions that this variant predates, so deriving the fixture from it yields a different file
(SHA-1 `e4b7ed36a6771808305f3223435e403e9fe4698a`). Use the `b402ae4` copy to reproduce the
recorded one.

Recorded variant: custom64 `39a60654d1bc71ca`, SHA-1 `c6118fef21f0e572060492e69c42d90e0d8b7ecd`
of the saved file (on Windows `write_text` writes CRLF, which is the recorded form).

## Baseline: commit b402ae4

Snapshot isolation: the measured sources are a disposable `git archive` extraction of
`b402ae4a3fadef90b45c5d6338682e03aee1d613` (not the working tree). The harness files were
copied into that snapshot. Source identity was checked by comparing the CR-stripped extracted
files with the commit blobs:

| File | SHA-1 of normalized file contents |
| --- | --- |
| `engine/src/simulation.cpp` | `e5bd081f2c1bc002f8e45a156f92f34e5cd79534` |
| `engine/src/run.cpp` | `0e726db24821742f64625bb8dca42fd38ef34216` |
| `engine/core.cmake` | `5387dc059911a8bb32f281aa35d05cd46aa6a9b4` |
| `engine/include/simulation.hpp` | `90ec6008f861ed429b8235e9b5a062cb65b319b7` |

Context:

* Windows, 12th Gen Intel Core i5-12600K (16 logical processors), 64-bit pointers.
* GCC 15.2.0 (MSYS2, Rev13), CMake 3.24.3, Ninja 1.13.2, `CMAKE_BUILD_TYPE=Release`.
* `std::chrono::steady_clock`, 120 warmup ticks, 1000 measured ticks, 3 repetitions
  (3,000 samples per configuration).

The current implementation starts `participants - 1` OS threads for enemy decisions and joins
them on every tick; this baseline measures that strategy unchanged.

### Results

Primary run (`build/performance/baseline-b402ae4`, 2026-11-28):

| Participants | p50 | p95 | mean | max | ticks/s | actors |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 1.30 us | 121.90 us | 22.12 us | 1672.9 us | 45,136 | 100/100 |
| 2 | 65.00 us | 206.80 us | 97.83 us | 2790.3 us | 10,212 | 100/100 |
| 4 | 173.90 us | 348.00 us | 200.97 us | 1509.6 us | 4,973 | 100/100 |

Confirmation run (`build/performance/baseline-b402ae4-repeat`):

| Participants | p50 | p95 | mean | max | ticks/s | actors |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | 1.30 us | 122.50 us | 20.00 us | 295.1 us | 49,941 | 100/100 |
| 2 | 71.00 us | 210.60 us | 101.54 us | 1263.0 us | 9,840 | 100/100 |
| 4 | 151.70 us | 321.70 us | 188.88 us | 6900.0 us | 5,292 | 100/100 |

Total measured loop wall time per configuration is 60-603 ms across 3,000 ticks,
representing 50 seconds of simulated time at 60 ticks per second. Each of the three
repetitions contains 1,000 measured ticks, representing about 16.7 simulated seconds.

### Work performed in the measured interval

Measured on the participants=1 run; the equivalence pass shows the other configurations produce
the same public state.

* Live actors: 100 at start, 100 at end, minimum and maximum 100. No spawn or removal.
* Movement: 12,022 actor position changes across 166 movement ticks (enemies attempt a step
  every sixth tick). 91 distinct actors moved, and the last movement was on measured tick 994,
  with 614 moves in the final 100 ticks. Movement is continuous, not a converged idle scrum.
* Combat: 101 ticks contained damage. 84 were enemy damage events (the player's 5-damage blade
  landing) and 17 were player damage events (adjacent enemy attacks). 488 hit points in total,
  and 5 distinct actors took damage: the player and four enemies.

The first version of this fixture reported 0 actor moves in the measured window because every
enemy had already converged; it was rejected and replaced by the ring layout above. The reported
counts are the actual ones, not an assumption that the actors are busy.

### Equivalence

All three participant counts ran the same 1,120-tick stream in a separate untimed pass and their
`GameView` values were compared after every tick: equal, with first mismatch empty. Final public
state hash (custom64 over phase, tick, ids, floor rows, actors, loadout, health, cadence, coins):
`b531269f790226e7` for participants 1, 2 and 4 in both runs.

The historical custom64 algorithm starts at `1469598103934665603` and XORs then multiplies
by `1099511628211`, modulo 2^64. Catalogue/string data is mixed byte by byte; numeric public
state fields are mixed as whole words, with string lengths mixed first. Saved baseline JSON
uses the legacy key `catalogue_fnv1a64`; it denotes this custom algorithm. Those raw outputs
and recorded hash values remain unchanged. New outputs use `catalogue_custom64` and describe
the algorithm explicitly.

The corrected harness also checks each timed repetition's final public hash against its
matching untimed reference, verifies the starting/final actor count, and requires the running
phase. This check runs after timing. A short smoke run on the isolated `b402ae4` snapshot
exercised the guard successfully for 1, 2 and 4 participants (exit 0):

```sh
dcdc_tick_benchmark.exe --content D:/DEVEL/DCDC/build/performance/content \
    --out-dir D:/DEVEL/DCDC/build/performance/guard-smoke \
    --ticks 12 --warmup 12 --repetitions 1
```

All three timed repetitions retained 100 actors, remained running and matched their untimed
final public hashes; 24 untimed ticks compared equal across configurations. This is guard
acceptance smoke evidence, not a comparable performance measurement. Its timings are excluded
from the baseline tables; the original 1,000-tick baseline predates the guard. The smoke did
not inject mismatches to exercise the rejection branch.

**Incomplete by design:** only `GameView` is compared. Per-enemy `cooldown_remaining`, held
input, pending attack intents, run coin/shop records and random streams are private to the
simulation and are not exposed, so this does not prove full hidden-state equivalence. Comparing
canonical internal state would need an engine-side seam and was out of scope here.

## Comparable pair: effects milestone 089466c against b402ae4

One before/after pair was taken on 2026-11-29 (00:06 UTC) to measure what the effects milestone
costs against the baseline under the same fixture and protocol. The baseline tables above, their
numbers and their raw outputs are unchanged; this is a separate pair, not a replacement.

### Isolation and identity

Both sides were measured from disposable `git archive` extractions, never from the shared working
tree (which was being edited concurrently while this pair ran):

| Side | Commit | Snapshot |
| --- | --- | --- |
| Before | `b402ae4a3fadef90b45c5d6338682e03aee1d613` | `%TEMP%/dcdc-bench-b402ae4`, the existing corrected-harness snapshot |
| After | `089466c687e4d4d2bc75ef792b39ba0a2b2bb0a1` | `%TEMP%/dcdc-pair-089466c`, new extraction |

Both snapshots use the corrected harness from `6fe009f`: `tick-benchmark.cpp` has CR-normalized
content SHA-1 `b3ee85d41282f72d393cb460ea99f15b4f829854` (not a Git object ID; the same file in
CRLF working-copy form digests as `990ff3e1afc9e0372fc5f245cc2976b41dbcf33f`) and
`benchmark.cmake` has content SHA-1 `fec8eacf9a36bcea09c1dcacd1aa44ba9facaa0a` (also a content
digest, not a Git object ID). The harness copied into the after snapshot was checked
byte-for-byte against the `6fe009f` content. The source files listed below were checked against
their commit content after CR normalization; other files that changed between the two commits
were not digested here:

| File | b402ae4 | 089466c |
| --- | --- | --- |
| `engine/src/simulation.cpp` | `e5bd081f2c1bc002f8e45a156f92f34e5cd79534` | `289c3f0163ea741dd4d2bd5c5cc3d30c8abe1bd2` |
| `engine/src/run.cpp` | `0e726db24821742f64625bb8dca42fd38ef34216` | `d109c038cc7b6acf314298ad5f3db9585841bfa0` |
| `engine/src/combat.cpp` | `c776315207b1cd3389af7ac9340934fbcb01223c` | `e40d5ecc9e90f8cf928b908810b1a2083fafd859` |
| `engine/src/effects.cpp` | `1351fc533f04f5dac8ce8b6415a24635afbad45d` (placeholder; not compiled; no implementation) | `69b3189297b482c3dbda15bd7a92bf663006c1c6` |
| `engine/src/enemies.cpp` | `2006b049740b72d8f7481b1b79908ec041ff28ef` | `e0d739d3a4060df35fea766ce7d1d6edfc605ab7` |
| `engine/core.cmake` | `5387dc059911a8bb32f281aa35d05cd46aa6a9b4` | `cf23fadf7776b8ffdfc5033b95e2389803e32548` |
| `engine/include/simulation.hpp` | `90ec6008f861ed429b8235e9b5a062cb65b319b7` | `90ec6008f861ed429b8235e9b5a062cb65b319b7` |
| `engine/include/effects.hpp` | `c654ad37baa78d41c46994e15249c6420dad4a3d` (declaration only; no implementation) | `f98231304e931f74dd034315eca234bedb9802f7` |

Both effects files exist at `b402ae4` as placeholders, not as absent paths: `resolve_effects` has
no definition there and `engine/core.cmake` does not compile `engine/src/effects.cpp`, so what the
milestone adds is the implementation, not the files.

### Protocol

Identical to the baseline: `build/performance/content/catalogue.json` (custom64
`39a60654d1bc71ca`, SHA-1 `c6118fef21f0e572060492e69c42d90e0d8b7ecd`), seed `20261128`, 100 live
actors, 120 warmup ticks, 1000 measured ticks, 3 repetitions, participants 1, 2 and 4. Each
sample times the prebuilt command-batch lookup plus `dcdc::Simulation::step`; the public state
hash is the custom64 algorithm described above, not FNV-1a. GCC 15.2.0 (MSYS2), CMake 3.24.3,
Ninja 1.13.2, `Release` (`-O3 -DNDEBUG`), same machine. Both runs exited 0 and passed the guard
(100 starting and final actors, running phase, each repetition's final public hash equal to its
untimed reference).

### Results

Single sequential pair, before then after; no compiler, Ninja or automated browser run was
active on the machine at the time.

| Participants | Source | p50 | p95 | mean | max | total | ticks/s |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | b402ae4 | 1.30 us | 123.80 us | 21.71 us | 1300.1 us | 65.2 ms | 45,985 |
| 1 | 089466c | 2.10 us | 130.50 us | 23.04 us | 418.0 us | 69.2 ms | 43,338 |
| 2 | b402ae4 | 64.50 us | 202.70 us | 95.49 us | 555.3 us | 286.7 ms | 10,463 |
| 2 | 089466c | 75.00 us | 216.00 us | 104.55 us | 548.6 us | 313.9 ms | 9,556 |
| 4 | b402ae4 | 152.50 us | 319.40 us | 182.79 us | 1985.0 us | 548.7 ms | 5,468 |
| 4 | 089466c | 151.40 us | 339.10 us | 187.98 us | 3609.5 us | 564.2 ms | 5,317 |

Relative to the before side, p50 changes are +61.5% (1 participant), +16.3% (2) and -0.7% (4);
mean changes are +6.1%, +9.5% and +2.8%. Both sides performed exactly the same public work:
12,022 actor moves over 166 movement ticks (91 movers, last move on tick 994, 614 in the final
100 ticks), 101 damage ticks (84 enemy hits taken for 420 hp, 17 player hits taken for 68 hp, 488
hp total, 5 actors damaged), and 100 actors stable throughout. Every configuration on both sides
produced the same final public state hash, `b531269f790226e7`, and the 1,120-tick public
comparison was equal with no first mismatch.

### What this pair does not show

* The content variant is derived from the pre-effects `b402ae4` catalogue with two HP values
  changed, and it omits the `modifiers` and `triggers` blocks entirely. Modifier gathering and
  trigger queueing therefore never see non-empty content on either side, and the
  `blade_focus`, `hit_echo` and `death_backlash` examples never run at all here. A rich-effects
  stress (identity multipliers, zero-damage triggers, chained operations) is not measured by this
  pair.
* Only the public `GameView` is compared. Internal cooldowns, held input, pending intents and
  random streams are still not exposed, so no hidden canonical-state equivalence is claimed.
* This is one sequential pair on one unpinned machine. The p50 and mean differences span a few
  microseconds to a few tens of microseconds, and the `max` column is scheduler noise that moves
  in both directions. These numbers do not establish a regression or an improvement; they are a
  comparable snapshot only.

Raw outputs: `build/performance/pair-b402/` and `build/performance/pair-089466c/`.

## Reading the numbers

* Whole-step p50 is 1.3 us inline against 65-71 us (2 participants) and 152-174 us (4),
  roughly a 50-134x increase. Source review identifies per-tick thread creation and joining
  as a likely cause; the benchmark does not time the decision stage separately.
* The p95 of the inline configuration (about 122 us) is the movement tick, where each live enemy
  attempts a step and each attempt snapshots every actor. Five of six ticks skip enemy movement,
  so the distribution is bimodal; p50 alone is misleading.
* Every configuration is below the documented 16 ms update goal on this machine, and the worst
  single sample observed was 6.9 ms (4 participants). That is a measurement, not a promise: one
  machine, one synthetic fixture, one run pair.
* No worker pool was implemented. The whole-step measurements and the thread-spawning
  implementation inform a separate, supervised decision about a persistent pool; they do not
  establish a measured breakdown of decision work. This task stops at the baseline.

## Reproducing

Exact commands used on this machine (bash, MSYS2 toolchain):

```sh
SNAP="$(cygpath -m "$TEMP")/dcdc-bench-b402ae4"
rm -rf "$SNAP" && mkdir -p "$SNAP"
git archive b402ae4 | tar -x -C "$SNAP"
cp engine/tools/tick-benchmark.cpp engine/tools/benchmark.cmake "$SNAP/engine/tools/"

cat > "$SNAP/CMakeLists.txt" <<'DRIVER'
cmake_minimum_required(VERSION 3.16)
project(dcdc_tick_benchmark_driver LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if (NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/engine/tools/benchmark.cmake")
DRIVER

export PATH="/c/msys64/mingw64/bin:/c/Program Files/CMake/bin:$PATH"
cmake -S "$SNAP" -B "$SNAP/build" -G Ninja \
      -DCMAKE_PREFIX_PATH="C:/msys64/mingw64" \
      -DCMAKE_CXX_COMPILER="C:/msys64/mingw64/bin/g++.exe" \
      -DCMAKE_BUILD_TYPE=Release
cmake --build "$SNAP/build" --target dcdc_tick_benchmark

"$SNAP/build/dcdc_tick_benchmark.exe" \
    --content "$(pwd -W)/build/performance/content" \
    --out-dir "$(pwd -W)/build/performance/baseline-b402ae4" \
    --ticks 1000 --warmup 120 --repetitions 3
```

`pwd -W` is an MSYS2 helper that prints the Windows path the executable expects; use ordinary
absolute paths elsewhere. Rebuild in a fresh archive for each commit under comparison; never
measure the moving shared working tree.

## Using the harness on later sources

The harness depends only on `Simulation::step`, `GameView`, `SimulationConfig` and the internal
arena factory `make_arena_simulation`. For the refactored core or an effects change:

```sh
cp engine/tools/tick-benchmark.cpp engine/tools/benchmark.cmake "$SNAP/engine/tools/"
cmake --build "$SNAP/build" --target dcdc_tick_benchmark
```

If the internal factory signature changes, only the two call sites in `measure_rep` and
`verify_equivalence` need updating; no scenario logic has to move. The core owner can integrate
the target by including `engine/tools/benchmark.cmake` from `engine/CMakeLists.txt` after
`core.cmake` (the file already includes `core.cmake` itself when needed); it is deliberately not
wired into the main build here.

## Limitations

* The fixture is synthetic: no generation, no floor transitions, no deaths, no coin or shop
  paths, and a catalogue HP variant. It measures per-tick decision, movement and melee combat
  cost at 100 actors, not expedition throughput end to end.
* Equivalence is limited to the public view, as described above.
* Timing is wall-clock on Windows with no CPU pinning or isolation; scheduler noise shows in the
  maximum samples, and only two independent run sets were taken. The harness is deterministic in
  state, not in timing.
* `make_arena_simulation` is documented as internal test support. The harness deliberately uses
  it to get a controlled floor without production changes; that dependency is the only reason it
  includes `engine/src`.
* No profile path is configured, so no SQLite file is opened and no rewards run.

## Outputs

```
build/performance/content/catalogue.json            content variant (recorded above)
build/performance/build-log.txt                     harness build (0 warnings)
build/performance/baseline-b402ae4/summary.json     environment, work, equivalence, latency
build/performance/baseline-b402ae4/tick-samples.csv per-tick samples (participants,rep,tick,ns)
build/performance/baseline-b402ae4/run-log.txt      console output
build/performance/baseline-b402ae4-repeat/          confirmation run, same layout
```
