# DCDC TODO

Reviewed on 2026-11-30 against `main` at `dd02ec2`. The v2 expedition is playable from character selection to victory or defeat across two to five procedural floors. It includes the inter-floor shop, two character abilities, acquired passive items, reconnect to the active host, and optional SQLite progression. The v1 fixed-floor fixture remains available for movement and reconnect regression checks. [Verification](docs/verification.md) records the checks by milestone.

The [vertical prototype plan](docs/vertical-prototype.md) defines the next milestone and its delivery order.

## Reliability

- [x] Verify final-encounter publication and profile restart with a short real-host test, and verify the corresponding browser presentation with a short scripted-peer test. [Focused final-encounter evidence](docs/verification.md#focused-final-encounter-checks-2026-11-30)
- [ ] Keep and record the five-floor browser walkthrough as a smoke check. The reference pilot currently dies before the Ascendant. [Previous runs](docs/verification.md#five-floor-real-browser-acceptance-tactical-comparison-2026-11-30)
- [ ] Stabilize the keyboard-driven real-host expedition routes under load. The walking helpers can act on stale positions when publications arrive late. Recorded failures include floor-two deaths on routes that pass in isolation. Make navigation wait for the relevant authoritative updates and verify that repeated no-retry runs keep the existing gameplay assertions. [Browser route evidence](frontend/README.md#expedition-integration-test)
- [ ] Exercise reconnect and subsequent delta application under load. Drive a repeatable disconnect while moving or purchasing, recover the same authoritative run, and check that stale commands are discarded and later updates apply. Add a deterministic assertion for outbound backlog recovery if the host check still accepts either a rebuilt snapshot or a closed socket. [Host limitations](engine/HOST.md#known-limitations)
- [ ] Decide whether a victory reward must survive host exit while SQLite writes are failing. The host retries in memory while it runs. If delivery across exit is required, persist recovery and verify that a retry grants each reward at most once. [Permanent rewards](docs/architecture.md#permanent-rewards)

## Prototype features

- [x] Add a distinct final encounter and gate victory and profile rewards on its defeat. Native rules are covered. The focused host and browser checks are tracked above.
- [x] Add one seeded loot pickup, visible rarity, an armor alternative and a character-specific equipment rule. Floor one places a seeded `duelist_coat` (rare, `wanderer` only) with a `pickUpLoot` command. Native checks cover the restriction and replacement, and a real-host browser route covers the drop, pickup and visible equipment requirement. [Data](data/README.md), [protocol](docs/protocol-v2.md#server-to-client).
- [x] Add one travelling enemy projectile with deterministic movement, collision and damage. From floor 3 the generated roster places one `slinger` at regular index 2; it fires a fixed-direction bolt after a 30-tick telegraph, then moves one tile per tick for a finite 8-tick lifetime, stops on a wall, and reaches health through the shared effects resolver. A player who leaves the line dodges it. Native checks cover hit, dodge, wall, expiry and floor/new-run reset; a focused browser/wire check decodes a published shot and paints it on Canvas. [Protocol](docs/protocol-v2.md#server-to-client), [verification](docs/verification.md#travelling-projectile-slice-2026-11-30-working-tree).

## Acceptance checks

- [x] Run and record the 10,000-floor generation campaign on the native final-encounter build. All mandatory rooms and boss approaches were reachable. Rerun on the integrated prototype revision. [Prototype verification](docs/verification.md#vertical-prototype-work-in-progress-2026-11-30)
- [ ] Expand the canonical replay check from one 1,000-step arena tape to the design target of 1,000 action sequences. Include generated floors and the new purchase paths, especially an acquired passive carried into the next floor. Compare full state with 1, 2 and 4 participants and record the seeds, catalogue and platform. The Windows/WSL artifact covers the same arena tape with an empty acquired-passive list. [Replay evidence](docs/verification.md#1000-step-replay-one-command-batch-per-step-committed-f6d8347)
- [ ] Extend the effects campaign to exercise playable combinations of character abilities, rolled weapons, armor, acquired passives and triggers. The recorded 1,000 cases compare the reference and production effects paths. Add full-simulation coverage for representative builds and verify that they finish in valid states. [Effects verification](docs/effects-verification.md)
- [ ] Close the browser coverage gaps for the `whetted_edge` roll, the `ember_staff` secondary arc and archer ranged behavior. Use controlled conditions for the relevant hit and retain the native rule checks. The travelling projectile now has a focused browser/wire rendering check; its combat rules remain native-only. [Recorded limits](docs/verification.md#not-certified)
- [ ] Define the representative 100-entity performance scenario and the statistic used for the 16 ms target. Benchmark a current build with active combat and effects, reporting the environment and the 1-, 2- and 4-participant results. [Performance evidence](docs/performance.md)
- [ ] Manually review the current browser build through character selection, the shop, reconnect and the end screens. Check that the weapon, ability and acquired passive displays remain legible during play. The passive milestone records scripted and native-host checks, with manual visual review still open. [Passive item evidence](docs/verification.md#passive-item-slice-focusing_lens-verified-implementation-after-eda41e3)

## Full-game content

Counts come from the shipped [catalogue](data/catalogue.json) and the minimums in [Design and scope](docs/design.md#completion-criteria).

- [ ] Add 3 playable characters to reach 5, with distinct starting builds and abilities.
- [ ] Add 18 regular enemy types to reach 20 and integrate them into procedural floor rosters.
- [ ] Add 4 distinct floor bosses to reach 5 and add the separate final boss. Verify a five-floor browser run through the completed progression and final fight.
- [ ] Add 6 weapons to reach 10 and 49 armor pieces to reach 50. Define how the expanded pool is earned or bought, and verify that offered and equipped items retain their authoritative effects across floors and reconnects.
