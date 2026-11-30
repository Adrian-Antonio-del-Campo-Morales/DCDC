# Protocol v2: the expedition

Owner: the host agent. This contract is the wire between `dcdc_host` and the browser for the
expedition. Its messages live in [`contracts/expedition-v2.json`](../contracts/expedition-v2.json),
its TypeScript types in [`frontend/src/protocol-v2.ts`](../frontend/src/protocol-v2.ts), and the
native view it mirrors is `GameView` in `engine/include/simulation.hpp` (owner: the core agent).
The first-delivery contract of `contracts/first-slice.json` and `docs/parallel-start.md` stays
valid and unchanged: the fixture scenario still speaks it.

## Launch

```sh
build/host-agent/dcdc_host.exe --content data --scenario expedition --seed 1 --port 8765
```

The endpoint is `ws://127.0.0.1:8765/` and only listens on loopback. The client opens it with
the `dcdc` WebSocket subprotocol and announces the wire version in the first message:

```ts
const socket = new WebSocket("ws://127.0.0.1:8765/", "dcdc");
socket.send(JSON.stringify({ type: "hello", version: 2 }));
```

`--scenario fixture` serves the first-slice sandbox and is the only mode that also accepts
`version: 1`; `--scenario expedition` refuses version 1 with `unsupportedVersion` because v1
cannot express the phases, loadout, boss flag or exit. See `engine/HOST.md` for every option.

## Version negotiation

`hello` starts a session. The host answers with one complete snapshot at `revision` 1 and
`ack` 0, and every later publication follows this contract. A hello on a live connection
supersedes the previous session; the run itself is untouched.

## Client to server

| Message | Shape |
| --- | --- |
| hello | `{"type":"hello","version":2}` |
| resync | `{"type":"resync","session":1}` |
| command | `{"type":"command","session":1,"runId":1,"seq":3,"intent":{...}}` |

`seq` starts at one and grows within a session. `runId` is `null` before a run exists and the
run id afterwards; the host compares it with the run it currently holds.

| intent | Shape | Accepted when |
| --- | --- | --- |
| `selectCharacter` | `{"kind":"selectCharacter","definition":"wanderer"}` | the session is in `selection` and that player is currently published in `characters`; an unlock-gated character stays locked until the profile holds its unlock |
| `setMovement` | `{"kind":"setMovement","dx":1,"dy":0}` | one cardinal step or `0,0`; the direction is retained until replaced |
| `attack` | `{"kind":"attack","dx":0,"dy":1}` | exactly one cardinal direction; the engine resolves the target from the active weapon |
| `selectWeapon` | `{"kind":"selectWeapon","slot":1}` | a loadout slot of the player; out-of-range slots are ignored by the engine |
| `buyOffer` | `{"kind":"buyOffer","offer":"bandage"}` | any non-empty offer id; one that is not in `shopOffers`, or that the run cannot afford, is ignored by the engine |
| `useAbility` | `{"kind":"useAbility"}` | the run is still `running`, the character declares an ability and `ticksUntilAbility` is 0; otherwise the intent is consumed with no effect |
| `pickUpLoot` | `{"kind":"pickUpLoot"}` | the run is `running` and the player stands on the published `loot` tile; otherwise, for a character outside the catalogue restriction, or after the drop was collected, the intent is consumed with no effect |
| `returnToSelection` | `{"kind":"returnToSelection"}` | victory or defeat; publish a selection snapshot, allocate a new run ID on the next selection |
| `advanceFloor` | `{"kind":"advanceFloor"}` | the run is still `running` and the floor boss is defeated (`exitAvailable`) |

The host rejects a malformed envelope (missing or non-integer `session`/`seq`, missing `runId`,
unknown intent kind, diagonal or non-unit movement, non-cardinal attack, a negative slot or one
above 31, or a `buyOffer` without a non-empty string `offer`) with `invalidMessage`.
An intent the engine ignores is still consumed and acknowledged: acceptance means "delivered to
the tick", never "had an effect". `useAbility` and `pickUpLoot` are v2-only: a v1 session answers either with
`invalidMessage` and leaves it out of the batch, exactly like `buyOffer`.

