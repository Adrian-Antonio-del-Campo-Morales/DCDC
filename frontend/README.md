# Browser client

TypeScript client for DCDC. It plays the expedition (selection, exploration,
combat, weapon switching, coins, the inter-floor shop, the floor boss, the exit, victory and
defeat) over protocol v2. It uses the v1 first-slice contract with the native host's fixed-floor
fixture.

The canvas draws only what the server publishes. The keyboard never moves the player locally:
it sends intents and every position, health value, death and weapon change arrives in a
published view. See [docs/parallel-start.md](../docs/parallel-start.md) for the shared
contract and [docs/protocol-v2.md](../docs/protocol-v2.md) for the v2 semantics.

## Play

Two terminals, both from `frontend/`:

```sh
npm ci
npm run host:demo   # stand-in host on ws://127.0.0.1:8765/
npm run dev         # client on http://127.0.0.1:5173/
```

Open <http://127.0.0.1:5173/>, pick `Wanderer` and play. `host:demo` is a scripted stand-in
(`tests/dev-host.ts` over `tests/host-sim.ts`), not the engine: it exists so the expedition is
playable in a browser without building the native host. Point the page elsewhere with
`?ws=ws://127.0.0.1:9000/`.

## Controls

| Key | Action |
| --- | --- |
| `W A S D` or arrows | Move one tile in that direction. |
| `Space` or `J` | Attack in the direction the player last moved (the facing direction). |
| `1` / `2` | Select the weapon in that slot; `Q` cycles through the loadout. |
| `E` | Use the active ability. The server publishes whether one exists and whether it is ready. |
| `G` | Pick up the floor's drop while standing on it. The engine still decides reach, the character restriction and duplicates. |
| `Enter` or `F` | Use the exit, which turns from `SEALED` to `EXIT` once the floor is cleared. |
| Click, or focus an offer with `Tab` and press `Enter`/`Space` | Buy a shop offer once the floor boss has opened the shop. |
| `Play again` | After victory or defeat, return to character selection for a fresh run. |

The HUD repeats the movement, attack, weapon, ability and exit keys, so the page is playable
without this file. It shows phase, session, run, floor and tick, the player and tile, health with
a bar, the loadout with the active slot highlighted, the equipped body armor, attack readiness,
exit state, boss health and the threat count. Under the active weapon it names the published item
identity and the rolled modifier, such as `Item 3` and `Blade focus (×3/2 damage)`; when the host
omits those fields, both stay blank instead of being guessed. The ability block names the published ability with
its damage and radius and shows `Ready`, the published cooldown, `Unavailable` outside a run or
`Disconnected`; its button is disabled whenever the server would not accept a use.

The shop block shows the run's coins and, when the floor boss has fallen, one button per offer with its name, price and effect. An offer the run cannot afford is disabled rather than hidden,
so the list never disagrees with the engine about what is available. The body armor is one such
offer: buying `spiked_vest` for 6 coins installs it as the run's single body item, withdraws the
offer for the rest of the run, and the engine adds its one damage through its existing modifier
path. The HUD's `Body armor` row reads the published item, so it shows `None` until the engine
reports the purchase.

Floor one also publishes one seeded drop, `duelist_coat`, separate from the shop. The `Loot`
block names it, its published `rarity` and the catalogue's character requirement, and its button
or `G` sends `pickUpLoot` only while the player stands on the tile; the engine decides the rest.
An accepted pickup equips the item, allocates its identity and replaces the body slot, and the
drop leaves the panel. The `Body armor` row also shows the tier supplied with the equipped item.

The weapon offer `ashen_edge` costs 6 coins and replaces the weapon in the active slot with one
rolled modifier. The shop says only that the modifier is randomly one of two; the roll happens
inside the accepted purchase, so no preview exists and the HUD shows the result only once the
engine publishes it. The other slot keeps its weapon and the existing `1`/`2`/`Q` controls still
switch between the two.

The magic offer `ember_staff` also costs 6 coins and replaces the active slot without a roll. Its
entry keeps the ordinary `ranged` kind and adds the engine's `magic` flag, so the loadout row
reads `Ember staff — magic, 3 dmg, range 4` while the blade still reads `melee`; the shop states
that the bolt also arcs to a second nearby enemy and never previews a hit.

