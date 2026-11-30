# Native host: build, launch and checks

Owner: the host agent. Scope: `engine/include/connection.hpp`, `engine/src/connection.cpp`,
`engine/src/host_control.hpp`, `engine/src/main.cpp`, `engine/CMakeLists.txt`,
`engine/tests/host_tests.cpp`, `engine/tools/capture-expedition.mjs`, this file, and the shared
contract files
`frontend/src/protocol-v2.ts`, `contracts/expedition-v2.json` and `docs/protocol-v2.md`.
The engine rules belong to the core agent (`engine/include/simulation.hpp`); the browser
application belongs to the web agent.

The host owns the DCDC handshake, sessions, command validation, snapshots, deltas,
reconnection and the fixed-step clock. RFC 6455 (HTTP upgrade, masking, fragmentation,
ping/pong, close) belongs to libwebsockets; every JSON message uses nlohmann/json.

Two wires are served:

* **protocol v1** — `contracts/first-slice.json` / `docs/parallel-start.md`, the first-slice
  fixture sandbox. Kept unchanged for the regressions of the fixed scenario.
* **protocol v2** — `contracts/expedition-v2.json` / `docs/protocol-v2.md`, the expedition
  with loadout, combat, bosses, the exit and the terminal phases. It runs two floors by
  default and `--floors` selects 2 to 5 without any wire change.

## Launch

Expedition, for the browser:

```sh
build/host-agent/dcdc_host.exe --content data --scenario expedition --seed 1 --port 8765

# Five floors instead of the default two; the wire is unchanged.
build/host-agent/dcdc_host.exe --content data --scenario expedition --floors 5 --port 8765
```

The endpoint is `ws://127.0.0.1:8765/` on loopback only and speaks the WebSocket subprotocol
`dcdc`; the client announces the wire version in its first message:

```ts
const socket = new WebSocket("ws://127.0.0.1:8765/", "dcdc");
socket.send(JSON.stringify({ type: "hello", version: 2 }));
```

`frontend/src/connection.ts` opens the socket with the same subprotocol
(`new WebSocket(this.url, "dcdc")`), so the browser completes the handshake against
libwebsockets 4.4.0. A client that offers none is logged and closed instead of being left
hanging (see "Known limitations"). The wire itself is documented in `docs/protocol-v2.md`.

## Options

| Option | Default | Meaning |
| --- | --- | --- |
| `--content <dir>` | `DCDC_CONTENT_DIR`, then `data` | Catalogue directory (`catalogue.json`) |
| `--scenario <name>` | `expedition` | `expedition`: the procedural game, protocol v2. `fixture`: the first-slice sandbox, protocol v1 and v2 |
| `--floors <2..5>` | `2` | Expedition length. Bosses open the exit and shop before the last floor. A five-floor expedition includes the Warden Ascendant encounter. Rejected with `--scenario fixture` |
| `--seed <number>` | `1` | Floor generation and run seed |
| `--port <port>` | `8765` | Loopback WebSocket port |
| `--participants <1\|2\|4>` | `1` | Enemy-intent partitions handed to the engine |
| `--profile <path>` | none | SQLite profile for permanent rewards; expedition only, rejected with `--scenario fixture` |
| `--help` | | Usage text |

`DCDC_LWS_LOG=1` raises the libwebsockets log level; without it only errors are printed.
`Ctrl+C` (or `SIGTERM`) stops the tick loop, closes the endpoint and exits.

`--profile` is rejected with `--scenario fixture`, which has no rewards. The profile file and
its schema are created on first use; an unreadable or unwritable profile logs
`dcdc profile: ...` and play continues. The architecture's permanent rewards section describes
the grant and retry behavior.

## Five floors

`--floors` makes the expedition 2 to 5 floors long; any other value is rejected, and so is
`--floors` with `--scenario fixture`, which has one fixed floor. The floor count belongs to the
run, so `exitAvailable` and the shop open after the boss of every floor before the last. On
floor five, with the shipped catalogue, the Warden's defeat summons the Warden Ascendant on
the same floor. Its defeat wins the run. Health, both weapons, the active
slot, the equipped body item and its installed modifier instances, coins, the run-local sharpen
bonus and entity and effect-instance IDs carry across every transition. A five-floor victory grants the same single `vigor` upgrade once, at ordinal 1.