## Server to client

### Snapshot

A complete baseline. `contracts/expedition-v2.json` `selection`, `running`, `floorTwo`,
`victory` and `defeat` are examples.

```json
{
  "type": "snapshot", "session": 1, "runId": 1, "floorId": 1, "tick": 4,
  "revision": 2, "ack": 1, "phase": "running",
  "floor": { "rows": ["#####", "#...#", "#.#.#", "#...#", "#####"] },
  "playerId": 1, "characters": ["wanderer"],
  "entities": [
    { "id": 1, "kind": "player", "boss": false, "definition": "wanderer", "x": 1, "y": 1, "hp": 10 },
    { "id": 2, "kind": "enemy", "boss": false, "definition": "sentinel", "x": 3, "y": 1, "hp": 5 },
    { "id": 3, "kind": "enemy", "boss": true, "definition": "warden", "x": 2, "y": 1, "hp": 16 }
  ],
  "weapons": [
    { "slot": 0, "itemId": 1, "definition": "blade", "kind": "melee", "damage": 3, "range": 1, "cooldownTicks": 12, "modifiers": [] },
    { "slot": 1, "itemId": 2, "definition": "wand", "kind": "ranged", "damage": 2, "range": 5, "cooldownTicks": 18, "modifiers": [] }
  ],
  "activeWeaponSlot": 0, "playerHealth": 10, "ticksUntilAttack": 0, "exitAvailable": false,
  "coins": 0, "shopOffers": [], "armor": null, "acquiredPassives": [],
  "ability": { "definition": "sunder", "damage": 2, "radius": 2, "cooldownTicks": 180 },
  "ticksUntilAbility": 0
}
```

A view with a live travelling shot adds the complete `projectiles` array:

```json
"projectiles": [
  { "id": 7, "owner": 4, "x": 8, "y": 3, "dx": -1, "dy": 0, "telegraphTicks": 21, "lifetimeTicks": 8 }
]
```

