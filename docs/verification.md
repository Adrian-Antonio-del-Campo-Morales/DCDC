# Verification criteria

These criteria describe how the game will be evaluated once it is implemented.

| Area | Acceptance criterion |
| --- | --- |
| Procedural generation | Generate 10,000 floors. On each floor, verify that the player can reach every mandatory room and the boss from the entrance. |
| Determinism | Replay 1,000 action sequences. Each replay must reproduce the same simulation state when given the same initial conditions and seed. |
| Concurrency | Run the same simulation with 1, 2, and 4 threads under otherwise identical conditions. The results must be equivalent. |
| Synergies | Evaluate 1,000 combinations of items and abilities. Each must finish resolving and leave the game in a valid state. |
| Performance | Target a simulation update time below 16 ms with approximately 100 entities. The benchmark scenario and summary statistic are still to be decided. |
| Synchronization | Interrupt and restore the connection during a run. The client must recover the engine state and correctly apply subsequent updates. |
| Permanent progression | Earn a permanent upgrade and finish the run. Restart the game and verify that the upgrade is available in the next run. |
| Full run | Play through the browser flow in [Design and scope](design.md), from character selection to the final boss. |

## Current evidence (2026-11-29)

The criteria above remain the targets for the full game. This section records what the slice
actually implements and which checks were executed against the frozen code tree at HEAD
`c02b163`, committed unchanged as `79fb366` after the checks ran, so a green check here is not
mistaken for a completed criterion. Detailed runs and limits live in
[effects verification](effects-verification.md), [tick performance](performance.md),
[engine notes](../engine/CORE.md) and the [browser notes](../frontend/README.md).

| Check | Command | Result |
| --- | --- | --- |
| Focused native engine suite | `build/echo-shop/dcdc_engine_tests.exe --skip-generation-campaign "$(pwd)/data"` | exit 0, "all checks passed"; the 10,000-floor campaign was skipped by flag, not run |
| Native CTest suites | `ctest --test-dir build/echo-shop --output-on-failure -E '^dcdc_engine_tests$'` | 8/8 passed in 34.34 s: metaprogression, effects hand, effects campaign, effects integration, host, host engine, expedition, capture |
| Frontend regressions | `npm --prefix frontend test` | 17/17 passed in 7.2 s, one worker, no retries: `expedition.spec.ts` 9, `game.spec.ts` 8 |
| Real browser routes | `DCDC_EXPEDITION_PORT=8791 DCDC_HOST_EXE=<repo>/build/echo-shop/dcdc_host.exe npm --prefix frontend run test:expedition -- --retries 0` | 5/5 passed in 43.6 s |
| Frontend production build | `npm --prefix frontend run build` | exit 0, `tsc --noEmit` clean, Vite 7.3.8, 11 modules |

The five browser routes are the default two floors to victory, the floor-one sharpen purchase,
the floor-one hit echo carried to floor two, a `--profile` victory surviving a host restart as a
stronger next run, and five configured floors with `--profile` to a victory that strengthens the
next run. The echo route also drops the socket, reconnects on the same run and floor, and
confirms the spent balance and the missing offer, so the reconnect criterion has browser
coverage in addition to the native tests.

The effects figures come from the focused rerun recorded in
[effects verification](effects-verification.md): 1,000 generated cases, all 1,000 compared
against an independent reference and all 1,000 executed through the production adapter, 0 failed,
8,047 operations, with the hand and integration entries green beside the campaign in
the same 8/8 set above.

### Armor slice (uncommitted working tree)

One body piece, `spiked_vest`, is implemented and unstaged on top of HEAD `22fbb87`. No commit
has been made, so none of it is covered by the committed evidence above. These results are as
reported by the core, UI and browser owners in `.git/armor-native-report.txt`,
`.git/armor-ui-ready.txt` and `.git/armor-browser-report.txt`; they were not re-run for this
documentation pass.