Nothing on the wire changes: the browser sees floor numbers and the same messages, so a page
pointed at `--floors 5` plays the longer expedition through character selection alone. The
native suites cover a five-floor arena lifecycle, a generated five-floor walk (seed 28 with the
real shop) and the default two-floor control. The browser suite adds a five-floor route against
`--floors 5` (seed 28): the same reference walk, the real shop at each of the four windows it
passes, and a walk budget of 2.5x the two-floor route because the route is longer. That route
is tight by design of the content, not of the test: the run reaches the final boss with 1 to 4
health, so its outcome follows the engine's own cadence. No character, catalogue, health or
retry change was made to help it; `.git/five-floor-report.txt` records the measurements.

Wire version policy: version 2 is accepted on every host; version 1 is accepted only by the
fixture scenario, because v1 cannot express the expedition phases, loadout, boss flag or exit.
Any other version receives `unsupportedVersion` and is disconnected.

## Build

Use a build directory of your own; `build/host-agent` is ignored by Git.

```sh
cmake -S engine -B build/host-agent -G Ninja \
      -DCMAKE_CXX_COMPILER="C:/msys64/mingw64/bin/g++.exe" \
      -DCMAKE_MAKE_PROGRAM="C:/msys64/mingw64/bin/ninja.exe" \
      -DCMAKE_PREFIX_PATH="C:/msys64/mingw64" \
      -DCMAKE_BUILD_TYPE=Debug
cmake --build build/host-agent --parallel
```

Prerequisites: CMake 3.16+, Ninja, MSYS2 GCC 15 from `C:/msys64/mingw64` (the MinGW.org GCC 6.3
first on `PATH` cannot compile the frozen C++17 headers), libwebsockets 4.4
(`find_package(libwebsockets CONFIG REQUIRED)`, target `websockets_shared`) and nlohmann/json
3.12 from the same prefix. `C:/msys64/mingw64/bin` must be on `PATH` when running, so
`libwebsockets.dll` is found.

`engine/CMakeLists.txt` includes `engine/core.cmake` when present, so `dcdc_core`, its tests and
the `dcdc_host` executable build together. Two build details are deliberate:

* the shipped libwebsockets config calls `include_directories()` at directory scope with an
  unresolved import prefix, so the build keeps the directory include list clean around
  `find_package`;
* the host targets (and `dcdc_core`, which links a header-only imported target) use
  `NO_SYSTEM_FROM_IMPORTED`, because passing the compiler's own include root as `-isystem`
  breaks `#include_next <stdlib.h>` on GCC 15 and nothing compiles.

## Checks

```sh
ctest --test-dir build/host-agent --output-on-failure
```

| Test | What it runs |
| --- | --- |
| `dcdc_host_tests` | v1 codec against `contracts/first-slice.json`, the v1 loopback endpoint against an injected double, the v2 codec against `contracts/expedition-v2.json`, and the v2 loopback endpoint against an injected expedition double |
| `dcdc_host_engine_tests` | The v1 route with the real engine and `data/catalogue.json` |
| `dcdc_host_engine_expedition` | The expedition route with the real engine: selection, combat, weapon switch, reconnection, both bosses, the floor change and the victory |
| `dcdc_host_capture` | The captured `floorTwo`, `victory` and `defeat` messages replayed against `dcdc_host.exe`; skips when the executable was not built |
| `dcdc_engine_tests` | The core agent's suite, registered by `core.cmake` |
| `dcdc_metaprogression_tests` | The SQLite ledger: first-open schema, grants, duplicate delivery, rollback and retry, run-key allocation, and persistence across reopen |

The test binary also runs on its own:

```sh
build/host-agent/dcdc_host_tests.exe                     # v1 + v2 against the doubles
build/host-agent/dcdc_host_tests.exe --engine data        # v1 against the real engine
build/host-agent/dcdc_host_tests.exe --engine-expedition data   # expedition, real engine
```

### Replaying the captured fixtures