| Field | Meaning |
| --- | --- |
| `session` | Connection session, positive and increasing; a reconnection opens a new one |
| `runId` | Current run, `null` in `selection`; a floor change keeps it |
| `floorId` | Current floor, `null` in `selection` |
| `tick` | Completed fixed ticks of the simulation |
| `revision` | Publication counter of this session; starts at 1 and grows by one per message |
| `ack` | Highest client `seq` the simulation consumed |
| `phase` | `selection`, `running`, `victory` or `defeat` |
| `floor.rows` | Square-ish tile rows; `#` is solid, actors are published separately |
| `entities` | Live actors with `id`, `kind`, engine-owned `boss`, `definition`, `x`, `y`, `hp` |
| `characters` | Player definitions selectable now, in stable order: every catalogue character without an `unlock` field plus those whose declared unlock the loaded profile holds. Without `--profile` it stays `["wanderer"]`; a profile victory adds `vanguard` after the grant commits. Selecting a definition not listed is a consumed no-op. A change of this list forces a snapshot |
| `weapons` | Loadout slots in slot order; `damage` is the catalogue base, before passive, sharpen or profile bonuses, and `cooldownTicks` is that weapon's cadence, fixed by content. `itemId` is the run-local stable item identity (the starting weapons take items 1 and 2, a bought item takes the next value) and `modifiers` is the item's modifier list, its own catalogue modifiers plus the one rolled at purchase, `[]` for a plain weapon. A bought `ashen_edge` appears here with its rolled `whetted_edge` or `blade_focus`; no client derives the roll or the final damage. The array is authoritative whenever a delta carries it and is replaced wholesale; an omitted `weapons` keeps the baseline. An older v2 baseline without `itemId`/`modifiers` stays readable. A magic weapon publishes `kind` = `ranged` for the geometry it casts along plus the additive optional boolean `magic: true`: an unchanged strict client accepts the record because `kind` is still a known value, and a client that understands the flag renders Magic. The flag is present only when true, so no non-magic record changes shape |
| `activeWeaponSlot` | Selected slot, `-1` without a weapon |
| `playerHealth` | The player's hit points, `0` without a run |
| `ticksUntilAttack` | Ticks left before the next attack with the active weapon, `0` when ready |
| `ability` | The character's active ability `{"definition":"sunder","damage":2,"radius":2,"cooldownTicks":180}`, or `null` for a character without one. `damage` is fixed and never includes weapon, passive, sharpen, profile or armor bonuses; `radius` is Manhattan tiles; the client derives none of these values. A defeat view has no live player, so it publishes `null` and keeps the run's remaining countdown. In a snapshot a missing key means no ability; in a delta an omitted key retains the baseline value and an explicit `null` clears it |
| `ticksUntilAbility` | Ticks left before the ability may be used again, `0` when ready. It starts at `cooldownTicks` when a use resolves, decays once per tick, and resets on a floor transition and a new run. A missing key in an older v2 baseline reads as `0` |
| `exitAvailable` | True once the floor boss is defeated; `advanceFloor` is then accepted while the run is still `running` |
| `coins` | Coins this run has earned: `0` at the start, carried between floors, reset by a new run |
| `shopOffers` | `[{"id":"bandage","price":4}]` the shop sells right now; `[]` outside the shop window, and independent of what the run can afford. The passive offer is `{"id":"focusing_lens","price":6}`; the weapon offers are `{"id":"ashen_edge","price":6}` and `{"id":"ember_staff","price":6}`. When present they close the list in the order `ashen_edge`, `focusing_lens`, `ember_staff`: each weapon offer replaces the weapon in the active slot, `ashen_edge` with one modifier rolled from its catalogue pool and `ember_staff` with no roll, while the passive appends one item and installs its 3/2 modifier once, owned by that item. Each offer disappears from the list once the run has bought it, even if a weapon was later replaced on a later floor |
| `armor` | The equipped body item `{"itemId":3,"definition":"spiked_vest","rarity":"common"}`, or `null` while the run is unarmored. `itemId` is the run-local stable item identity (the starting weapons take items 1 and 2) and `definition` is the catalogue id. `rarity` is the catalogue presentation tier (`common` or `rare`), published with the item; an older v2 baseline may omit it and the client must render no tier rather than guess one. In a snapshot, a missing key (an older v2 baseline) means unarmored; in a delta, an omitted key retains the baseline value and an explicit `null` clears it. Render the published `itemId` and never assume 3 |
| `loot` | The floor's one uncollected drop `{"definition":"duelist_coat","rarity":"rare","characters":["wanderer"],"x":5,"y":2}`, omitted from the snapshot when the floor has no drop. It carries no `itemId`: collecting it allocates the next run-local item ID and publishes `armor` in the same delta. `rarity` is presentation content and `characters` is the catalogue restriction (an empty list means any character); the client states the requirement but never decides it. A snapshot without the key means no drop (an older v2 baseline too); a delta omits it while unchanged and clears it with an explicit `null` on the accepted pickup |
| `acquiredPassives` | The passive items the run acquired, each `{"itemId":3,"definition":"focusing_lens"}`, in acquisition order and always an array. `itemId` is the run-local stable item identity and `definition` is the catalogue id; only acquired items are listed, so a character's innate passives never appear. A snapshot always carries the array (`[]` when empty). In a delta, an omitted key retains the baseline list and an explicit `[]` clears it; a missing key in an older v2 baseline reads as an empty list. Label these as acquired passives and never derive their effects; the engine owns the installed modifiers |
| `projectiles` | Live travelling shots in ascending `id` order, each `{"id":7,"owner":4,"x":8,"y":3,"dx":-1,"dy":0,"telegraphTicks":21,"lifetimeTicks":8}`. `x`/`y` are the engine's authoritative tile, `dx`/`dy` is the fixed cardinal direction chosen at fire time, `telegraphTicks` is the visible wind-up still to spend and `lifetimeTicks` is the finite number of moves left. The array is complete whenever published: a delta carries it when any shot or tile changed, and an explicit `[]` clears the last shot when it lands, hits a wall or expires. A snapshot omits the field while no shot exists; a v1 host and an older v2 baseline never carry it and both read as no shots. Draw the published tile only: the client never integrates motion or decides a hit |