The passive offer `focusing_lens` costs 6 coins and appends one item to the run instead of
touching a weapon slot. The `Passives` block lists only the acquired items the engine publishes,
never the character's innate passives, and each row carries the published run-local identity,
such as `Focusing lens · Item 3`. The shop states the catalogue's ×3/2 weapon damage and the
published price, and it names no price or bonus of its own.

Movement is intent based and cardinal: holding a key keeps the same direction and repeats
until it is released, and releasing a key, blurring the window or hiding the tab sends
`setMovement(0, 0)` so nothing keeps moving in the background.

## Commands

Run from `frontend/`:

| Command | Purpose |
| --- | --- |
| `npm ci` | Install the toolchain and test dependencies. |
| `npm run dev` | Serve the client on <http://127.0.0.1:5173>. |
| `npm run host:demo` | Scripted stand-in host on `ws://127.0.0.1:8765/` for playing in a browser. |
| `npm run host:native` | Runs the DCDC campaign using the engine host from `build/host-agent/`, with the MSYS2 runtime on `PATH`. Arguments after `--` go to `dcdc_host`. |
| `npm run typecheck` | TypeScript in strict mode, no emit. |
| `npm run build` | Type-check, then produce the static bundle in `dist/`. |
| `npm test` | Playwright suite; starts a Vite dev server and a scripted WebSocket peer. |
| `npm run test:native` | Playwright route against the real host socket. Skips with a message when no host is listening. |
| `npm run test:expedition` | Playwright route that starts the real host itself, plays both floors, and covers the shop and a profile victory across a restart. |
| `npm run test:browsers` | Download the Chromium build Playwright uses. |

## Layout

