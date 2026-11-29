# DCDC implementation architecture

DCDC runs as a native C++17 process and a TypeScript browser client. The engine is authoritative for movement, hits, loot, floor transitions, and permanent rewards. The browser sends intent and displays published state. This document defines the first implementation. The first playable slice has a [native API, browser protocol, wire fixtures, and parallel implementation guide](parallel-start.md). That guide fixes the exact contracts for character selection, movement, collision, and reconnect. Later systems below describe the architecture to implement.

## Composition and ownership

The native entry point wires together a content catalogue, an optional local profile store, the simulation, and a localhost WebSocket endpoint. The simulation can also be constructed directly in a native test. Its central operation is `step(commands)`: advance exactly one tick using commands already assigned to that tick. Only the executable consults the wall clock or performs socket I/O. Keep domain types free of JSON, SQL, and WebSocket library types.

| Owner | State and operations |
| --- | --- |
| `content` | Load an immutable catalogue from JSON before starting a run. Use stable string IDs for characters, enemies, weapons, armor, abilities, and effects. Validate uniqueness, cross-references, numeric bounds, and C++ behavior IDs on load. Report the file, definition, and failing field. |
| `run` | Own the run seed, tick number, phase, floor number, currency, player build, and current world. Start a character from its definition; permanent upgrade levels add a flat attack bonus applied by the simulation. Carry the player's health, equipment, and passives across floor transitions. |
| `dungeon` | Turn a floor seed and difficulty into a floor value containing a walkability grid, rooms, connections, entry, boss location, and spawn descriptions. The world takes ownership of the accepted floor. |
| `world` | Own the active floor and its live entities. Give each entity a monotonically allocated integer ID unique within the run. Resolve references by ID. Store entities as objects composed of the capabilities they need, initially position, collider, health, and optional enemy controller or projectile data. |
| `equipment` | Manage the player's build within the run. An item instance refers to its catalogue definition and holds its rolled modifiers. Store up to two weapons, one active weapon slot, one equipped body item, and accumulated passives. Apply slot rules when changing the build. |
| `simulation` | Own the tick schedule, command assignment, random stream state, and worker coordination. Invoke movement, enemies, combat, and effects on the current run. Publish a read-only view after a completed tick. |
| `metaprogression` | Load a profile before character selection and commit permanent rewards to SQLite. Runtime entities, rolled loadouts, and floor layouts live in memory for the duration of a run. |

A weapon's base damage is a catalogue value. Its rolled bonus belongs to an item instance. Equipment selects the active instance, combat creates the attack, effects resolves applicable modifiers, and the target's health changes in the world. A body item works through the same path: equipping it installs its catalogue modifier instances once, and the damage build gathers them alongside the active weapon's instances. Adding a damage bonus therefore has a clear path through the engine without teaching the renderer combat rules.

## Simulation clock and concurrency

Start at **60 simulation ticks per second**. Use a monotonic clock and accumulate elapsed time in the native loop. Execute whole fixed steps and retain the remainder. Limit catch-up to four steps per pass through the loop so transport gets serviced during stalls. Discard excess wall-clock backlog after that cap; the tick counter advances once per executed step. Timers, cooldowns, and durations use integer ticks.

The simulation thread is the sole writer of the run and world. Socket input crosses into it through a synchronized inbox. Close the current tick's input batch at its start and stamp accepted commands with that tick for replay. A worker reads an immutable view of the tick's initial world and writes enemy intentions into a private result buffer. Partition enemies by stable entity ID. Join the workers before applying their results in ID order. A concurrency setting of one evaluates the same work inline; two or four means the same total simulation participants including the owner. Socket I/O is outside this count.

| Tick phase | Work and ordering |
| --- | --- |
| 1. Input | Process player commands in ascending connection sequence. Retain the latest movement direction, keep one-shot actions in order, and clear held input on disconnect. Apply equipment selection before resolving attacks. |
| 2. Decisions | Evaluate each enemy controller against the same starting positions and health. Produce movement and attack intentions. Workers cannot mutate another entity or advance a shared random generator. |
| 3. Movement | Resolve attempted movement and collisions against floor geometry and live occupants in ascending actor ID. Combat uses the resulting positions. This gives contested space a reproducible tie-break. |
| 4. Combat and effects | Process attack intentions by actor ID, then by intention order. Check that the actor is alive, the weapon or ability is available, and the target is valid at resolution time. Apply each outcome before processing the next attack. |
| 5. Finalize | Remove defeated entities, activate queued spawns for the next tick, and evaluate run transitions once. Publish only after all writes complete. If the player and boss both die in a resolving effect chain, player defeat takes precedence. |

Use independent deterministic random streams for floor generation, loot, and combat. Derive their seeds from the run seed, a stable numeric purpose tag, and the floor or actor ID as appropriate. Define one fixed seed-mixing algorithm in the engine and lock its output with test vectors. Iterate entities and effect sources in stable order. A replay records seed, catalogue version, initial profile inputs, and tick-stamped commands. Compare canonical simulation state including cooldowns, random streams, and pending actions, ordered by ID; socket timing and render frames have no place in that comparison.