### Delta

A delta carries the actors that changed and only the view fields that changed. `attacked`,
`switched`, `bossDefeated` and `sharpenBought` in the fixture are examples.

```json
{
  "type": "delta", "session": 1, "runId": 1, "floorId": 1, "tick": 7,
  "revision": 3, "ack": 3, "baseRevision": 2,
  "upsert": [{ "id": 3, "kind": "enemy", "boss": true, "definition": "warden", "x": 2, "y": 1, "hp": 11 }],
  "remove": [],
  "view": { "ticksUntilAttack": 12, "coins": 2 }
}
```

* `baseRevision` is the `revision` of the last message the host sent to this session, so it is
  exactly the revision of the client's current baseline. A delta whose `baseRevision` does not
  match the baseline must be discarded and followed by `resync`.
* `upsert` holds complete actor records (never partial), `remove` holds ids that left the view.
  A dead enemy, a boss included, leaves through `remove`.
* `view` is `null` when only actors changed. It carries `weapons`, `activeWeaponSlot`,
  `playerHealth`, `ticksUntilAttack`, `ability`, `ticksUntilAbility`, `exitAvailable`, `coins`,
  `shopOffers`, `armor`, `loot`, `acquiredPassives` and `projectiles`, and only the ones that changed;
  an omitted field keeps its previous value. `ability` only changes with a new player in this slice, but the codec can still clear
  it with an explicit `null`. `armor` changes on an accepted purchase or pickup and is omitted
  while unchanged; the codec can still express an explicit `null` clear if a later path removes
  the item. `loot` appears in the delta that publishes the drop, if the client joined after it,
  and is cleared with an explicit `null` when a pickup removes it. Nothing else travels in `view`:
  a change of `phase`,
  `floor`, `playerId`, `characters` or `entities` forces a snapshot, so a delta never carries
  them, and actors move only through `upsert`/`remove`.
* `session`, `runId` and `floorId` repeat the baseline's; a mismatch means the message belongs
  to another baseline: discard it. In particular **a delta from the previous floor is never
  applied to the new floor**, and the host never emits one (`staleFloorDelta` in the fixture is
  a negative example).

### Error

`{"type":"error","code":"unsupportedVersion"}` and `{"type":"error","code":"invalidMessage"}`.
`unsupportedVersion` is followed by a close. `invalidMessage` never ends the session: the client
may keep sending commands on the same socket.

## Shop and the run economy

Coins belong to the run. A defeated non-boss enemy awards 2 and a defeated boss awards 5, once
per death; a run starts at zero, the balance is carried across a floor transition and a new run
starts it again at zero. A defeat awards nothing. The engine is the only writer of the balance,
and `coins` is published on every snapshot and, for the run that changed it, in a delta view.

The shop window is open on a running floor whose boss is defeated, the same moment
`exitAvailable` turns true. It is empty everywhere else: selection, an uncleared floor, and the
terminal phases all publish `shopOffers: []`. On every floor before the last the window ends with `advanceFloor`.
The last floor never shows a window. On a five-floor expedition with the shipped catalogue,
defeating the fifth Warden swaps it for a new actor with `definition: "warden_ascendant"` and
`boss: true` while the run stays `running`. The player wins by defeating that actor. On shorter
expeditions the last Warden ends the run on the victory tick, so that
snapshot has `exitAvailable: false` with `shopOffers: []`, exactly as the captured victory
example does. The default run has two floors and the host's `--floors` option selects 2 to 5;
the floor count changes nothing on this wire.

