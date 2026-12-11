# DCDC

A single-player fantasy roguelite with an authoritative C++17 simulation and an isometric Canvas 2D browser client. Play a three-floor expedition with branching rooms or use the Combat Lab to practice encounters and study recorded fights.

## Run locally on Windows

From the repository root, use PowerShell with MSYS2 MINGW64 GCC, Ninja, CMake, libwebsockets, nlohmann/json, and SQLite 3 installed. Install the frontend dependencies with Node.js 24 and npm.

```powershell
$env:Path = "C:\msys64\mingw64\bin;$env:Path"
cmake -S engine -B build/host-agent -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe -DCMAKE_PREFIX_PATH=C:/msys64/mingw64
cmake --build build/host-agent
npm --prefix frontend ci
npm --prefix frontend run host:native
```

In another terminal run `npm --prefix frontend run dev` and open the local URL printed by Vite. To keep permanent progression, start the host with `npm --prefix frontend run host:native -- --profile <path>`.

## DCDC campaign

Choose a character to start the three-floor expedition with
branching rooms and a floor map. For practice, open **Combat Lab** and expand **Practice an
encounter** under **Replay unchanged**. Choose any of the 22 encounters and use the character's
preset or configure weapons, armour and skills. The expedition starts with the character's
weapons and a skill point. Hold the left mouse button to attack in a cardinal direction,
or use the keyboard. Right-click switches weapons after the current attack recovers.

Clear a room to open its doors. Approach the marked reward tile to take a reward. In safe
rooms, use Equipment to inspect effective stats, preview a change, equip, replace or remove
an item. Pause freezes the simulation. End expedition and review records the fight in progress
and opens the room history. Campaign victories support the optional native SQLite profile.

The lab has separate steps for replaying unchanged, replaying with other effects and comparing
builds. It replays the selected room using its recorded inputs. Try a custom build, remove a
piece, test replacements in its slot, restore the original build at journal event ticks or
reroll combat luck. Pin one recording and open a second file to compare their boards, health
and event ancestry. The review shows a trace by time or fighter, individual rolls and their
thresholds, damage before and after effects, and the fighters' final health, positions and
attack counts. New recordings allow tick-by-tick inspection of the published board state.
The analysis selector also groups damage, mitigation, recovery, attacks and statuses. A
variant can end early or still be fighting when the inputs end.

Use **Save recording** to export a `.dcdc-fight` file. **Open
recording** reconstructs the original fight from the beginning of its run and verifies the
result and a rolling checksum computed from the state at every tick. New recordings embed
the catalogue definitions, seed and profile damage used by the run. The limit is 2 MiB
per file, five minutes per recorded fight and 240,000 ticks of expedition history. The game
and its replays share the same renderer.

**Study builds** plays the selected practice encounter, or the most recently recorded room,
with all five presets on the same eight seeds. Advanced studies accept 1–64 seeds for portal
groups, rooms with floor-level gear, character × build, ablation across encounters and complete
expeditions. The tables report wins, remaining health, damage, healing, time and expedition
progress. The scripted player dodges telegraphed attacks, chooses routes and collects loot.
An unfinished fight counts as a loss at 9,000 ticks, or 72,000 for an expedition.

`data/campaign.json` defines the campaign encounters, items and skills. The regression
scenarios documented in [Host](engine/HOST.md) use `data/catalogue.json`. Focused native coverage is available with
`ctest --test-dir build/host-agent -R dcdc_campaign_tests --output-on-failure` after building that target.

### Native lab and offline build

Build the `dcdc_lab` target alongside the host. Invoke the executable in your build
directory with these commands.

| Commands | Result |
| --- | --- |
| `validate`, `catalogue`, `effects`, `encounters` | Validate or inspect the bundled catalogue. Pass an alternate file to inspect it. |
| `set <file> <pointer> <json> <output>` | Validate a JSON Pointer edit and write a new catalogue. |
| `sample <encounter-or-expedition> <character> <seed> <file>` | Generate a verified-format recording with the study controller. |
| `corpus <new directory> <character> <seed>` | Generate every encounter and an index for a shared character and seed. |
| `check <file>`, `rooms <file>`, `trace <file> [room index]` | Verify a file, list its visited rooms or inspect one journal. |
| `compare <file> [change]`, `compare-files <first> <second>` | Run an alternative or compare two independently recorded fights. |
| `study three-goblins`, `study expedition:4:`, `replay-study <file> luck` | Run balance studies or reroll a recorded fight. |

With an activated Emscripten SDK and a directory containing `nlohmann/json.hpp`, build the
single HTML file. On Windows, pass `--compiler <path to em++.exe>` if needed.

```powershell
npm --prefix frontend run build
python engine/tools/build-dcdc-html.py --include <path-to-headers>
```

Open `build/dcdc.html` directly. It embeds the DCDC simulation, content and interface.
The offline build uses manual recording import and export for history.

## Implementation and checks

- [Engine](engine/CORE.md) covers simulation, procedural generation, and deterministic tests.
- [Host](engine/HOST.md) covers command-line options, sessions, and loopback verification.
- [Browser](frontend/README.md) covers controls, rendering, and Playwright tests.
- [Protocol v2](docs/protocol-v2.md) defines the expedition wire format. The [fixed-floor contract](docs/parallel-start.md) documents v1.
- [Architecture](docs/architecture.md), [design targets](docs/design.md), and [acceptance criteria](docs/verification.md) describe the current slice and the larger game.
- [Vertical prototype plan](docs/vertical-prototype.md) defines the proposed scope, delivery order and acceptance gates for the next milestone.
- [TODO](TODO.md) tracks open defects, verification gaps, and the remaining work for the full game.