`floorTwo`, `victory` and `defeat` in `contracts/expedition-v2.json` are messages the real
executable produced. They are replayed with:

```sh
node engine/tools/capture-expedition.mjs --host build/host-agent/dcdc_host.exe
```

The script spawns the host twice — seed 2 fought to a victory, seed 8 to a defeat on floor 2 —
opens each socket with the `dcdc` subprotocol, plays the expedition and compares the entries with
what the engine produced: type, phase, session, run, floor, floor rows, characters, weapons, the
actor ids installed by the floor change, the boss leaving the view at victory and the player
leaving it at defeat, and the derived ability with its countdown (null once the player leaves
the view, which is why the defeat entry carries no ability). It exits non-zero on a mismatch and
prints both sides.

The replay is a live run, so ticks, revisions, health and actor positions differ every time;
only the engine-owned structure is compared. Coin balances and shop offers are not compared,
because a wall-clock walk varies with the enemies defeated; the economy fields in `floorTwo`,
`victory` and `defeat` were observed in a capture replay, and the codec checks compare them as
fixtures. A run that ends early (the scripted player dying on the way) is retried up to four
times. It needs the frontend dev dependencies for `ws`
(`npm --prefix frontend install`) and the same `PATH` as the host (`C:/msys64/mingw64/bin`).

The same replay is a CTest entry, `dcdc_host_capture`, so a plain `ctest` run keeps the contract
checked instead of relying on someone remembering the command. It gets a 300 s timeout and
reports CTest's skip code (77) when `dcdc_host.exe` is missing, printing
`skipped: <path> is not built; build the dcdc_host target first`; the entry is registered only
when Node is on `PATH` at configure time.

### What the injected-double suite covers

Codec (v1): publication cadence, selection/running/moved/recovered snapshots and deltas
compared with the fixture, command decoding and its rejection rules.

Endpoint (v1): hello baseline, a command sent before hello, select, movement delta with its base
revision, duplicate sequence, resync, second connection superseding the first, late close of the
superseded socket, unsupported version.

Codec (v2): every message of `contracts/expedition-v2.json` — selection, running, attack,
weapon switch, the boss defeat that opens the shop, the shop purchase, the armor purchase,
the reconnect baseline with the equipped body item, the floor change, victory and defeat —
compared field by field; the
encoder refuses a delta across floors; a reference client applier accepts a chained delta, keeps
omitted fields, and rejects both a previous-floor delta and a wrong base revision; the new
intents decode and their invalid forms are rejected. The ability view and its independent
cooldown are compared in the snapshot and in a delta, an explicit null clear is accepted, and
`useAbility` is accepted on v2 and refused on v1.

Endpoint (v2): a version 2 hello, a version 1 client refused, the running baseline with both
weapon cadences and the boss flag, a melee hit as a delta on the delivered base revision, the
duplicate/foreign-session/stale-run commands ignored without acknowledgement, a resync, the
weapon switch as a changed view field, the ranged kill of the boss with the exit opening, the
floor change as a snapshot that keeps run and session and replaces geometry and actors, health
and loadout surviving the change, no delta ever carrying the previous floor, a reconnection in
the middle of the fight that keeps run, floor, phase, health, weapon, boss and damage while
dropping the superseded session's commands and held direction, the second boss and the victory
snapshot, malformed JSON and unknown message types answered with `invalidMessage` without
ending the session, and every delta chaining onto the previously delivered revision.

The economy is checked on the same route: the boss delta opens the shop with its coins, a
purchase travels as the new balance and the withdrawn offer, the armor purchase also carries
`view.armor` as the item appears, a disconnect that follows reads it from the full snapshot,
deltas that omit the economy keep the baseline's values, an explicit `view.armor: null` can
clear it, an older v2 baseline without the field stays valid as unarmored, and v1 snapshots
and deltas never carry the economy fields or armor. The loot codec is checked beside it: a view
with a drop publishes its definition, rarity, character list and tile, a floor without one omits
`loot` entirely (so the captured fixtures stay byte-identical), the v1 snapshot never carries it,
an accepted pickup is a delta with an explicit `view.loot: null` and the rare `view.armor`, and
`pickUpLoot` decodes on v2. The focused browser route in `frontend/tests/expedition-native.spec.ts`
covers the same drop end to end.