The window has seven possible offers. When several are available at once they appear in the order
of this table, so `ember_staff` is always last, `focusing_lens` immediately precedes it and `ashen_edge` comes before the passive.

| Offer id | Price | Effect, decided by the engine | Offered when |
| --- | --- | --- | --- |
| `bandage` | 4 | Heal 3 HP, up to the run's starting maximum | the player is missing HP |
| `sharpen` | 5 | +1 damage to every weapon hit for the rest of the run | always, until bought |
| `hit_echo` | 5 | Deals 1 extra damage to the target of every weapon hit for the rest of the run | always, until bought once in the run |
| `spiked_vest` | 6 | Auto-equips the one body item, whose catalogue flat modifier adds 1 damage to every weapon hit for the rest of the run | always, until the run owns a body item; once per run |
| `ashen_edge` | 6 | Replaces the weapon in the active slot with one modifier rolled once at purchase from the catalogue `roll_pool` (`whetted_edge`, +1 flat, or `blade_focus`, 3/2); the item identity and roll are fixed afterwards and never previewed | while the shop window is open, the catalogue defines `ashen_edge` with a non-empty pool, the run has a live player and the run has not bought it; once per run |
| `focusing_lens` | 6 | Appends one passive item with its own run-local identity and installs the catalogue `blade_focus` modifier (3/2) once, owned by that item, so the next and later weapon hits are multiplied once; there is no passive slot and no replacement | while the shop window is open, the catalogue defines `focusing_lens`, the run has a live player and the run does not already own it; listed between `ashen_edge` and `ember_staff`; once per run |
| `ember_staff` | 6 | Replaces the weapon in the active slot with the magic staff (kind `magic`, damage 3, range 4, 24-tick cadence, no roll): its definition's own modifiers are installed and nothing is rolled, so the published record adds `magic: true` beside `kind: "ranged"` | while the shop window is open, the catalogue defines `ember_staff`, the run has a live player and the run has not bought it; listed last; once per run |

Each offer can be bought once per shop window, and a bought offer leaves `shopOffers`. `hit_echo`, `spiked_vest`, `ashen_edge`, `focusing_lens` and `ember_staff` are the run-long exceptions: each is bought once per run, so later windows do not list it. The armor offer disappears because the single body slot is occupied, and `armor` then reports the equipped item on every snapshot and, on the purchase, in the delta view. Each weapon offer disappears because one run-scoped purchased-weapon ledger records the purchase and is never cleared by a floor transition: a weapon replaced on a later floor is not offered again, and no purchase rerolls. The purchase publishes the complete `weapons` array with the new item and, for `ashen_edge`, its roll. The run starts unarmored; the starting loadout carries no body item. `focusing_lens` costs six coins and is the one passive offer: it appends a passive item with a run-local identity, installs its catalogue modifier (the existing `blade_focus` 3/2) once on the player, and never reappears because the owned definition hides the offer; there is no passive slot and no replacement, and the list travels in every snapshot and in a delta when it changes. Victory and defeat snapshots still report the equipped item, exactly like a running floor; only `shopOffers` is empty in a terminal phase. A new run restarts the run-local item allocator, so its weapons take items 1 and 2 again. Floor one's seeded drop is not a shop offer and never appears in `shopOffers`; collecting it replaces `armor` and allocates the next item ID, exactly like a purchase.
`shopOffers` lists what is available, not what is affordable: a client may disable a button it
cannot pay for from the published balance, but availability and price come from the engine and
the client never prices an offer itself. A `buyOffer` for an unknown id, for an id outside the
window, or for one the run cannot afford does nothing: the command is still consumed and
acknowledged, exactly like any other engine-side no-op, and the next publication carries the
unchanged balance. Nothing is spent optimistically.