| File | Responsibility |
| --- | --- |
| `src/protocol-v2.ts` | Shared v2 wire contract and the delta merge rule (`Snapshot`, `Delta`, `GameView`, intents). Owned with the fixtures, not by this client. |
| `src/game.ts` | Re-exports the shared v2 shapes for the browser, adds the strict decoder for untrusted payloads, `GameClientState` (two coherent views, one resync per mismatch), the merge entry point and the view helpers (`playerOf`, `bossOf`, `activeWeaponOf`, `labelFor`). |
| `src/connection.ts` | One session-bound socket: versioned `hello`, sequenced commands, one resync, reconnect with 500 ms backoff up to 4 s. The payload decoder is injected, so this module never learns the game shapes. |
| `src/input.ts` | Maps key transitions to intents (movement, attack with the facing direction, weapon slot, ability use, exit) and releases held movement on key-up, blur and tab hide. |
| `src/renderer.ts` | 2:1 isometric projection, a camera that follows the player and clamps to the floor, tile culling, procedural floor and walls, depth-sorted actors with a tie-breaker, boss crown and nameplate, health badges, and the `SEALED`/`EXIT` gate. |
| `src/ui.ts` | HUD (including the active weapon's published identity and rolled modifier), ability block, coin and shop block, control legend and the selection/victory/defeat screens. Rebuilds only the parts that changed, so repeated updates do not accumulate handlers or drop a focused buy button. |
| `src/main.ts` | Wires socket, state, input, HUD and animation frame; falls back to protocol v1 once when a pre-v2 host rejects the handshake. |
| `tests/page.ts` | Shared harness for the browser specs: the `data-role` HUD locator, the `peer` fixture that starts and closes one scripted peer per test, the `openGame`/`selectWanderer` steps and the `snapshotOf`/`deltaOf` decoders. It holds no assertions. |

## Contract notes

- Messages are processed by identity and revision: a delta applies only when `session`,
  `runId`, `floorId` and `baseRevision` match the baseline and `revision` is newer. Anything
  else produces exactly one `resync` request and deltas are ignored until the snapshot arrives.
- A floor change, a phase change and a new run always arrive as full snapshots, so the
  renderer replaces the geometry and drops the interpolation history instead of blending
  actors across floors.
- The availability of actions comes from the server. `ticksUntilAttack > 0` shows a cooldown,
  a missing weapon disables attacking, and the exit legend only invites `Enter` once
  `exitAvailable` is true.
- Each weapon entry is authoritative too: `itemId` is the run-local stable item identity (the
  starting weapons take 1 and 2) and `modifiers` are the rolled modifier IDs in instance order,
  possibly empty. `magic` is an optional boolean that marks a magic weapon without widening the
  closed `melee`/`ranged` kind, so an unchanged strict client still decodes the entry; an entry
  that omits it is an ordinary weapon. An omitted `weapons` key retains the baseline array; a published `weapons` array
  is the complete loadout and replaces the baseline wholesale, so one slot's replacement travels
  with the other slot rather than being merged weapon by weapon. `damage` stays the catalogue base
  because the engine owns the final number, and the HUD never recomputes the roll.
- Acquired passives are server-driven as well. `acquiredPassives` is `[{ itemId, definition }]`
  in acquisition order; innate character passives are never listed. A v1 host and an older v2
  snapshot omit the key and read as an empty list, so nothing is invented. A delta omits the key
  when the whole array did not change and retains the baseline; a published array is the complete
  list, so an empty array clears the HUD. The block is hidden when the host publishes no v2
  loadout or economy at all.
- The body armor is server-driven too. `armor` is `{ itemId, definition, rarity? }` or null, where
  `itemId` is the engine's run-local item identity; the HUD shows the published definition rather
  than assuming an equip. A v1 host and an older v2 snapshot/delta omit the field and read as
  unarmored, a delta that omits it retains the equipped item, and an explicit null alone clears
  it (this slice has no unequip, so the engine only publishes null before a purchase). The
  optional `rarity` is the catalogue tier and is left blank when an older payload omits it.
- The floor drop is server-driven as well. `loot` is
  `{ definition, rarity, characters, x, y }` or absent, and carries no item identity. The panel
  states the requirement and enables its request only from the published tile; `pickUpLoot`
  installs the item and clears the drop through the same authoritative delta path. A snapshot
  without the key and a delta that omits it both mean the same drop remains (or none exists),
  while an explicit null clears it.
- The active ability is published state too. `ability` is
  `{ definition, damage, radius, cooldownTicks }` or null, and `ticksUntilAbility` is the
  server's remaining cooldown. A v1 host and an older v2 baseline omit both and read as no
  ability with a ready cooldown; a delta that omits `ability` retains the definition, and only
  an explicit null clears it. `E` and the HUD button send `useAbility` with no payload, and only
  while the published view says the ability is ready, so the page never predicts a hit, a target
  or a cooldown.
- The economy is server-driven as well. `coins` and `shopOffers` are optional on input, so a
  v1 view hides the shop block instead of showing a zero balance. An offer button is enabled
  from the published balance only while the offer is still in `shopOffers`, and a click sends
  `buyOffer` with that id; the engine keeps the price, the effect and the decision to sell, so
  the page never spends optimistically. An offer the run cannot afford stays visible but
  disabled, never removed, while the engine still lists it. Offer nodes are keyed by id and price and replaced only when that key changes, so
  a delta that merely moves the balance leaves a focused button focused, and the same
  code plus the delegated click handler keep working across a reconnect.
- **Known contract gap:** `GameView` carries `exitAvailable` but no exit coordinates. The
  native engine allows advancement from any tile after the first boss falls. The HUD shows availability. The scripted demo can also draw an exit glyph.

- A v1 host still decodes: the v2 decoder treats missing `weapons`, `playerHealth`,
  `ticksUntilAttack` and `exitAvailable` as absent, so such a view has no loadout, a sealed
  exit and only the `selection`/`running` phases. Combat controls stay inert because the
  server never advertises a weapon.
- One decoder and one client state serve both versions. The v1 sandbox is decoded by the same
  tolerant v2 decoder and merged by the same revision rules, so there is no second copy of the
  contract to keep in step.

## Tests

`npm test` runs Chromium against `tests/test-peer.ts`, a scripted WebSocket host over
`tests/host-sim.ts`. It is a test double, not the real host: it publishes one delta per
accepted intent instead of the native tick cadence, and it lets a test push an exact delta,
hurt the player or drop the socket.

Both browser specs import `tests/page.ts`, the shared harness: the `hud` locator for a
`data-role` field, the `peer` fixture that starts one scripted peer per test and closes it
afterwards, the `openGame` and `selectWanderer` opening steps, and the `snapshotOf`/`deltaOf`
decoders that run a payload through `decodeGameMessage` and unwrap it for the assertions.
Because the peer is a fixture, the unit checks that need no socket never start one.

`tests/game.spec.ts` keeps the first-slice checks: message validation, one resync on a
mismatch, the isometric projection, character selection and floor drawing, movement that only
follows published positions, stale-delta recovery, held-key release on blur, and reconnection
that keeps the run and discards old input. It also carries the focused travelling-projectile
wire check: a v2 snapshot publishes one shot and the Canvas paints its engine-owned tile. The two unit checks replay the frozen v1 messages of
`contracts/first-slice.json` through the decoder and client state the page actually runs, which
is also the path the v1 fallback takes.

`tests/expedition.spec.ts` adds the expedition checks:

- Weapon switching and killing the sentinel with two melee hits; the enemy colour disappears
  from the canvas.
- The exit stays `Sealed` until the floor is cleared, then opens; walking into it and pressing
  `Enter` reaches floor 2, and clearing the boss wins the expedition.
- The defeat screen appears when the engine publishes `defeat`.
- Reconnection in the middle of combat keeps health and the active weapon, and a key held
  across the cut is dropped instead of replayed into the new session.
- The shop block stays hidden without economy fields (v1), shows the published coins and
  offers, keeps an unaffordable offer visible but disabled, and buys a focused offer with
  `Space` without attacking or taking the exit behind it.
- The body armor offer shows the published price and effect, is bought with `Space` from the
  existing generic keyboard flow, and its HUD row survives a delta that omits `armor`, an
  explicit-null clear and a reconnect on the same run.
- The seeded drop route reads `loot` from the wire, walks to its tile, presses `G` and checks
  the authoritative `duelist_coat` item, its `rare` tier, the character requirement shown before
  the pickup and the cleared drop afterwards.
- The passive offer: `Focusing lens` is listed and described before its purchase, a focused
  offer sends one `buyOffer`, and the authoritative delta supplies the acquired item with the
  engine's identity while the offer is withdrawn and the balance drops. The HUD row, the
  omitted-delta retention, the floor carry, the reconnect on the same run and item, an explicit
  `[]` clear, a legacy snapshot without the key and the new run's empty list are all asserted.
- (unit) `acquiredPassives` decodes from a snapshot, a missing key reads as `[]`, an omitted
  delta retains the list, a published `[]` clears it, and malformed entries are rejected.
- The weapon offer: the shop lists `Ashen edge` for 6 coins and states its modifier is randomly
  one of two without naming either; a focused offer sends one `buyOffer` through the existing
  command, and the authoritative view then supplies item 3 with the locked `blade_focus` roll.
  Only the active slot is replaced, the other slot keeps its weapon and identity, the roll and
  identity survive a reconnect, and a new run restores the starting loadout and re-offers the
  weapon. An older v2 entry without `itemId`/`modifiers` shows neither, and the next
  authoritative array supplies both again.
- The magic weapon: the shop lists `Ember staff` for 6 coins with its chain description, the
  purchase sends one `buyOffer`, and the authoritative view supplies `kind: "ranged"` with
  `magic: true`, item 3, no roll and the other slot untouched; the loadout says `magic` for that
  weapon only, the label survives a reconnect, and a new run drops it with the starting loadout.
- (unit) The optional `magic` flag decodes, stays absent on an entry that omits it, travels in a
  wholesale `weapons` array, and the closed `melee`/`ranged` kind still rejects `"magic"`.
- The published ability: the HUD names `Sunder` with its damage and radius, `E` sends one
  `useAbility`, the scripted 2 damage and 180-tick cooldown replace the local view, a request
  during the cooldown sends nothing, and a reconnect restores the ability with its remaining
  cooldown on the same run.
- The ability's absence: a delta that omits `ability` keeps the definition, an explicit null and
  a legacy snapshot clear it, and a selection or terminal phase disables the button.
- (unit) A floor change replaces the geometry, keeps one view, and rejects a delta from the
  previous floor.
- (unit) The shared fixtures in `contracts/expedition-v2.json` decode, merge in order
  (`running` → `attacked` → `switched` → `bossDefeated` → `sharpenBought`), keep `coins` and
  `shopOffers` including the fields the purchase delta omits, reject the stale floor delta and
  satisfy the client-message types, `buyOffer` included.
- (unit) Malformed payloads (unknown phase, weapon kind or damage, negative health, ragged
  floor, unknown actor kind, non-JSON) are rejected before they reach the client.
- (unit) `ability` and `ticksUntilAbility` decode from a snapshot, survive a delta that omits
  them, clear only on an explicit null, reject a malformed definition, and the `useAbility`
  intent stays payload-free.
- (unit) A weapon's `itemId` and `modifiers` decode, an omitted `weapons` key retains the array,
  a published array replaces it wholesale, a legacy entry without both keys reads as unknown
  identity and unknown roll, and malformed identities or modifier lists are rejected.

## Native-host route (`npm run test:native`)

`tests/native.spec.ts` runs the same browser against the real host socket at
`ws://127.0.0.1:8765/` (override with `DCDC_HOST_URL`) and reads only what the engine
publishes. It never starts a peer, so nothing is scripted or assumed about positions beyond
the frozen fixture floor.

Start the engine in one terminal with `npm run host:native -- --scenario fixture`, which runs
`build/host-agent/dcdc_host.exe` from the repository root with `C:/msys64/mingw64/bin` on
`PATH`, so `libwebsockets.dll` resolves:

```sh
npm run host:native -- --scenario fixture             # fixture floor, seed 1, port 8765
npm run host:native -- --scenario expedition --seed 8
```

With `--scenario fixture` it starts the floor this route expects. Then run `npm run test:native`
in another terminal. The route selects a character and plays, so the host keeps that run: stop
it with `Ctrl+C` and start it again before every rerun, or the route fails at the selection
precondition.

Preconditions: the host is running, and it is in the selection phase. The scripted
`npm run host:demo` binds the same URL and keeps its run, so stop it before this route:
otherwise it answers and the route fails at the selection precondition instead of skipping.

What it does:

1. Selects `wanderer`, then checks run 1, floor 1 and the player at (1, 1) from the published
   view.
2. Holds right and waits for the HUD tile to become (2, 1), then asserts the published tick
   advanced first: the client cannot move itself, so the step came from the engine.
3. Keeps right held against the sentinel at (3, 1) and waits for **12 published ticks** (two
   movement attempts at the real six-tick cadence) before confirming the tile is still
   (2, 1). Checks are synchronised with published ticks, not wall-clock sleeps.
4. Walks to the corridor at (1, 3), where two free tiles lie to the right, and holds right
   there while closing the live socket from inside the page. The socket is tracked by a test
   `addInitScript` wrapper, so the client needs no test hook.
5. Waits for a new session, checks the run is still 1, and takes the recovery position from
   the snapshot itself, because the tick at which the cut lands can vary. The player may have
   one legitimate step in flight; a direction that survived the drop would have run the
   two-tile corridor to its end during the reconnect delay, so recovery must stay within one
   tile of the pre-cut position.
6. Watches the tile for two more movement opportunities without sending input, and fails as
   soon as the player moves.
7. Releases the held key, presses a fresh direction, and requires exactly one step in
   response.

Without a listening host the suite prints the URL it tried and reports one skipped test, so a
missing binary is obvious instead of a 30-second timeout.

## Expedition integration test

Run `npm run test:expedition` after building the native host. It launches its own processes and
covers ten routes (the recorded runs use retries 0): both generated floors played with keyboard input to
victory, a return to selection and a second run; coins earned from defeats, the floor-one shop,
a sharpen purchase, and the extra point of damage on the next weapon hit; the floor-one hit echo
carried to floor two; five configured floors with `--profile` and the real shop to a victory that
strengthens the next run, with the first publication of every floor sampled for its published
roster (sentinel only on floors 1-2, an archer on floors 3-5); the body armor purchased, carried and reset; the character's `sunder`
ability at its published 2 damage against a blade control, its cooldown blocking further
requests, the countdown surviving a reconnect, and the floor change and new run clearing it;
and a `--profile` victory that unlocks `vanguard` and
survives a host restart, where the next run selects vanguard at 14 HP with a single blade, no
passive, a 4-damage blade hit, and a 5-damage `cleave` with a published cooldown; and the rolled weapon `ashen_edge`, where a 5-damage blade
control is followed by the 6-coin purchase, the engine's own `itemId` and one pool modifier in
the active slot while the wand keeps item 2, a reconnect and floor change that keep the item and
roll, one floor-two hit of 7 (`whetted_edge`) or 9 (`blade_focus`) with no other bonus bought,
and a new run whose items 1 and 2 start unrolled; and the magic weapon `ember_staff`, where a
4-damage wand bolt on a full-health sentinel is the control, the 6-coin purchase replaces the
active slot while the blade keeps item 1 and no modifier is rolled, the wire keeps `ranged` and
adds `magic: true` with the engine's item id, the HUD says `magic` for that row only, a reconnect
and the floor change keep the item with the offer withdrawn, and one floor-two boss bolt removes
exactly 5 with the ability never used, after which the route accepts either terminal phase and
`Play again` resets to items 1 and 2 without the flag; and the passive `focusing_lens`, where a
5-damage blade control is followed by the 6-coin purchase from earned coins, the withdrawn offer,
the engine's run-local item identity and the HUD `Focusing lens · Item n`, a reconnect that keeps
the same run, floor, balance and item, the floor change that carries it, one floor-two boss hit
of exactly 7 (floor((3 + 2) × 3/2)) with no other bonus bought, and a new run whose acquired list
is empty. The default seed is 2
(`DCDC_EXPEDITION_SEED` overrides it). Set `DCDC_HOST_EXE` to the absolute binary path when building outside `build/host-agent/`. The fixed-floor route above
uses a separately running host. Run `npm run test:browsers` once to provision Chromium.

The walk presses keys on a wall clock, so machine latency bounds it. Measured against the frozen
base-1c65f95 catalogue and the base host, one quiet run passed all six routes in 52.4 s with
retries 0; delaying every published view by 120 ms made the walk pace y 24->26 at x=16 for
eleven steps, enter floor two at 4 HP and die with the boss at 1 HP. Holding the route plan
until the player steps produced the same path and the same arrival HP, so the failure is the
stale view, not the planner; a loaded machine can lose a route that passes quiet. The ability
route accepts either terminal phase on its last leg, because its control hit and reconnect spend
health the reference walk does not, and every ability assertion runs before that leg. In the one
full seven-route attempt on this machine, route 1 and the ability route both died on floor two
(boss at 1 and 6 HP); the ability route then passed alone in 6.3 s. The rolled weapon route adds
its own control hit and one enemy fight to the floor-one bill, so it accepts either terminal
phase before `Play again`. In the one full eight-route attempt against
`build/weapon-core/dcdc_host.exe` (sha256 `728d5361…`), all eight passed in 1.1 m with retries 0;
the weapon route observed a 5-damage blade control and a 9-damage `blade_focus` hit. That is one
attempt, and the `whetted_edge` branch was not the roll of that seeded run; see
[verification](../docs/verification.md) for the limits. The magic pass then ran all nine routes
once against `build/magic-core/dcdc_host.exe` (sha256 `87f795a8…`): 9/9 in 1.2 m with retries 0,
where the ninth route measured a 4-damage wand control and a 5-damage staff bolt on the floor-two
boss before losing that floor, which the route accepts. Two earlier attempts on this route set failed first: the initial nine-route run passed eight and measured nothing on the magic route because the boss died before the adjacent-only strike, and the isolated retry lost the slot-1 selection because the shared `equip` helper pressed a fixed number of times. Both were driver assumptions, not engine behaviour; `equip` now waits for the published active slot and the walk gained optional slot/measure-slot/target arguments whose defaults keep the eight earlier routes unchanged. The isolated retry then passed 1/1 in 9.8 s and the full set 9/9 in 1.2 m, both retries 0.

The ranged-enemy pass reran the same eight routes against the fresh
`build/ranged-host/dcdc_host.exe` (sha256 `93557bae…`): 8/8 passed in 1.1 m with retries 0, and
the five-floor route additionally read the published roster from each floor's first publication:
`sentinel` only on floors 1 and 2, and at least one `archer` on floors 3, 4 and 5. That is
roster presence through the existing `definition` field; the archer's line of sight, range and
cadence are the native suite's evidence, not a browser measurement.
