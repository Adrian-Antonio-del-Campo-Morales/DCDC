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

## Implementation and checks

- [Engine](engine/CORE.md) covers simulation, procedural generation, and deterministic tests.
- [Host](engine/HOST.md) covers command-line options, sessions, and loopback verification.
- [Browser](frontend/README.md) covers controls, rendering, and Playwright tests.
- [Protocol v2](docs/protocol-v2.md) defines the expedition wire format. The [fixed-floor contract](docs/parallel-start.md) documents v1.
- [Architecture](docs/architecture.md), [design targets](docs/design.md), and [acceptance criteria](docs/verification.md) describe the current slice and the larger game.
- [Vertical prototype plan](docs/vertical-prototype.md) defines the proposed scope, delivery order and acceptance gates for the next milestone.
- [TODO](TODO.md) tracks open defects, verification gaps, and the remaining work for the full game.