Protocol v1 has no economy, no equipment metadata and no abilities. Its snapshots and deltas
carry neither the economy fields, `armor`, `loot`, `acquiredPassives`, `projectiles`, `ability` nor
`ticksUntilAbility`, and a `buyOffer`, `useAbility` or `pickUpLoot` on a v1 session is answered
with `invalidMessage` and left out of the batch, so the v1 contract is unchanged in both
directions. A client reading an older v2 entry that lacks `coins`, `shopOffers` or `armor` must
treat them as absent rather than guess a balance or an equipped item; a missing `armor` in a
snapshot means unarmored, while an omitted `armor` in a delta keeps the baseline item.

## Publication rules

1. The simulation runs at 60 fixed ticks per second and publishes every third completed tick.
2. A snapshot replaces a delta when the message cannot be incremental: hello, resync, a new
   session, a phase change (`running` to `victory`/`defeat`), a new run, a new floor, a new
   player, a change of `characters`, or a change of the floor rows.
3. **A floor transition always produces a snapshot** even though `runId` and `session` stay the
   same: geometry, ids and the exit state all change at once.
   `contracts/expedition-v2.json` `floorTwo` shows the shape: `runId` 1, `floorId` 2, ids
   continuing from the previous floor, health and loadout retained.
4. `revision` advances only when the message was accepted into that connection's ordered
   outbound queue. A message the transport refused is retried as a snapshot.
5. Deltas are diffed against the last delivered baseline, never against the latest tick alone.

## Session lifecycle

* **Reconnection.** A hello supersedes the live session: the run, floor, phase, health, loadout,
  boss and enemy state are all preserved, because the simulation never restarts. The new
  session starts at `revision` 1, `ack` 0 with a full snapshot. The held movement direction is
  cleared and the superseded session's queued commands are dropped, so nothing is replayed into
  the new session.
* **Late close.** A closing socket only releases the session it owns. The close of a superseded
  socket never touches its successor, its input or its run.
* **Recoverable faults.** Malformed JSON, an unknown message type, a duplicate `seq`, an old
  `seq`, a foreign `session` and a `runId` that no longer matches are all ignored or answered
  with `invalidMessage` while the session stays usable. `resync` answers from the last committed
  tick with a fresh snapshot at the next revision.
* **Slow client.** The host queues at most 128 publications per connection. Past that it drops
  the backlog and rebuilds the session from a snapshot, so a client that stops reading can
  neither stall the fixed-step clock nor wedge the session; the run itself keeps advancing and
  a later reconnection sees the true state.

## Provenance

`engine/tests/host_tests.cpp` checks the codec message by message against this fixture, then
replays the session lifecycle, the floor-change snapshot rule and the delta baseline rule over
loopback with an injected expedition double. The real engine is driven through the same wire
from selection to victory: combat, the loadout switch, a reconnection, the generated boss kill
and the exit, which lands as the floor-two snapshot described above, and then the second boss,
whose death is the victory snapshot.

`floorTwo`, `victory` and `defeat` are captured verbatim from `dcdc_host.exe` driving the real
engine: the floor change and the victory come from one expedition (seed 2, ticks 185 and 329)
and the defeat from another run that reached floor 2 and died there (seed 8, tick 277). The
codec checks rebuild those three views and compare them field by field. The economy fields are
part of those views: their coin balances were observed in a capture replay, while a wall-clock
replay varies by defeated enemies, so only the codec checks pin the balances and offers to
these entries.

The entries are replayed and checked against the real engine by
`node engine/tools/capture-expedition.mjs` (see `engine/HOST.md`); the replay compares the
engine-owned structure, because ticks, revisions and actor positions differ on every live run.

The browser reads these same declarations — `frontend/src/protocol-v2.ts` is the single copy of
the shapes and `frontend/src/game.ts` imports and re-exports it — so a fixture change reaches the
client through one file. `engine/HOST.md` reports which routes were completed against the real
engine and which against the injected double.