## Combat and effect resolution

The expedition implements cardinal melee and ranged attacks, a flat passive damage bonus, the run-local sharpen bonus, the permanent upgrade bonus read from the profile, catalogue damage modifiers and catalogue on-hit/on-defeat triggers. `engine/src/combat.cpp` resolves the root hit; every health change after it belongs to `engine/src/effects.cpp`.

Model attack resolution as a sequence of typed operations within the tick. Melee checks reach against world coordinates. Ranged and magic behaviors can create projectiles or apply a direct hit according to the weapon's C++ behavior. Enemy controllers submit intentions through the same movement and combat rules as the player.

Every actor and every weapon instance installs its catalogue effect instances once, when it enters the run; an equipped body item installs its instances once, when the shop equips it. The identity is `{instance_id, owner_actor, definition_id}`: `instance_id` is run-local, monotonic and never reused within the run (a new run restarts the allocators), a player's instances and item are retained across floors, and a hit allocates no new installed instances. Actor, passive and equipped-body-item instances are owned by the actor's entity ID; only weapon instances use their Item ID as owner. Modifiers are ordered by `instance_id` alone and their owner is never read, so that distinction documents intent rather than changing behavior. For each hit, gather the flat sources (passives, profile levels, sharpen) and the modifier instances of the active weapon, the equipped body item, the actor and its passives, then add every flat adjustment before applying each multiplier in ascending instance ID order. Each multiplier step multiplies before dividing and truncates toward zero, so the order is observable and independent of the order the caller gathered the instances in. The value is clamped to zero once, after the last multiplier. Content requires positive denominators and nonnegative numerators, and a checked intermediate overflow aborts the run.

A resolved hit records its operation and matches the attacker's `hit_dealt` and the victim's `hit_taken` triggers. A positive-to-zero transition records exactly one defeat and additionally matches `defeat_dealt` and `defeat_taken`. All matching hit and defeat triggers from that completed outcome are merged into one ascending instance ID order before appending their children; event kind has no priority. Zero damage still matches on-hit and never defeats. A trigger's operation deals its own fixed damage to `event_source` or `event_target` and never re-applies the weapon, passive, sharpen or profile bonuses. Operations resolve through one FIFO queue, and the root counts as one operation. Each child carries the trigger instances already used on its causal path, so an instance fires at most once per path, and a queued operation still resolves when the actor that produced it has died. The root may process at most 256 operations; the 257th is a content failure that logs the root and trigger definitions with the path and aborts the run to the defeat phase instead of truncating damage. This provides a concrete failure case for the 1,000-combination verification target.

The shipped catalogue includes optional examples: `blade_focus` (`3/2`), `hit_echo`
(one fixed damage on `hit_dealt`) and `death_backlash` (two damage to the killer on
`defeat_taken`). The reference actors, weapons, passives and starting loadout do not attach
these effects. The inter-floor shop sells `hit_echo` once per run for five coins and installs its instance on the live player at purchase; equipping and every other acquisition path remain unimplemented. Controlled
catalogues exercise the real Simulation integration; normal expedition compatibility does
not depend on identity multipliers or zero-damage triggers.

## Generating a floor and advancing a run

Build a connected room graph first, choosing an entrance and a reachable boss room. Generate room interiors, carve connections, place obstacles, and then flood-fill the final walkability grid from the entry using the same clearance rules as player movement. Check every mandatory room and the boss approach. Reserve entry and required passages when placing spawns. Retry invalid layouts with a deterministic attempt seed, up to 16 attempts, then use a simple connected layout generated from the floor seed. Record seed and attempt count so the generation suite can distinguish successful generation from fallback.

An expedition spans a configured 2 to 5 floors, two by default. The run moves from character selection to an active floor. Clearing the boss of any floor before the last enables advancement; the last floor's boss wins the run. A floor transition builds the next world before replacing the old one and re-creates the player from the retained run state. Defeat or victory ends gameplay for that run. Starting another run creates a fresh run identity. A browser reconnect keeps the current run identity.

## Expedition economy

The run starts with zero coins. Each regular enemy awards two coins when removed after defeat, and each boss awards five. Coins and purchased damage bonuses carry across floors. Each new expedition starts with a fresh balance and build.

The shop window opens on each running floor whose boss has fallen and closes when the player advances; the last floor never shows one because its boss ends the run. Bandage costs four coins and restores up to three health, bounded by the character's starting maximum. Sharpen costs five coins and adds one damage to weapon hits for the rest of the run. The one body armor, `spiked_vest`, costs six coins, auto-equips on purchase and adds its catalogue flat modifier to every weapon hit for the rest of the run. Each offer can be bought once in a window; the armor is once per run because the single body slot is occupied afterwards. The run starts unarmored. The simulation checks availability and balance when consuming a purchase command. Reconnecting restores the current balance, offered shop contents and equipped body item from the server snapshot. Victory and defeat views keep the equipped body item; only the shop contents are empty there.

## Browser boundary and protocol v1

Use JSON messages over one local WebSocket for the single player. Each connection starts with a version handshake and a full snapshot of the current selection, running, or end screen. The engine assigns a fresh connection session and rejects commands from superseded sessions. Encode monotonic IDs as JSON-safe integers within their scope. Treat unknown protocol versions as incompatible and show an explicit status in the UI.

