# DCDC

A single-player fantasy roguelite with an authoritative C++17 simulation and an isometric Canvas 2D browser client. The playable expedition has two procedurally generated floors, two interchangeable weapons, roaming enemies, a boss on each floor, and victory and defeat screens. A separate fixed floor exercises movement and reconnection.

## Run locally on Windows

From the repository root, use PowerShell with MSYS2 MINGW64 GCC, Ninja, CMake, libwebsockets, and nlohmann/json installed. Install the frontend dependencies with Node.js 24 and npm.

```powershell
$env:Path = "C:\msys64\mingw64\bin;$env:Path"
cmake -S engine -B build/host-agent -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe -DCMAKE_PREFIX_PATH=C:/msys64/mingw64
cmake --build build/host-agent
npm --prefix frontend ci
npm --prefix frontend run host:native -- --scenario expedition --seed 2 --content data
```

In another terminal run `npm --prefix frontend run dev` and open the local URL printed by Vite. Choose a character and follow the controls shown beside the canvas. After clearing the first boss, press Enter to advance. Defeating the second boss ends the expedition. Reconnecting restores the current run. **Play again** returns to character selection.

## Implementation and checks

- [Engine](engine/CORE.md) covers simulation, procedural generation, and deterministic tests.
- [Host](engine/HOST.md) covers command-line options, sessions, and loopback verification.
- [Browser](frontend/README.md) covers controls, rendering, and Playwright tests.
- [Protocol v2](docs/protocol-v2.md) defines the expedition wire format. The [fixed-floor contract](docs/parallel-start.md) documents v1.
- [Architecture](docs/architecture.md), [design targets](docs/design.md), and [acceptance criteria](docs/verification.md) describe the current slice and the larger game. Persistent upgrades, shops, and the full content targets are future work.
