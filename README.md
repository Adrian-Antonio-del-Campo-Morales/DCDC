# DCDC

A single-player fantasy roguelite with an authoritative C++17 simulation and an isometric Canvas 2D browser client. The playable expedition has two procedurally generated floors by default (`--floors` selects 2 to 5), an inter-floor shop, and a Warden boss on each floor. Sentinels appear throughout the expedition and archers join from floor three. Wanderer starts with a blade, a wand, the Keen Edge passive and Sunder. The unlockable Vanguard starts with a blade and Cleave. A separate v1 fixed-floor fixture exercises movement, collision and reconnection.

## Run locally on Windows

From the repository root, use PowerShell with MSYS2 MINGW64 GCC, Ninja, CMake, libwebsockets, nlohmann/json, and SQLite 3 installed. Install the frontend dependencies with Node.js 24 and npm.

```powershell
$env:Path = "C:\msys64\mingw64\bin;$env:Path"
cmake -S engine -B build/host-agent -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe -DCMAKE_PREFIX_PATH=C:/msys64/mingw64
cmake --build build/host-agent
npm --prefix frontend ci
npm --prefix frontend run host:native -- --scenario expedition --seed 2 --content data
```

In another terminal run `npm --prefix frontend run dev` and open the local URL printed by Vite. Choose a character and follow the controls shown beside the canvas. Defeated enemies earn coins. After clearing a non-final floor, you can spend them on healing, a run-local damage upgrade, a hit echo, body armor, the rolled `ashen_edge` weapon, the `focusing_lens` passive or the magic `ember_staff` before pressing Enter to advance. With `--floors 5`, the fifth Warden summons the Warden Ascendant, and defeating the Ascendant wins the expedition. Shorter runs end when their last Warden falls. Reconnecting to the running host restores the current run. **Play again** returns to character selection.

To keep permanent progression, append `--profile <path>` to the host command; the SQLite file and its schema are created on first use. An expedition victory earns one `vigor` upgrade level and unlocks the `vanguard` character (14 HP, blade only, no passive); once the profile write succeeds, the upgrade applies from the first attack of a run started afterwards, and **Play again** or a host restart on the same profile lists both characters at selection. Without `--profile`, selection still lists only `wanderer`. If the profile cannot be written when the reward is due, the run still ends in victory, the host prints `dcdc profile: ...`, and the pending grant is retried about once a second while the host keeps stepping; it is lost if the process exits before it commits. Without `--profile`, runs are unchanged and deterministic, and `--scenario fixture` rejects the flag.

On floor one, Wanderer can collect the rare `duelist_coat`. Walk onto the marked tile and press **G** or use **Pick up**. The coat replaces any equipped body armor and carries across floors.

## The Brood Warren campaign

The Brood Warren campaign runs on the same DCDC tile simulation and local host. Build the host
as above, then start the campaign and frontend from separate terminals:

```powershell
npm --prefix frontend run host:brood
npm --prefix frontend run dev
```

Open <http://127.0.0.1:5173/>. Choose Expedition for the three-floor campaign with branching
rooms and a floor map. For practice, select any of the 22 encounters and use the character's
preset or configure weapons, armour and skills. The expedition starts with the character's
weapons and a skill point. Hold the left mouse button to attack in a cardinal direction,
or use the keyboard. Right-click switches weapons after the current attack recovers.

Clear a room to open its doors. Approach the marked reward tile to take a reward. In safe
rooms, use Equipment to inspect effective stats, preview a change, equip, replace or remove
an item. Pause freezes the simulation. End expedition and review records the fight in progress
and opens the room history. Campaign victories support the optional native SQLite profile.

The lab replays the selected room using its recorded inputs. Try a custom build, remove a
piece, test replacements in its slot, restore the original build at journal event ticks or
reroll combat luck. Pin one recording and open a second file to compare their boards, health
and event ancestry. Use the combat analysis selector to inspect damage, mitigation, recovery,
attacks, statuses, actors or time intervals. The boards show samples every 12 ticks and on
events. A variant can end early or still be fighting when the inputs end.

Use **Prepare recording** and **Download recording** to export a `.dcdc-fight` file. **Open
recording** reconstructs the original fight from the beginning of its run and verifies the
result and a rolling checksum computed from the state at every tick. New recordings embed
the BW catalogue definitions, seed and profile damage used by the run. The limit is 2 MiB
per file, five minutes per recorded fight and 240,000 ticks of expedition history. Original
BW `.fight` and `.exploration` files open in the bundled BW WebAssembly viewer under their
original rules.

**Study builds** plays the selected practice encounter, or the most recently recorded room,
with all five presets on the same eight seeds. Advanced studies accept 1–64 seeds for portal
groups, rooms with floor-level gear, character × build, ablation across encounters and complete
expeditions. The tables report wins, remaining health, damage, healing, time and expedition
progress. The scripted player dodges telegraphed attacks, chooses routes and collects loot.
An unfinished fight counts as a loss at 9,000 ticks, or 72,000 for an expedition.

`data/brood-warren.json` holds the imported definitions. Reach, cadence and damage are adapted
to the DCDC tile rules. Regular v1 fixtures and the ordinary DCDC expedition still use
`data/catalogue.json`. Focused native coverage is available with
`ctest --test-dir build/host-agent -R dcdc_brood_tests --output-on-failure` after building that target.

### Native lab and offline build

Build the `dcdc_brood` target alongside the host. Invoke the executable in your build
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
python engine/tools/build-brood-html.py --include <path-to-headers>
```

Open `build/dcdc-brood.html` directly. It embeds the DCDC simulation, content, interface and
original BW viewer. The offline build uses manual recording import and export for history.

## Implementation and checks

- [Engine](engine/CORE.md) covers simulation, procedural generation, and deterministic tests.
- [Host](engine/HOST.md) covers command-line options, sessions, and loopback verification.
- [Browser](frontend/README.md) covers controls, rendering, and Playwright tests.
- [Protocol v2](docs/protocol-v2.md) defines the expedition wire format. The [fixed-floor contract](docs/parallel-start.md) documents v1.
- [Architecture](docs/architecture.md), [design targets](docs/design.md), and [acceptance criteria](docs/verification.md) describe the current slice and the larger game.
- [Vertical prototype plan](docs/vertical-prototype.md) defines the proposed scope, delivery order and acceptance gates for the next milestone.
- [TODO](TODO.md) tracks open defects, verification gaps, and the remaining work for the full game.
