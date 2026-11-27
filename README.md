# DCDC

A browser-based fantasy roguelite dungeon crawler with 2.5D isometric graphics.

## Repository layout

- `engine/src/` contains the C++17 engine source files.
- `engine/include/` contains the engine headers.
- `frontend/src/` contains the TypeScript and CSS sources for the HTML5 Canvas 2D client.
- `frontend/public/assets/` holds client graphics and audio assets.
- `data/` holds configuration and game content definitions in JSON.
- `docs/` contains the design and architecture documents.

## Documentation

- [Design and scope](docs/design.md) describes a run, the minimum content targets, and development milestones.
- [Architecture](docs/architecture.md) defines state ownership, tick execution, concurrency, the client protocol, and the implementation sequence.
- [Parallel implementation guide](docs/parallel-start.md) defines the first playable slice and the contracts shared by the engine, WebSocket host, and browser agents.
- [Verification criteria](docs/verification.md) defines the gameplay and technical acceptance criteria.

## Status

Development is at the module-scaffolding stage. The engine and browser source files document responsibilities and integration points. Runtime behavior and build targets are still to be implemented.