Transport faults are provoked by the client: duplicate and foreign identities, raw malformed
payloads, abrupt reconnection, and a client that stops reading for two seconds while the run
keeps ticking and a new client recovers the true state.

### Results on this machine

Real engine (`--engine` on the fixture floor, `--engine-expedition` with seed 8):

* selection without loadout, then run 1 on floor 1 with blade 12 / wand 18, full health, one
  boss and the exit sealed;
* two attacks in the same window damage the adjacent enemy once (weapon cadence) and both are
  acknowledged;
* the weapon switch is published as the active slot 1;
* a reconnection keeps run, floor, phase, loadout, the damage dealt and the player position,
  does not heal, and the session stays stationary until fresh input;
* the client then clears the generated floor with the shared route search, killing whatever
  blocks the way and the boss itself, and takes the exit it opens: the floor-two snapshot keeps
  run 1, session 2, both weapons, the active slot and the player's id, does not heal the player,
  starts the new floor sealed and replaces every actor with ids above the previous floor's;
* the same route then fights the second floor until the second boss dies: the engine publishes
  victory on that tick, so the last floor never takes an exit command. The victory snapshot
  keeps run 1 and floor 2, still shows the surviving player, and no longer carries a boss.

`fight_until` resamples every 25 ms: the movement cadence is 6 ticks, so a looser loop lets the
chasers land hits between turns and the run dies on the second floor before the boss does. The
search still goes through `engine/src/test_navigation.hpp`, and enemies that step between the
snapshot and the tick that resolves an attack are covered by swinging in all four directions —
a refused or missed attack costs no cadence.

Injected double: the codec and endpoint cases above, over the same two-floor expedition from
selection to the victory snapshot.

Real Chromium against `dcdc_host.exe --scenario expedition --seed 8`: the socket opens with the
`dcdc` subprotocol, the selection baseline arrives, `selectCharacter` produces the running
baseline (29 rows, `blade:12`, `wand:18`, 10 HP, one boss, exit sealed).

The `floorTwo`, `victory` and `defeat` examples of `contracts/expedition-v2.json` are captured
from scripted runs of `dcdc_host.exe` (floor change at tick 185, victory at tick 329, defeat at
tick 277); `docs/protocol-v2.md` and the fixture's `_provenance` record each seed.

`ctest`: six entries when Node is available (the capture check is registered only then);
`dcdc_host_capture` skips when `dcdc_host.exe` was not built.

## Known limitations

* **libwebsockets 4.4.0 truncates the 101 response when no subprotocol is negotiated.** The
  final CRLF of the header block is missing, so no browser can finish the handshake:

  ```text
  GET / HTTP/1.1 ...   (no Sec-WebSocket-Protocol)
  <- HTTP/1.1 101 Switching Protocols\r\nUpgrade: WebSocket\r\nConnection: Upgrade\r\n
     Sec-WebSocket-Accept: <value>\r\n            <- the header block ends here
  ```

  With `Sec-WebSocket-Protocol: dcdc` the same build ends the block with `\r\n\r\n`. The public
  headers of this release expose no way to inject the header, so the host logs and closes a
  client that offers none instead of leaving it hanging; `frontend/src/connection.ts` passes
  `"dcdc"`. Removing the requirement needs a libwebsockets release with the upgrade-header fix.
* `--participants` is forwarded to the engine unchanged; the 1/2/4 equivalence is the core
  agent's check, not repeated here.
* The outbound queue is bounded (`HostOptions::outbound_backlog`, 128 by default) and a client
  that stops reading never stalls the clock. The v2 double run lowers the limit to 24 so the
  backlog-drop path is reachable, but its assertions accept either outcome: whether
  libwebsockets closes the congested socket or the host drops the backlog and rebuilds from a
  snapshot, the run survives and the next connection sees the true state. Which branch is taken
  is not pinned by a check.
* One host runs per process. `engine/src/host_control.hpp` exposes the shutdown request used by
  `main` and the checks; it is not part of the wire contract.
