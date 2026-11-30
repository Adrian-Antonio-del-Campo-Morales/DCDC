# DCDC

A single-player fantasy roguelite with an authoritative C++17 simulation and an isometric Canvas 2D browser client. The playable expedition has two procedurally generated floors by default (`--floors` selects 2 to 5), two starting weapons you can swap, a rolled shop weapon, a magic shop staff whose bolt arcs, roaming enemies, a boss on each floor, and victory and defeat screens. A separate fixed floor exercises movement and reconnection.

## Run locally on Windows

From the repository root, use PowerShell with MSYS2 MINGW64 GCC, Ninja, CMake, libwebsockets, nlohmann/json, and SQLite 3 installed. Install the frontend dependencies with Node.js 24 and npm.

```powershell
$env:Path = "C:\msys64\mingw64\bin;$env:Path"
cmake -S engine -B build/host-agent -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe -DCMAKE_PREFIX_PATH=C:/msys64/mingw64
cmake --build build/host-agent
npm --prefix frontend ci
npm --prefix frontend run host:native -- --scenario expedition --seed 2 --content data
```

In another terminal run `npm --prefix frontend run dev` and open the local URL printed by Vite. Choose a character and follow the controls shown beside the canvas. Defeated enemies earn coins. After clearing the first boss, you can spend them on healing, an attack upgrade, a hit echo, body armor, the rolled `ashen_edge` weapon, the acquired-passive `focusing_lens` or the magic `ember_staff` before pressing Enter to advance. Defeating the second boss ends the expedition. Reconnecting restores the current run. **Play again** returns to character selection.

To keep permanent progression, append `--profile <path>` to the host command; the SQLite file and its schema are created on first use. An expedition victory earns one `vigor` upgrade level and unlocks the `vanguard` character (14 HP, blade only, no passive); once the profile write succeeds, the upgrade applies from the first attack of a run started afterwards, and **Play again** or a host restart on the same profile lists both characters at selection. Without `--profile`, selection still lists only `wanderer`. If the profile cannot be written when the reward is due, the run still ends in victory, the host prints `dcdc profile: ...`, and the pending grant is retried about once a second while the host keeps stepping; it is lost if the process exits before it commits. Without `--profile`, runs are unchanged and deterministic, and `--scenario fixture` rejects the flag.

## Implementation and checks

- [Engine](engine/CORE.md) covers simulation, procedural generation, and deterministic tests.
- [Host](engine/HOST.md) covers command-line options, sessions, and loopback verification.
- [Browser](frontend/README.md) covers controls, rendering, and Playwright tests.
- [Protocol v2](docs/protocol-v2.md) defines the expedition wire format. The [fixed-floor contract](docs/parallel-start.md) documents v1.
- [Architecture](docs/architecture.md), [design targets](docs/design.md), and [acceptance criteria](docs/verification.md) describe the current slice and the larger game.
