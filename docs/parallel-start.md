# First playable slice: integration contract

Deliver one local flow: connect, select the single catalogue character, move on a fixed floor, collide with a wall or stationary enemy, disconnect, and recover the same run. This slice implements the first headless step and its browser path from [the architecture](architecture.md). Combat, AI workers, procedural floors, loot, and SQLite come later. Use English for project files.

## Frozen seams

* [simulation.hpp](../engine/include/simulation.hpp) is the native host's only gameplay dependency. Core implements the factory. The host can inject a test implementation of the same interface. Each step advances the process-wide tick once, including while selecting. An empty batch advances time. clear_input drops held movement immediately without advancing time. view returns a complete value, safe to hand to transport.
* [protocol.ts](../frontend/src/protocol.ts) specifies the literal JSON keys and alternatives for v1 of this slice. Use a single local WebSocket at ws://127.0.0.1:8765/ for play. The browser is served over HTTP on loopback. Wire encoding and session bookkeeping belong to the host. Internal C++ names never appear on the wire.
* [wire examples](../contracts/first-slice.json) contain typed example messages, including a stale delta for a negative test. Treat these three files and this guide as shared read-only inputs during parallel work. Report a needed change with the failing case so the coordinator can update both sides together.

## Headless semantics

On startup the selection view has null run, floor and player IDs, null geometry, no entities and one selectable definition, "wanderer". Agent A owns the JSON format under data/. Its content must also define "sentinel". Reject invalid catalogue data at startup with the source and field. A valid selection begins run 1 on floor 1. The fixture rows are ["#####","#...#","#.#.#","#...#","#####"]. Coordinates are integer tiles from the top left; x increases right, y increases down. "#" is solid. Player 1 starts at (1,1) with 10 HP, enemy 2 at (3,1) with 5 HP. Publish actors in ID order and retain the character list across phases.

Apply commands in supplied order. Ignore a selection outside selection phase, an unknown definition, and movement outside running phase. Legal movement is stationary or one cardinal direction. Retain the latest direction until changed. On every sixth global tick after consuming commands, attempt one tile; walls, bounds, and occupied tiles block it. Never advance on view() or clear_input(). This movement cadence is a deliberately small fixture for validating the complete route.

## Socket and client semantics

On hello version 1, send a complete snapshot, with a new positive session, revision 1 and ack 0. Superseding a session or disconnecting clears held and queued input from that session on the simulation thread. Preserve the active run. A superseded socket's later close must not clear input from its successor. Do not accept gameplay commands before hello. Unsupported versions receive an error and close. Reject malformed messages without touching game state.

Sequences start at 1 per session. Queue valid commands in received order, ignoring old or duplicate sequences and wrong-session or wrong-run messages. At the tick boundary recheck identity, convert to native commands and consume the batch. Ack is the highest sequence consumed for that session, including game-rule no-ops; never acknowledge an input merely queued. On reconnect discard old outbound inputs. Keys released, focus lost, and disconnected transport must all eventually clear held movement.

Publish immediately on identity or phase change and on resync, otherwise every third completed tick. Revision advances once per published message in a session. A delta names the last sent revision as its base and carries complete changed actor records plus IDs to remove. The remaining fields in the snapshot are static within this fixture; send a snapshot when they change. Only send deltas against a known sent baseline. Apply deltas atomically on matching identity and base revision with a newer revision; ignore messages from obsolete sockets. On mismatch keep the last good view, request resync once, and wait for a snapshot. Reset interpolation on snapshot. Clear interpolation history for added and removed actors. Treat the ack as metadata, never as an instruction to replay an action.

## Build and ownership

Run native CMake with engine/ as the source directory. Agent A owns engine/core.cmake defining the dcdc_core library (public include directory and C++17), its native test executable and CTest registration. Agent B owns engine/CMakeLists.txt, enables CTest and includes core.cmake when present. B owns the host library/test target and builds the real host executable when dcdc_core exists. A may exercise core.cmake from a temporary standalone CMake driver before B finishes. B must exercise the real socket endpoint against an injected simulation double while A works. C owns frontend tooling and browser tests and uses a local test WebSocket peer until the native executable exists. Use distinct build directories for A and B. Write setup and launch commands in agent-owned files: engine/CORE.md, engine/HOST.md and frontend/README.md respectively.

Start all three agents from the same scaffold revision. They may share the checkout using the paths in their briefs. Agents leave their edits uncommitted and must never push to the repository.

## Integrated acceptance

Launch the actual host with the catalogue in data/, serve the frontend, select the character, move right to (2,1), and confirm further movement into (3,1) or down into (2,2) is blocked. Drop and restore the connection while moving. The new session must show the same run and a stationary player until fresh input arrives. Run the independent test suites first and report the real browser-to-native check separately.

## Module declarations for each agent

The module files contain declarations only. In TypeScript, replace declare with the implementation in the same file. Implement native declarations in the matching .cpp files. Later gameplay modules have named interfaces for subsequent milestones.

1. **Core**: implement the simulation factory and keep held movement in the concrete simulation. In step, increment the tick, consume the batch in order, then on a movement tick call can_enter from movement.hpp. Commit the position only on success. Use view() for an owned copy.
2. **Host**: drain the session inbox, call step(batch), capture the completed view, then call choose_publication from connection.hpp. Request a baseline reset on hello, resync, identity/static changes, or an unsent baseline. Advance the sent revision only when the corresponding message is accepted for ordered delivery.
3. **Browser**: decode and validate the message at the socket boundary. Replace state on a valid snapshot. On a delta call applyDelta from state.ts; on null keep the old state and request one resync. Keep the last two accepted views for rendering. While awaiting a snapshot, suppress further deltas.
