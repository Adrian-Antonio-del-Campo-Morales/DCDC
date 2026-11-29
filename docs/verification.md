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

The walker's limit is now measured on a controlled input rather than inferred. Against the
frozen base-1c65f95 catalogue and the base host, one quiet six-route run passed in 52.4 s with
retries 0; the same reference driver with every published view delayed by 120 ms entered floor
two at 4 HP after pacing y 24->26 at x=16 for eleven steps, then died with the boss at 1 HP.
Holding the BFS plan until the player steps changed neither the path nor the arrival HP (4 HP
entry, boss at 1 HP, runs 12-15 ticks earlier in wall-clock terms only), so no walker change was
kept. The failures above are that latency limit, not an assertion or balance defect.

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

### Ability slice (uncommitted working tree)

One active ability, `sunder` (fixed 2 damage, Manhattan radius 2, 180-tick cooldown), is
implemented on top of HEAD `1c65f95` and is unstaged. `wanderer` declares it; `vanguard` has
none. The engine reads it from the catalogue, resolves one shared effects root per target and
keeps its cooldown in the run. Reports: `.git/ability-native-report.txt` (core),
`.git/ability-cooldown-fix-report.txt` (cooldown eligibility fix), `.git/ability-ui-ready.txt`
(UI) and `.git/ability-browser-report.txt` (browser). The scripted frontend suite was run by the
UI owner; the host results below come from the core owner's fresh build and this session's real
browser route.

| Check | Command | Result |
| --- | --- | --- |
| Core suite | `build/ability-core/dcdc_engine_tests.exe --skip-generation-campaign` | exit 0, all checks passed; campaign skipped by flag |
| Host codec and injected double | `build/ability-core/dcdc_host_tests.exe` | exit 0 |
| Full seven-route browser attempt | `DCDC_HOST_EXE=<repo>/build/ability-core/dcdc_host.exe DCDC_EXPEDITION_PORT=8791 npx playwright test --config playwright.expedition.config.ts --retries 0` | 5/7 passed in 59.2 s, retries 0; the two failures and their corrections are described below |
| Isolated ability route after two assertion corrections | same command with `-g "uses sunder"` | 1/1 passed in 6.3 s, retries 0 |
| Frontend typecheck | `npm --prefix frontend run typecheck` | exit 0 |

Host identity: `build/ability-core/dcdc_host.exe`, sha256
`e926146e5761f27c8d3908a6508612ef80c95681d50c3ad73b2ae6b45e4cd9fc`, built from the current
working tree in a deleted and reconfigured build directory. The cooldown gate now runs in the
combat phase after the tick's decrement, so a request queued 180 ticks after a use is accepted
and the earlier 181-tick period is gone.

The seventh browser route asserts, against that host: the published definition
`{sunder, 2, radius 2, 180}` and a ready new run, with the HUD label, `Ready` and an enabled
button; a blade control hit on the floor-one boss of 5 (blade 3 plus `keen_edge` 2) against
`sunder` removing exactly 2, so no weapon, passive or profile bonus reaches it; the published
countdown after the use and a HUD `Recovering (n)` with a disabled button; a socket drop that
keeps the run, the ability and a countdown no larger than before, never re-armed to 180; three
further `e` presses during the countdown that leave the boss's health unchanged and do not
restart it; a floor change taken while the countdown is still positive, after which the ability
is published again with `ticksUntilAbility` 0, `Ready` and an enabled button; a fresh use on
floor two that starts a new countdown; a terminal phase; and a new run that starts with
`ticksUntilAbility` 0 after returning through `Play again`. Route 4 also asserts that `vanguard`
publishes no ability and keeps the block at `None`/disabled.

One full seven-route attempt passed five routes in 59.2 s with retries 0. Route 1, the preserved
two-floor victory route, died at 0 HP on floor two with the boss at 1 HP, the reference walk's
latency limit described above. The ability route reached its final leg and ended in defeat on
floor two with the boss at 6 HP, before its terminal assertion was corrected to accept the
engine's own terminal phase. That assertion now accepts victory or defeat, because the route's
control hit and reconnect spend health the reference walk does not; a defeat removes the player
entity, and the engine publishes the ability from that entity, so a defeated view legitimately
has none. After those two assertion corrections the route passed alone in 6.3 s, retries 0. The
full suite was not repeated, per the one-attempt instruction, so 7/7 on this route set is not
claimed.

Limits: the ability proof is an isolated route after one full-suite attempt, not a stable-suite
claim; abort-on-content-failure mid-ability and a multi-target `hit_echo` count are covered by
native tests only; the browser check reads HUD text and disabled states, and the canvas is
unchanged by this slice; no 10,000-floor campaign, benchmark or manual visual review was run.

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
| Active abilities | 1 (`sunder`) | character-bound, no slot; fixed 2 damage, Manhattan radius 2, 180-tick cooldown; native report and the seventh real browser route |

The catalogue also defines the `blade_focus` modifier and the `hit_echo` / `death_backlash`
triggers; only `hit_echo` has an acquisition path, through the shop. `vanguard` is the one actor
gated by a permanent unlock; characters without an `unlock` field remain always selectable.
Modifier and equipment acquisition remain unimplemented; the one active ability is carried by its character rather than bought.

### Remaining targets

Against the minimums in [Design and scope](design.md), the slice is short of every content
target: 2 of 5 playable characters, 1 of 20 distinct regular enemies, 1 of 5 floor bosses and
0 of 1 additional final boss, 2 of 10 weapons, and 1 of 50 pieces of armor. Character abilities
beyond the single active one, magic weapon behaviour and rolled modifiers are still described
only in the architecture; the two weapon slots, the single body slot and one active ability are
implemented.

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
* The ability browser proof is one isolated pass after one full-suite attempt. The ability
  assertions passed in both, but the route's victory leg is subject to the reference walk's
  survival limit, and the suite was not repeated until green.
* Performance figures are a comparison snapshot, not a certified target: no CPU pinning, no
  rich-effects fixture, and the scenario is still to be decided.