| Check | Command | Reported result |
| --- | --- | --- |
| Core suite | `build/armor-core/dcdc_engine_tests.exe --skip-generation-campaign "$(pwd)/data"` | exit 0, all checks passed; the campaign was skipped by flag |
| Host codec and injected double | `build/armor-core/dcdc_host_tests.exe` | exit 0 |
| Host v1 against the real engine | `build/armor-core/dcdc_host_tests.exe --engine "$(pwd)/data"` | exit 0 |
| Host expedition against the real engine | `build/armor-core/dcdc_host_tests.exe --engine-expedition "$(pwd)/data"` | exit 0 |
| Frontend unit and scripted browser tests | `npm --prefix frontend test` | 19/19 passed, one worker, retries 0 |
| Frontend production build | `npm --prefix frontend run build` | exit 0, `tsc --noEmit` clean |
| Real browser routes against the armor host | `DCDC_HOST_EXE=<repo>/build/armor-core/dcdc_host.exe DCDC_EXPEDITION_PORT=8791 npx playwright test --config playwright.expedition.config.ts` | 6/6 passed in 51.6 s, retries 0; route 6 alone 1 passed in 10.2 s |
| Armor route typecheck | `npx tsc --noEmit` | exit 0 |

The sixth real-host browser route (control hit, purchase, reconnect, floor carry, +1 damage,
terminal view, new-run reset) passes against `build/armor-core/dcdc_host.exe` on port 8791
with retries 0, as recorded in `.git/armor-browser-report.txt`. It reads the item identity
from the wire and never assumes item 3. Two earlier full-suite attempts on the same tree each
lost one preserved route (hit echo, then sharpen) to a floor-two defeat of the reference walk,
while the same routes passed alone or on the next attempt; that is pre-existing walker
survival behavior on an untouched path, not an armor assertion, and it means the green
full-suite result is one successful attempt rather than a stable suite. The armored path now
has real-host/browser proof end to end, and the Full run and Synchronization criteria include
this route.

### Victory character unlock (uncommitted working tree)

One profile-gated character, `vanguard` (14 HP, blade only, no passive), is implemented on top of
HEAD `fd9c00f`. A profile victory commits its unlock at grant ordinal 2 beside the existing
`vigor` upgrade at ordinal 1; selection publishes it only while the profile holds the unlock.
No schema, wire or browser source changed for the unlock, and the existing selection
`characters` list carries it. Reports: `.git/unlock-native-report.txt` (core) and
`.git/unlock-browser-report.txt` (browser).

| Check | Command | Result |
| --- | --- | --- |
| Frontend typecheck | `npm --prefix frontend run typecheck` | exit 0 |
| Real browser routes, one attempt | `DCDC_HOST_EXE=<repo>/build/unlock-core/dcdc_host.exe DCDC_EXPEDITION_PORT=8791 npx playwright test --config playwright.expedition.config.ts --retries 0` | 3/6 passed in 51.2 s, retries 0: routes 2, 5 and 6 passed; routes 1, 3 and the extended route's first wanderer run died at 0 HP on floor 2 (pre-existing walker survival, before any unlock assertion) |
| Isolated unlock route | same command with `-g "unlocks vanguard"` | 1/1 passed in 10.4 s, retries 0 |

The extended real-host route asserts: without `--profile`, selection still publishes only
`wanderer` with no vanguard card; a fresh profile also locks vanguard; a wanderer victory
commits the unlock; after a true host restart on the same SQLite file the selection publishes
both characters; selecting vanguard starts at 14 HP with the single blade slot, no second weapon
and no passive (its first boss hit removes exactly 4: blade 3 plus the committed vigor level),
against the wanderer control's unchanged 5 (blade 3 plus `keen_edge` 2). The full suite was not
rerun after the recorded 3/6 attempt, per the milestone instruction; the isolated green run is
one attempt and not a stability claim.

### Performance

One comparable pair on the 100-actor synthetic fixture (seed `20261128`, 1,000 measured ticks,
3 repetitions, participants 1, 2 and 4) compares `b402ae4` with the effects milestone `089466c`:

| Participants | p50 before | p50 after | p95 after | max after |
| ---: | ---: | ---: | ---: | ---: |
| 1 | 1.30 us | 2.10 us | 130.50 us | 418.0 us |
| 2 | 64.50 us | 75.00 us | 216.00 us | 548.6 us |
| 4 | 152.50 us | 151.40 us | 339.10 us | 3609.5 us |

Every configuration stayed below the 16 ms update target on this machine. That is a measurement,
not a guarantee: one synthetic
fixture, one unpinned machine and one sequential pair, with no rich-effects content (the
fixture catalogue omits the `modifiers` and `triggers` blocks). The benchmark scenario and
summary statistic for the Performance criterion are still to be decided.

### Implemented and validated

| Content | Shipped | Evidence |
| --- | ---: | --- |
| Playable characters | 2 (`wanderer`, `vanguard`) | `wanderer` is always selectable; `vanguard` is gated by the profile unlock a victory commits. The browser route proves locked selection, victory unlock, restart selection, 14 HP, blade only, no passive and a 4-damage hit |
| Distinct regular enemies | 1 (`sentinel`) | native and browser combat tests |
| Floor bosses | 1 (`warden`) | serves as the boss on every configured floor |
| Weapons | 2 (`blade`, `wand`) | native and browser attack tests |
| Passives | 1 (`keen_edge`) | native damage tests |
| Permanent upgrades | 1 (`vigor`) | SQLite ledger, restart route |
| Character unlocks | 1 (`vanguard`) | profile victory commits it at ordinal 2 on the same run key as `vigor`; reused ledger, no schema change; native report and browser restart route |
| Floors per expedition | 2 to 5, boss on each | five-floor browser route |
| Shop offers | bandage 4, sharpen 5, hit echo 5, spiked vest 6 | echo and the body armor are real once-per-run purchases, carried across floors and reset by a new run |
| Pieces of armor | 1 (`spiked_vest`) | core purchase, damage, floor-carry and new-run reset checks reported in `.git/armor-native-report.txt`; real browser route passes in the 6/6 run below |

The catalogue also defines the `blade_focus` modifier and the `hit_echo` / `death_backlash`
triggers; only `hit_echo` has an acquisition path, through the shop. `vanguard` is the one actor
gated by a permanent unlock; characters without an `unlock` field remain always selectable.
Modifier, equipment and ability acquisition remain unimplemented.

### Remaining targets

Against the minimums in [Design and scope](design.md), the slice is short of every content
target: 2 of 5 playable characters, 1 of 20 distinct regular enemies, 1 of 5 floor bosses and
0 of 1 additional final boss, 2 of 10 weapons, and 1 of 50 pieces of armor. Character abilities,
magic weapon behaviour and rolled modifiers are still described only in the architecture; the
two weapon slots and the single body slot are implemented.

### Not certified

* The 10,000-floor generation campaign is not rerun against the current milestone and is not
  certified again in this window. Historical campaign evidence exists and pre-dates this
  milestone (see [engine notes](../engine/CORE.md)); the native run above skips the campaign by
  flag, and per-floor reachability is checked only for generated expedition floors in the
  ordinary suites.
* The 1,000-action replay determinism criterion is not certified. Deterministic coverage exists
  as focused native scenarios and the benchmark's public-state comparison, not as 1,000 seeded
  replays compared on canonical state.
* Concurrency equivalence is only shown for the public `GameView` at 1, 2 and 4 participants in
  the benchmark fixture; internal cooldowns, pending intents and random streams are not
  compared, and the expedition itself runs with one worker in tests.
* Synchronisation coverage is a drop and reconnect on the same run in a browser route plus the
  native capture suite, not an interrupted-and-restored connection under load.
* The armored browser route passes in one full-suite attempt, but it is not a stable-suite
  claim: two of three attempts lost a different preserved route to a floor-two defeat while
  the same routes passed alone. The armor assertions themselves (null to object, +1 damage,
  floor carry, reconnect retention, terminal item, new-run reset) passed in every attempt that
  reached them; no walker balance was changed.
* Performance figures are a comparison snapshot, not a certified target: no CPU pinning, no
  rich-effects fixture, and the scenario is still to be decided.