| Message | Required information and behavior |
| --- | --- |
| Client hello / resync | Protocol version on hello. A resync request asks for a full baseline and can be sent whenever the client cannot apply an update. |
| Client command | Session, run ID (null in selection), sequence, kind, and payload. Examples include selecting a character, setting movement direction, switching weapon, and attacking. Validate phase, bounds, and payload server-side. Ignore duplicate sequences. Never replay unacknowledged one-shot actions after reconnect. |
| Server snapshot | Session, run ID, floor ID, tick, revision, last processed command sequence, and complete client-visible state including static floor geometry, entities, loadout, and UI state. Replace the client baseline atomically. |
| Server delta | Same identity, current tick and revision, base revision, last processed sequence, changed run/UI values, complete records for changed entities, and IDs for removals. An omitted field retains its previous value. |

Publish at an initial **20 updates per second** (every third tick) plus a full snapshot on connection, explicit resync, or run/floor transition. The simulation hands immutable published views to transport. If transport falls behind, keep the latest view and send a fresh snapshot; do not build a delta against an unsent revision. The browser applies a delta only when session, run, floor, and base revision match its current baseline. On mismatch, suspend delta application and request one full snapshot.

In the frontend, `main.ts` wires input and UI actions to `connection.ts`. Incoming updates go to `game.ts`, which retains the last two coherent views. On each animation frame, `renderer.ts` samples between them one publication interval behind, clamps interpolation at the newest available position, and projects world coordinates into isometric Canvas coordinates. Reset interpolation on a new baseline, floor change, spawn, or removal. `ui.ts` reads discrete values such as health and equipment directly from the latest view.

## Permanent rewards

Keep permanent unlocks by content ID and permanent upgrade levels by upgrade ID in SQLite. Assign each reward grant a stable key consisting of a unique run identity and a grant ordinal. In one transaction insert the grant key and apply its unlock or upgrade only when the insert is new. A retry of the same grant is harmless. A failed transaction leaves the grant pending, reports the error, and allows a retry; the profile contains either the whole committed grant or its previous state. Active runs are not saved. `engine/src/metaprogression.cpp` implements this ledger.

The expedition enables it with the optional `--profile <path>` host flag, which sets `SimulationConfig::profile_path`. Without a path the engine allocates no run key, grants no reward, and leaves the run deterministic. The host rejects `--profile` with `--scenario fixture`, which has no rewards; at engine level the fixture ignores a configured path. The profile file and its schema are created on first use. An unreadable or unopenable path logs `dcdc profile: cannot read the profile: ...` and play continues with the last successfully read profile, empty on first use.

Selecting a character allocates the next profile-wide `run-<n>` identity from `run_sequence`, so identities stay unique across runs, restarts, and hosts sharing the file. If allocation fails, the run continues. A victory queues its grant and retries allocation before delivery. Once allocated, the same key is retained across commit attempts. Defeating the second boss and reaching victory queues exactly one upgrade grant for `vigor` at ordinal 1. The first-floor boss and a defeat grant nothing.

The victory tick attempts the commit immediately. On failure the engine logs `dcdc profile: cannot record the reward for run <id>: ...`, keeps the victory phase, and retries the pending grant every 60 ticks (about one second at 60 ticks per second) while the process keeps stepping; returning to character selection does not discard it; there is no attempt cap, so only the process lifetime bounds the retries. A pending grant is held in memory, so exiting the process before a successful commit loses it, consistent with active runs not being saved. The profile is re-read at every character selection, so a committed reward applies from the first attack of the next run started after the commit: each `vigor` level adds its catalogue `damage_bonus_per_level` to every weapon hit. Unlocks are stored by the ledger but no expedition content consumes them yet. The profile path and run key stay inside the engine; neither is part of the wire contract.

## Implementation sequence and checks

1. **Headless step.** Implement catalogue loading for one character and one enemy, a tiny floor fixture, composed entities, and fixed-step movement. Drive the engine directly with tick-stamped commands. Verify that a wall blocks movement and replay produces identical positions.
2. **Playable local connection.** Wire native startup and the browser. Move the character from browser input, draw it isometrically, interrupt the socket, and verify recovery from a snapshot. A deliberately stale delta must leave the baseline intact.
3. **Combat slice.** Add one enemy controller, weapon switching, one direct attack, and one passive trigger. Compare world state after every tick with 1, 2, and 4 simulation participants before expanding the content catalogue.
4. **Run lifecycle.** Replace the floor fixture with generation, add boss clearance and transitions, then verify that a permanent reward survives restart and duplicate delivery. Extend the slice to the content and campaign targets in [Design and scope](design.md).

Native checks belong in `engine/tests/`; browser checks belong in `frontend/tests/`. [Verification criteria](verification.md) defines the full acceptance workload, including 10,000 generated floors and the update-time target below 16 ms at approximately 100 entities. The rates and bounds above are implementation defaults. Benchmark them before tuning. The current Windows dependencies and build commands are listed in the root README.
