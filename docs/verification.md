# Verification criteria

These criteria apply to the full game. The dated sections record the checks completed for each playable milestone. The [TODO](../TODO.md) tracks the work needed to close remaining gaps.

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

## Testing policy

Use the smallest test that can observe the rule from its owning layer. Start each case as
close as possible to the behavior under test. Each required check should fail for a specific
broken rule, contract, or display behavior.

| Layer | What it owns | How to test it |
| --- | --- | --- |
| Native simulation | Combat, lifecycle, floor transitions, defeat precedence and reward eligibility | Step a controlled arena with fixed commands and ticks. Cover the fifth Warden, the Ascendant, a lethal retaliation and one-time reward eligibility directly. Use the generated-floor tests for procedural content. |
| Native host and SQLite | Command decoding and publication, session recovery, profile write and restart | Drive the real loopback host with a controlled simulation and a temporary profile. Begin near the relevant transition. Assert wire identity and phase, actual durable reward state, and the next session's published selection and upgrade. Use the production simulation for checks that depend on its rules. |
| Browser | Rendering, controls and client state reconciliation | Feed short, valid v2 snapshots and deltas through the scripted peer. Assert user-facing behavior such as the final-encounter cue, the victory screen and the enabled Vanguard selection. Check outgoing intents where relevant. |
| Full browser expedition | End-to-end smoke and manual playability | Keep the generated five-floor walkthrough available as an explicit smoke check. Record its seed, host build and outcome. A death before the target transition is a smoke failure and leaves the target behavior unobserved. |

Run the focused cases for the changed layers first. Use a fixed catalogue and seed where they
matter, advance the engine by ticks or wait for authoritative wire progress, and use temporary
databases for restart tests. Required checks must be repeatable with retries disabled. Avoid
changing game balance, input semantics, expected outcomes or retry settings to make a scripted
pilot survive. Keep generation, replay, effects and performance campaigns as separate checks.

For the final encounter, require native rules, host publication and SQLite restart, and browser
presentation checks. Record a full playthrough separately, including any failure and the
furthest observed behavior. The full-game playability criterion remains in [Design and scope](design.md).

### Focused final-encounter checks (2026-11-30)

| Layer | Verification | FreeBuff result |
| --- | --- | --- |
| Native host and SQLite | `ctest --test-dir build/vertical-native -R '^dcdc_host_engine_finale$' --output-on-failure`. The recorded run invoked `dcdc_host_tests.exe --engine-finale D:/DEVEL/DCDC/data` directly. | 26 checks passed. A running floor-five publication replaces the Warden with the Ascendant. Victory follows the Ascendant's defeat. A new loopback host using the same SQLite database exposes Vanguard and a first blade hit gains exactly one point from Vigor. |
| Browser | `npm --prefix frontend test -- -g "cues the final encounter" --retries 0` | One Playwright case passed against the scripted v2 peer. It checks the Ascendant cue, the victory screen, Play Again and the Vanguard selection intent after a fresh session. Typecheck passed. |

The host check prepares a controlled floor-five state with the production engine before opening
the loopback session. The browser case consumes scripted publications. Use
`npm --prefix frontend run test:expedition -- --grep-invert '@smoke'` to exclude tagged smoke
walkthroughs from a native-browser run. Run the full five-floor walk explicitly with
`npm --prefix frontend run test:expedition -- -g '@smoke' --retries 0`. Its discovery was checked
with `--list`; the walk was not rerun as part of this policy change.

## Travelling projectile slice (2026-11-30 working tree)

This slice adds one ordinary generated enemy, `slinger`, from floor 3, and publishes its
fixed-direction shots over v2. It deliberately did not rerun the full two- or five-floor
browser campaigns, the 10,000-floor generation campaign or the whole Playwright suite.

| Check | Command | Result |
| --- | --- | --- |
| Native build | `cmake --build build/host-agent --parallel` | exit 0; core, host, codec and native-test targets linked |
| Focused native suite | `build/host-agent/dcdc_engine_tests.exe --skip-generation-campaign "D:/DEVEL/DCDC/data"` | exit 0, "all checks passed"; the 10,000-floor campaign was skipped by flag, not run. The suite includes hit, dodge, wall, expiry and floor/new-run reset checks, and the generation roster check now requires one slinger on every difficulty 3+ floor and fallback |
| Host codec and fixture suite | `build/host-agent/dcdc_host_tests.exe` | exit 0, "all host checks passed"; v1 fixtures and captured v2 entries stayed byte-identical because an empty `projectiles` list is omitted |
| Frontend typecheck | `npm --prefix frontend run typecheck` | exit 0 |
| Focused browser/wire check | `npx playwright test --config playwright.config.ts --grep "projectile"` (in `frontend`) | 1 passed in 4.8 s: the client decodes a v2 snapshot carrying one shot and the Canvas paints its published tile |

Scope and gaps: the native checks prove the engine rules and the generated floor-3 roster; the
browser check proves the additive v2 field and Canvas rendering from authoritative state, using
the scripted peer rather than a full real-host expedition. The five-floor browser route's roster
assertion was updated to allow the slinger, but that route was not rerun. The default two-floor
roster is unchanged, so a slinger is reachable in ordinary play on any configured expedition of
three or more floors. No full playthrough, profile run, generation campaign or performance
measurement is claimed for this slice.

## Vertical prototype work in progress (2026-11-30)

These checks use the working tree based on `dd02ec2`. The native final-encounter build and
the earlier browser baseline are identified separately to make the scope of each result clear.

| Check | Build | Result |
| --- | --- | --- |
| Reference routes after the navigation and test combat changes | `build/passive-core/dcdc_host.exe`, seeds 2 and 28, no retries | FreeBuff reported three consecutive two-floor wins and three consecutive five-floor wins. The earlier host still ended on the fifth Warden. The five-floor wins finished at 2 HP. |
| Final encounter, profile and effects | `build/vertical-native`, GCC 15.2, Ninja | FreeBuff reported the focused engine, metaprogression and effects checks passing. Native cases cover the fifth-floor transition, defeat and the reward gating. The generated seed-28 run won in 738 ticks. |
| Generation campaign | `build/vertical-native/dcdc_engine_tests.exe` with `data` and the campaign enabled | 10,000 floors, 7,693 valid on the first attempt, 2,307 needed retries, zero fallbacks, blocked mandatory goals, blocked bosses, invalid spawn tiles or validation mismatches. Exit 0. |

The full browser acceptance still requires a real-host route through the new final encounter,
controlled publication delay and a moving reconnect with verified fresh input.

## Expedition baseline evidence (2026-11-29)

The criteria above remain the targets for the full game. This section records what the slice
actually implements and which checks were executed against the frozen code tree at HEAD
`c02b163`, committed unchanged as `79fb366` after the checks ran, so a green check here is not
mistaken for a completed criterion. The per-slice sections below add their own committed checks;
where a later section or the summary table differs, the later record supersedes this baseline.
Detailed runs and limits live in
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

### Armor slice (committed fd9c00f)

One body piece, `spiked_vest`, is implemented in commit `fd9c00f` on top of `22fbb87`, so the
slice is committed and sits inside the history above rather than outside it. These results are as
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

### Victory character unlock (committed 1c65f95)

One profile-gated character, `vanguard` (14 HP, blade only, no passive), is implemented in commit
`1c65f95` on top of `fd9c00f`. A profile victory commits its unlock at grant ordinal 2 beside the existing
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

### Ability slice (committed 9389107)

One active ability, `sunder` (fixed 2 damage, Manhattan radius 2, 180-tick cooldown), is
implemented in commit `9389107` on top of `1c65f95`. `wanderer` declares it; `vanguard` has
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
`ticksUntilAbility` 0 after returning through `Play again`. Route 4 then asserted that `vanguard`
published no ability and kept the block at `None`/disabled; that was accurate at this commit and
is superseded by the vanguard cleave slice below, where the same route proves `cleave`.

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

### Vanguard cleave slice (committed 2a308be)

A second active ability, `cleave` (fixed 5 damage, Manhattan radius 1, 240-tick cooldown), is
implemented in commit `2a308be` on top of `6e09f44` and declared by `vanguard` through the
existing catalogue `ability` field. `sunder` on `wanderer`,
the starting 14 HP, the single blade, the missing passive, the unlock and the `vigor` profile
upgrade are unchanged, and no engine source, command, wire field, API or frontend source
changed. Reports: `.git/vanguard-native-report.txt` (core), `.git/vanguard-core-ready.txt`
(frozen host and catalogue) and `.git/vanguard-browser-report.txt` (this pass). The earlier
sentences in this document that say "one active ability" or that `vanguard` has none were
accurate at their commits; this section supersedes them.

| Check | Command | Result |
| --- | --- | --- |
| Focused native suite | `cd build/ranged-host && DCDC_DATA_DIR=../../data ./dcdc_engine_tests.exe --skip-generation-campaign` | exit 0, "all checks passed"; campaign skipped by flag (`.git/vanguard-native.log`) |
| Frontend typecheck | `npm --prefix frontend run typecheck` | exit 0 |
| Eight-route browser attempt | `DCDC_HOST_EXE=<repo>/build/ranged-host/dcdc_host.exe DCDC_EXPEDITION_PORT=8790 npm --prefix frontend run test:expedition -- --retries 0` | 8/8 passed in 1.1 m, retries 0, exit 0 (`.git/vanguard-browser-run.log`) |

Host identity: `build/ranged-host/dcdc_host.exe`, sha256
`fea8e6c41bc798de27bc42e018422477e9bc881d2b253b1ee7057fd87b7f4ce9`, frozen by the core marker;
the catalogue committed in `2a308be` is
`5ec7f2172441cbfce8fe168403ca30d83c3fb10e5a8f161c9db99ea958d2fc71`, unchanged on disk at
`0a70e40`.

The native test commits `vigor` level 1 and the `vanguard` unlock, selects vanguard at 14 HP and
publishes `cleave 5/radius 1/240`; one `UseAbility` next to the boss warden removes exactly 5
(16 -> 11) while the other adjacent sentinel dies, diagonal and distance-2 sentinels stay at 5,
the cooldown is 240, a second request is a 239 no-op, and the floor transition resets it to 0.

The fourth real-host browser route (`frontend/tests/expedition-native.spec.ts`) keeps the
selection, unlock, restart, 14 HP and single-blade assertions. It now asserts the published
`cleave 5/radius 1/240` with `ticksUntilAbility` 0, HUD `Cleave — 5 dmg, radius 1`, `Ready` and
an enabled button; the blade control removes exactly 4 (blade 3 + the committed `vigor` 1);
one real `e` press on that same adjacent boss removes exactly 5, so the stored `vigor` is
ignored; and the published cooldown is positive and at most 240 with HUD `Recovering (n)` and a
disabled button. The wanderer control hit is still 5 (blade 3 + `keen_edge` 2). The route adds
that single Cleave probe and its cooldown check; its earlier actions, heals, fights, seed,
helper, budget and retries are unchanged. All eight routes passed in one attempt.
During this Cleave check, the scripted frontend suite remained at the earlier 29/29 result
and was not rerun because this slice changes no `frontend/src`; the production build was
likewise not repeated.

### Rolled weapon slice (committed fbb44d7)

One purchasable weapon, `ashen_edge` (melee, catalogue base 4, price 6), is implemented in commit
`fbb44d7` on top of `9389107`. Buying it replaces the weapon in the active slot with exactly one
modifier rolled once inside the accepted purchase from the shipped pool
`["whetted_edge", "blade_focus"]`; the roll is
`splitmix64(run.seed ^ 0x4C4F4F54 ^ item_id) % pool_size`, fixed for the run and never evaluated
for an offer, a preview, a reconnect or a view. Every v2 `weapons[]` entry carries the item's
run-local `itemId` and its `modifiers`; the shop says only that the modifier is randomly one of
two. The starting loadout stays items 1 and 2, unrolled. Reports:
`.git/weapon-native-report.txt` (core), `.git/weapon-core-ready.txt` (frozen host),
`.git/weapon-ui-ready.txt` (UI and scripted checks) and `.git/weapon-browser-report.txt` (browser).

| Check | Command | Result |
| --- | --- | --- |
| Core suite | `build/weapon-core/dcdc_engine_tests.exe --skip-generation-campaign` | exit 0, "all checks passed"; the generation campaign was skipped by flag |
| Native CTest suites | `ctest --test-dir build/weapon-core --output-on-failure -E '^dcdc_engine_tests$'` | 8/8 passed in 41.91 s, 0 failed (raw output `.git/weapon-final-native.log`) |
| Scripted frontend suite | `npm --prefix frontend test` | 29/29 passed in 13.2 s with retries 0, as reported in `.git/weapon-ui-ready.txt`; not rerun because `frontend/src` did not change in this pass; sandbox only |
| Frontend typecheck | `npm --prefix frontend run typecheck` | exit 0 with the eighth route added (`.git/weapon-browser-typecheck.log`) |
| Eight-route browser attempt | `DCDC_HOST_EXE=<repo>/build/weapon-core/dcdc_host.exe DCDC_EXPEDITION_PORT=8791 npm --prefix frontend run test:expedition -- --retries 0` | 8/8 passed in 1.1 m, 0 failed, retries 0, exit 0 (`.git/weapon-browser-run.log`); each route 5.8 to 16.3 s |
| Frontend production build | `npm --prefix frontend run build` | exit 0, `tsc --noEmit` clean, Vite 7.3.8, 11 modules (`.git/weapon-browser-build.log`) |
| Isolated rolled-weapon route | `-g "ashen_edge"` with the same command | Not needed: the eighth route passed inside the single full attempt |

The eighth real-host route (`frontend/tests/expedition-native.spec.ts`) passed inside the one
full attempt, in 6.6 s. Against the engine's own publications it asserted: the starting loadout
as items 1 and 2 with empty `modifiers`; a 5-damage blade control hit on the floor-one boss
(blade 3 plus `keen_edge` 2, observed `boss 16 -> 11`); the `ashen_edge` offer listed last at a
published price of 6 and describing one of two modifiers without previewing either; the purchase
through the existing `buyOffer` command; the active slot holding the new definition with base
`damage` 4, the engine-allocated `itemId` (3) and exactly one pool modifier (`blade_focus` in
this seed-2 run), while the inactive wand kept item 2 and no modifier; the HUD showing that
published identity and `Blade focus (×3/2 damage)` only after the purchase; a reconnect restoring
the same run, balance, item and roll; a floor change keeping both; one floor-two boss hit of
exactly 9 ((4 + `keen_edge` 2) × 3/2), with no other bonus bought; the terminal phase followed by
`Play again` and a new run whose items 1 and 2 are unrolled again. Host identity:
`build/weapon-core/dcdc_host.exe`, sha256
`728d5361067e8184bdc14fb6a873e8cff55844f324c52e6bd523ab6330cb3c04`.

Engine versus double: the scripted suite's five browser checks and one unit check run against
`tests/test-peer.ts` over `tests/host-sim.ts`, which reimplements the roll and the once-per-run
rule; they prove wire decoding, HUD text and reset handling only and are not evidence of the
engine's rule. The real-host route reads `itemId` and `modifiers` from the engine snapshot and
measures the damage the engine applies, so it is the proof of the authority. The seed-2 browser
run rolled `blade_focus` and measured its 9; the `whetted_edge` 7-damage branch is covered by the
native locked vector (seed 4/item 3) and the scripted double, not by this browser attempt, since
one seed produces one roll.

#### Base modifiers kept on purchase (committed 0a70e40)

`0a70e40` changes only the purchase branch in `engine/src/run.cpp`: an item keeps its
definition's own `modifiers` and then installs the one rolled entry, where the earlier branch
rebuilt the list from the roll alone. The shipped `ashen_edge` declares no base modifiers, so
shipped play and its locked vectors are unchanged. A controlled catalogue whose `ashen_edge`
declares `blade_focus` and rolls `whetted_edge` publishes both, as two unique monotonic
instance IDs owned by item 3 with `next_effect_id` one past the last; the list and IDs survive
`advance_floor`, and the measured boss hit is `(4 + keen_edge 2 + whetted_edge 1) × 3/2 = 10`
(16 -> 6). A definition naming the same modifier in both lists keeps two independent instances
and hits for `4 + 2 + 1 + 1 = 8` (16 -> 8). The focused native suite exited 0 with "all checks
passed" and the campaign skipped, and the shipped 1000-step replay trace is byte-identical to
the pre-fix baseline: 924,933 bytes, 1000 `tick` records, SHA-256
`40012113d7ccd6332b0d817b015679415cf41a97e0198210df1e7eb45f17de04`, with the same counters.
Reports: `.git/modifier-fix-report.txt` and `.git/modifier-final-review.txt`. Limits: the fix's
own run was Windows only, so the pre-fix 7 is source-derived and not re-executed, and no browser,
benchmark, campaign or explicit Linux pair was run for the fix alone; the Linux parity below was
run separately at this HEAD.

### Ranged enemy slice (committed 1acdb9c)

The `archer` is the second regular enemy: ranged, 4 HP, 1 damage, range 4 and a 120-tick cadence,
implemented in commit `1acdb9c` on top of `fbb44d7`. Generated floors 3 and later alternate
sentinels and archers by spawn index; floors 1 and 2, the default two-floor expedition and the
frozen fixture keep the sentinel only. No wire field was added: `ActorView` already publishes
`definition` and `kind`. The rules are the core owner's evidence
(`.git/ranged-enemy-contract.txt`, `.git/ranged-native-report.txt`,
`.git/ranged-core-ready.txt`); this pass built a fresh real host and observed the roster in the
browser, recorded in `.git/ranged-browser-report.txt`.

| Check | Command | Result |
| --- | --- | --- |
| Fresh full host | `cmake -S engine -B build/ranged-host -G Ninja -DCMAKE_CXX_COMPILER=C:/msys64/mingw64/bin/g++.exe -DCMAKE_PREFIX_PATH=C:/msys64/mingw64 -Dlibwebsockets_DIR=C:/msys64/mingw64/lib/cmake/libwebsockets -DCMAKE_BUILD_TYPE=Release` then `cmake --build build/ranged-host --parallel` | configure exit 0, build exit 0, no compiler diagnostics; 9 CTest entries registered |
| Host-only CTest | `ctest --test-dir build/ranged-host -R host --output-on-failure` | 4/4 passed in 41.83 s: `dcdc_host_tests`, `dcdc_host_engine_tests`, `dcdc_host_engine_expedition`, `dcdc_host_capture` |
| Frontend typecheck | `npm --prefix frontend run typecheck` | exit 0 |
| Eight-route browser attempt | `DCDC_HOST_EXE=<repo>/build/ranged-host/dcdc_host.exe DCDC_EXPEDITION_PORT=8790 npm --prefix frontend run test:expedition -- --retries 0` | 8/8 passed in 1.1 m, 0 failed, retries 0; routes 6.0 to 15.8 s |

The host is `build/ranged-host/dcdc_host.exe`, sha256
`93557baed1bcecea7dfb84e6a92084a81fab16034fd8373afa1f25a69f5b14f6`, built at 12:34:23 from
the patched sources last written at 12:28:33 (working-tree diff sha256 `9882cc32...`). This is
a full host tree from `engine/CMakeLists.txt`, not the core-only driver, so the libwebsockets
endpoint, the host checks and the capture replay are the ones actually run.

The existing seed-28 five-floor route samples each floor's first authoritative publication and
asserts the published regular definitions: floors 1 and 2 are sentinel only, and floors 3, 4
and 5 each publish at least one `archer` and no other regular kind. The five-floor victory, the
profile restart and its one-point stronger first hit, the four shop windows and every other
route assertion are unchanged; so are all seeds, budgets, retries and helpers. The archer's
line-of-sight predicate, range, wall and diagonal cases and 120-tick cadence are proven by the
native suite over the real combat path, not by the browser; the browser evidence here is that
the authoritative definition reaches the page on real later floors.

### 1000-step replay, one command batch per step (committed f6d8347)

A 1000-entry tape is replayed against the shipped catalogue by two separately constructed arena
simulations and compared at every step on canonical simulation state, never on the published
view; each entry steps exactly one command batch. The comparison reads one internal read-only
seam added for this milestone, `live_state(const Simulation&)` in `engine/src/test_arena.hpp` and
resolved in
`engine/src/simulation.cpp`: it is non-virtual, absent from the `Simulation` interface, and no
included header, wire field, schema or gameplay value changed. Compared per step: tick, phase,
held direction, pending attack intents, exit and ability requests, pending reward queue; run id,
floor id and count, seed, player id, the three allocation counters, attack and ability
cooldowns, cleared flag, coins, sharpen bonus, reward key and purchased offers; the floor grid,
spawns and entry/boss tiles; every entity's definition, kind, position, health, attack stats,
cooldown remaining, boss flag, and installed trigger and modifier instances by instance ID; and
the whole loadout with each item's identity, catalogue modifiers and installed instances.
Pointer addresses, container capacity, thread handles, the wall clock and the profile (empty, so
`run_key` is empty and SQLite, network and reconnect are out of scope) are excluded explicitly.
The seam also exposes three cheap simulation counters the view omits (`next_run_id`, the cached
flat passive bonus and the selectable character list), so they are compared rather than assumed
derived. Input fields are the post-step residuals: the tick's own request has already been
consumed when the state is read.

| Check | Command | Result |
| --- | --- | --- |
| Full existing host tree | `cmake --build build/ranged-host --parallel` | exit 0, no compiler diagnostics |
| Focused native suite | `build/ranged-host/dcdc_engine_tests.exe --skip-generation-campaign "$(pwd)/data"` | exit 0, "all checks passed"; the 10,000-floor campaign was skipped by flag |

The tape is 1000 timeline entries (engine steps), one nonempty command batch per entry with one
real command in each: 1000 individual commands, 0 empty wait ticks and no padding noops. It runs
on seed 7 over two supplied arena corridors: 977 running, 3 selection and 20 terminal steps, with
974 tick-free state changes and 975 distinct state bodies. The monotonic tick is removed for
those two counters so they cannot be inflated by it; the replay equality itself stays tick-exact.
It covers two runs and two floors, 20 victory steps and no defeat: peak 17 coins and three
purchases per run, the rolled `ashen_edge` at action 297, the `hit_echo` trigger installed on 399
steps and measured firing twice, each time on a surviving target. The wand hit removed its 5
expected damage (2 wand + 1 sharpen + 2 cached `keen_edge`) plus the echo's fixed 1, dropping the
warden from 16 to 10 and from 10 to 4 at actions 555 and 579. Expected damage includes the cached
passive bonus, and flat sources are added before multipliers, as the resolver does. 33 commanded
moves into an occupied tile were blocked on a cadence tick, a diagonal movement command is
present, and the unknown character was consumed in the selection phase without starting a run.
The ability cooldown is raised, expired and raised again, and both attack and enemy cooldowns are
observable. The same tape at four participants matches the
one-participant run at every step. Three negative controls diverge at the intended action: a
swapped adjacent movement/attack pair at 242, the accepted buy dropped at 297 (coins `+6`, no
installed modifier), and the same seed, tape and item id over a catalogue whose `ashen_edge` roll
pool order is reversed at 297 (coins and item id equal, `whetted_edge` against `blade_focus`).
Raw log: `.git/replay-native.log`; report: `.git/replay-report.txt`.

The armor slot is compared empty rather than claimed through an empty array: the tape's 17 coins
buy `ashen_edge`, `sharpen` and `hit_echo`, and armor acquisition is out of scope for this tape.
The roll control builds its scratch catalogue under this test's own working-directory name only
after a guard accepts the resolved absolute path; the guard is checked directly against the
shipped content directory, `data` and the parent directory, a failed guard skips the control, and
cleanup removes one owned file plus an empty directory only, never the shipped content.

Limits: arena floors prove replay, not generation, which keeps its own checks; no profile is
configured; participants are one plus the one four-way coverage comparison, which is not a
performance measurement; 1000 timeline entries with one command batch each constitute one
action sequence toward the determinism criterion; and the seam is internal test support that
production and host code must not call.

#### Cross-platform artifact (2026-11-29)

The same focused 1000-action tape was replayed at `34b7fad` on Windows (GCC 15.2.0, MSYS2,
`build/ranged-host`) and Linux (Ubuntu 20.04 on WSL2, GCC 9.4.0, the core-only standalone driver
over `engine/core.cmake`). `34b7fad` adds the tape's opt-in `DCDC_REPLAY_TRACE` export and its own
POSIX `<unistd.h>` include on top of `f6d8347`, so these two traces could only be produced there.
The test writes the canonical states it already compared to one file only when
`DCDC_REPLAY_TRACE` names it: the export is off by default, binary and LF-framed, and
serializes the computed full states rather than the published view or a hash summary. Both runs
exited 0 with identical counters (1000 entries, 977/3/20, 974/975, 33 blocked moves, controls at
242/297/297); both single- and four-participant comparisons were retained. The two traces are
924,933 bytes with 1000 `tick` records and no CR byte, and `cmp` reports them byte-identical
(SHA-256 `40012113d7ccd6332b0d817b015679415cf41a97e0198210df1e7eb45f17de04`), so all 1000 states
match. The Linux build uses the test's own `#include <unistd.h>` for POSIX `::rmdir`; the earlier
forced `-include unistd.h` flag is gone. Limits: one Windows/WSL environment pair on one
physical machine, one tape and seed; the Linux
runtime SQLite 3.31.1 differs from the 3.52.0 compile-time header, but this tape configures no
profile, so SQLite, network and reconnect are untouched; no host Linux build, benchmark,
10,000-floor campaign or browser run was performed.

**Host capture replay (2026-11-29).** `dcdc_host_capture` now passes on the frozen host
`build/ranged-host/dcdc_host.exe` (sha256 `fea8e6c4…`): `ctest --test-dir build/ranged-host -R
dcdc_host_capture --output-on-failure` exited 0 in 9.21 s and again in 9.74 s after the temporary
diagnostics were removed, with the floor-two, victory and defeat entries matching
(`.git/capture-fixed.log`, which records the CTest verdict only; the first-attempt detail is the
owner's report). Before the fix the head suite was 3/4 in 47.07 s: this entry failed at 27.77 s
with all four seed-2 victory attempts dying on floor two, while the same host content passed 8/8
real-browser routes that day, so the roster, the fixtures and the engine were not the cause. The
failure is timing-dependent, not deterministic: a pre-fix diagnostic trace lost a seed-2 attempt at
tick 349 with the warden at 2 HP and won the retry. The cause was the driver, not the engine:
`engine/tools/capture-expedition.mjs` gated each decision on fixed wall-clock sleeps of 60 to
200 ms, about 8 ticks at 60 Hz, while the blade cadence is 12 ticks, so hits landed roughly 17
ticks apart; the warden strikes for 2 every 45 ticks, so one lost hit decided the floor. The driver
now paces on the engine's own progress — the `ack` sequence each publication reports for the
command just sent, and the next published tick when no command was sent — instead of a guessed
delay. Seeds, attempt budget, phases, walk decisions and every fixture comparison are unchanged,
and no engine, content, contract or frontend file was touched. Limits: two passing attempts on one
machine with a thin content margin, not a stability claim, and the full `-R host` set was not
re-run after the fix, so 4/4 is not claimed; the host needs the MSYS2 runtime directory on `PATH`
when it is launched outside the CTest environment.

#### Release validation at 0a70e40 (2026-11-29)

A read-only final pass on the clean tree at HEAD `0a70e40` (tree `64e2345`) rebuilt the full
Windows host and the isolated Linux core driver once each and reported PASS
(`.git/release-validation-report.txt`). Linux: `engine/build/linux-verification` with GCC 9.4.0
on WSL2 Ubuntu 20.04.6, no install, network or forced include, `--skip-generation-campaign`,
exit 0, "all checks passed"; its replay trace is 924,933 bytes and `cmp`-identical to the
Windows file and the `4001…` baseline, same SHA-256. Windows: rebuilt
`build/ranged-host/dcdc_host.exe` (sha256
`199d4a10f3358dd4a7b7a43340be0d817032c4bd24d23c5c730229816199e78d`) and `ctest -R host` passed
4/4 in 28.18 s (`dcdc_host_tests`, `dcdc_host_engine_tests`, `dcdc_host_engine_expedition`,
`dcdc_host_capture`), the first full host set since the capture pacing fix; logs
`.git/release-linux.log` and `.git/release-host.log`. Limits: Linux is the core-only driver, not
a host build; one Windows/WSL environment pair on one physical machine, one tape, seed and CTest
attempt; the suite's profile cases are separate from the unprofiled tape; the SQLite 3.52.0
header against a 3.31.1 runtime is disclosed, and the tape does not exercise SQLite, network or
reconnect; no benchmark, 10,000-floor campaign, browser rerun or Windows engine-suite repeat.
The browser proofs above ran on the earlier frozen host `fea8e6c4…`, not on this rebuilt binary.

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

### Magic weapon slice (`ember_staff`)

One purchasable magic weapon, `ember_staff` (catalogue `kind: "magic"`, damage 3, range 4, cadence
24, no roll pool, price 6), is sold into the same ACTIVE slot as `ashen_edge` and shares one
run-scoped `Run::purchased_weapons` ledger that `advance_floor` never clears. The v2 wire keeps the
closed `kind: "ranged"` and adds an optional `magic: true`, so an unchanged strict client still
decodes the entry and v1 bytes are unchanged; the HUD prints `magic` only from that flag. Rules and
ledger: `.git/magic-contract.txt`; core evidence `.git/magic-core-ready.txt`; UI and scripted checks
`.git/magic-ui-ready.txt`; browser `.git/magic-browser-report.txt`. Each root re-checks its victim
when it resolves, not the caster: if the primary's `death_backlash` kills the player, the arc root
still resolves, the same shape as the `sunder` roots. No caster check is claimed.

| Check | Command | Result |
| --- | --- | --- |
| Core suite | `build/magic-core/dcdc_engine_tests.exe --skip-generation-campaign data` | exit 0, "all checks passed" (core owner) |
| Linux core rerun | `cd engine/build/magic-validation && DCDC_REPLAY_TRACE=<abs>/linux.txt ../linux-verification/build/dcdc_engine_tests --skip-generation-campaign /mnt/d/DEVEL/DCDC/data` | exit 0, "all checks passed", campaign skipped; 946,337-byte trace `cmp`-identical to the Windows file (`.git/magic-linux-report.txt`) |
| Native CTest suites | `ctest --test-dir build/magic-core -E '^dcdc_engine_tests$' --output-on-failure` | 8/8 passed (core owner) |
| Frontend typecheck | `npm --prefix frontend run typecheck` | exit 0 (`.git/magic-browser-typecheck.log`) |
| Scripted frontend suite | `npm --prefix frontend test` | 31/31 in 15.0 s, retries 0, as reported in `.git/magic-ui-ready.txt`; not rerun because `frontend/src` did not change |
| Single nine-route attempt | `DCDC_HOST_EXE=<repo>/build/magic-core/dcdc_host.exe DCDC_EXPEDITION_PORT=8792 npm --prefix frontend run test:expedition -- --retries 0` | 9/9 passed in 1.2 m, 0 failed, retries 0, exit 0 (`.git/magic-browser-run.log`) |
| Frontend production build | `npm --prefix frontend run build` | exit 0, unchanged from the UI phase (no `frontend/src` change) |

Host identity: `build/magic-core/dcdc_host.exe`, sha256
`87f795a886db5b2d19d3071fac7964ca0b97831946c789a9891e795e6c0d5fe1`.

The ninth real-host route (`frontend/tests/expedition-native.spec.ts`) passed inside the one
nine-route attempt, with the eight earlier routes and their seeds, budgets and victory assertions
unchanged. Against the engine's own publications it asserted: a starting loadout of `blade` and
`wand` (items 1 and 2) publishing no `magic` flag; the wand's bolt on a full-health sentinel as the
control, removing exactly 4 (wand 2 + `keen_edge` 2, observed `boss 5 -> 1`); the `ember_staff`
offer listed after `ashen_edge` at a published price of 6, describing the arc and previewing no
damage; the purchase through the existing `buyOffer` command with the wand's slot active, so the
blade kept item 1 while slot 1 published `kind: "ranged"`, `magic: true`, base `damage` 3, range
4, cadence 24, no modifier and the engine's item id; the HUD reading `Ember staff — magic, 3 dmg,
range 4` for that row and `melee` for the blade; a reconnect inside the window restoring the same
run, floor, balance and item with the offer still withdrawn; a floor change carrying the item with
an empty shop; and one floor-two boss bolt removing exactly 5 (staff 3 + `keen_edge` 2, observed
`16 -> 11`) with the ability never used. That route's own control hit and coin farming spend health
the reference walk does not, so it accepts either terminal phase; this run ended in defeat on floor
two after the measurement, and `Play again` reset to items 1 and 2 without the flag.

Two earlier attempts on this route set failed before that green run, and their console output was
overwritten by the reruns rather than kept as separate files, so their outcome comes from the
session handoff. The first full nine-route attempt passed eight and failed the magic route with a
null measurement because the floor boss died before the route reached its adjacent-only strike.
The isolated retry then failed at slot-1 selection because the shared `equip` helper pressed a
fixed three times and could lose one press. Both are test-driver assumptions about pacing and
selection, not engine behaviour; no engine, catalogue or wire source changed between the failed
and passing attempts. The driver corrections are additive: `equip` now waits for the published
`activeWeaponSlot`, and `play`/`firstBossHit` gained optional `slot` (0), `measureSlot` (the same
slot) and `pick` (the floor boss) arguments whose defaults leave the eight earlier routes on their
original weapon, target, seeds, budgets and heals. Route 8's last-offer assertion was retargeted
from `ashen_edge` alone to the exact pair `[ashen_edge, ember_staff]`, which is stricter, not
weaker. The isolated retry passed 1/1 in 9.8 s and the full rerun 9/9 in 1.2 m, both retries 0.

The magic slice's canonical replay state now includes the run-scoped weapon ledger, so its
1000-step trace is a new baseline by format, not a parity check: 946,337 bytes, SHA-256
`864eef8c…406c`, beside the dated pre-magic 924,933 bytes / `4001…f17de04`. That Windows file is
matched byte for byte by a core-only Linux rerun at this HEAD: WSL2 Ubuntu 20.04.6, GCC 9.4.0, the
same 1000 records, `--skip-generation-campaign`, exit 0 and "all checks passed", 946,337 bytes,
the same SHA-256 and `cmp` silent. The earlier Windows/WSL pair belongs to the pre-magic format
and does not carry over to the new one.

Limits: the bolt's arc target rule, its victim-only re-check (the caster's death does not cancel a
queued arc) and the ledger's refusal to re-sell a replaced weapon after a floor change are native
proofs, not browser measurements; the control (wand 4 on a 5-HP sentinel) and the measured bolt
(staff 5 on the 16-HP boss) are different targets; one attempt is not a stability claim; and no
Linux host build, benchmark or 10,000-floor campaign was run for this slice, though the core-only
Linux driver was rebuilt and its 1000-record trace matches Windows byte for byte.

### Implemented and validated

| Content | Shipped | Evidence |
| --- | ---: | --- |
| Playable characters | 2 (`wanderer`, `vanguard`) | `wanderer` is always selectable; `vanguard` is gated by the profile unlock a victory commits. The browser route proves locked selection, victory unlock, restart selection, 14 HP, blade only, no passive and a 4-damage hit |
| Distinct regular enemies | 2 (`sentinel`, `archer`) | sentinel: native and browser combat; archer: native predicate, range, wall and cadence tests over the real combat path, and the real-host five-floor route publishes it on floors 3-5 (roster presence, not browser line of sight) |
| Floor bosses | 1 (`warden`) | serves as the boss on every configured floor |
| Weapons | 4 (`blade`, `wand`, `ashen_edge`, `ember_staff`) | the two starting weapons have native and browser attack tests; `ashen_edge` is bought, rolled, carried and reset in the eighth real-host route (9-damage `blade_focus` hit observed) and in the scripted checks; `ember_staff` is bought into the active slot, carried and reset in the ninth route, which measured its 5-damage bolt |
| Magic weapons | 1 (`ember_staff`) | same active-slot purchase and one shared run-scoped ledger; v2 publishes the closed `ranged` kind plus `magic: true`; the ninth real-host route observes the purchase, the flag on the wire and in the HUD, the floor carry and a 5-damage bolt; the arc and the no-rebuy rule are native proofs |
| Rolled item modifiers | 1 item (`ashen_edge`: one of `whetted_edge` or `blade_focus`) | engine-side roll with locked native vectors; the real-host browser route measured the `blade_focus` branch, the scripted double covers both wire shapes, and `whetted_edge` has the native vector only; a controlled catalogue proves a definition's own modifiers are kept beside the roll (10 and 8 damage) |
| Passives | 2 (`keen_edge`, `focusing_lens`) | `keen_edge` is innate; the [passive item slice](#passive-item-slice-focusing_lens-verified-implementation-after-eda41e3) records the native and real-browser checks for `focusing_lens` |
| Permanent upgrades | 1 (`vigor`) | SQLite ledger, restart route |
| Character unlocks | 1 (`vanguard`) | profile victory commits it at ordinal 2 on the same run key as `vigor`; reused ledger, no schema change; native report and browser restart route |
| Floors per expedition | 2 to 5, boss on each | five-floor browser route |
| Shop offers | bandage 4, sharpen 5, hit echo 5, spiked vest 6, ashen_edge 6, focusing_lens 6, ember_staff 6 | bandage and sharpen are limited to once per shop window when available; the other offers are once per run |
| Pieces of armor | 1 (`spiked_vest`) | core purchase, damage, floor-carry and new-run reset checks reported in `.git/armor-native-report.txt`; real browser route passes in the 6/6 run below |
| Active abilities | 2 (`sunder`, `cleave`) | character-bound, no slot: `sunder` fixed 2 damage, Manhattan radius 2, 180 ticks on `wanderer`; `cleave` fixed 5 damage, Manhattan radius 1, 240 ticks on `vanguard`; native report and real browser routes 7 and 4 |

The catalogue also defines the `whetted_edge` and `blade_focus` modifiers and the `hit_echo` /
`death_backlash` triggers; `whetted_edge` and `blade_focus` are reachable through the one rolled
`ashen_edge` purchase. `focusing_lens` also installs `blade_focus`, and `hit_echo` has its own
shop offer. `vanguard` is the one actor gated by a permanent unlock. Characters carry their own
active abilities into the run.

### Not certified

* The 10,000-floor generation campaign is not rerun against the current milestone and is not
  certified again in this window. Historical campaign evidence exists and pre-dates this
  milestone (see [engine notes](../engine/CORE.md)); the native run above skips the campaign by
  flag, and per-floor reachability is checked only for generated expedition floors in the
  ordinary suites.
* The 1,000-action replay determinism criterion now has one arena tape: two independently
  constructed simulations agree at all 1000 steps on canonical Run/World/Entity/Loadout state,
  and three negative controls diverge as intended (see the replay section above). It is not a
  certification of generated-content replay: the floors are supplied arena fixtures, no profile
  is configured, and the four-participant run is coverage of the same tape, not a performance
  claim.
* Concurrency equivalence is only shown for the public `GameView` at 1, 2 and 4 participants in
  the benchmark fixture; internal cooldowns, pending intents and random streams are not
  compared, and the expedition itself runs with one worker in tests.
* The rolled weapon's real-host proof is one successful eight-route attempt with retries 0, not a
  stability claim. That attempt observed the `blade_focus` branch and its 9-damage hit; the
  `whetted_edge` 7-damage branch is not exercised in a browser here. The base-modifier fix
  `0a70e40` is proven by a controlled catalogue and the native suite, not by shipped content or a
  browser route.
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
* The archer's browser proof is roster presence on the initial floor 3-5 publications of one
  successful eight-route attempt, not a stability claim. Ranged line of sight, range and cadence
  come from the native suite over the real combat path and were not measured in the browser; the
  seed-28 walk remains health-tight by content, and its known wall-clock latency limit is
  unchanged.
* The magic weapon's browser proof is one successful nine-route attempt with retries 0, not a
  stability claim. That route measured the staff bolt once on the seed-2 floor-two boss and then
  lost that floor, which it accepts as a terminal phase. The control is the wand's 4 on a sentinel
  while the measured bolt is the staff's 5 on a 16-HP boss, and the bolt's arc target rule is only
  proven natively. Two earlier attempts failed first (8/9 with a null measurement, then an isolated
  slot-1 selection failure), both driver assumptions corrected in the helpers before the green run;
  no failing attempt reached a staff damage assertion.
* Performance figures are a comparison snapshot, not a certified target: no CPU pinning, no
  rich-effects fixture, and the scenario is still to be decided.

### Passive item slice (`focusing_lens`, verified implementation after eda41e3)

One purchasable passive, `focusing_lens` (catalogue `modifiers: ["blade_focus"]`, no
`damage_bonus`, price 6), is appended once to `Run::loadout.passives` and carries across
floors. Its installed modifier instance is owned by the item identity, like a weapon's, while
the character's innate `keen_edge` stays on the player. The v2 wire adds
`acquiredPassives: [{ itemId, definition }]`: always in a snapshot, in a delta only when the
whole array changed, omitted retains and `[]` clears it, an older v2 baseline without it reads
empty, and v1 never carries it. Reports: `.git/passive-native-report.txt` (core),
`.git/passive-ui-ready.txt` and `.git/passive-browser-report.txt` (frontend).

| Check | Command | Result |
| --- | --- | --- |
| Fresh configure and build (GCC 15.2.0, Ninja) | `cmake -S engine -B build/passive-core ...`, `cmake --build build/passive-core` | exit 0; log `.git/passive-native-build.log` |
| Engine suite, 10,000-floor campaign skipped | `dcdc_engine_tests --skip-generation-campaign` | exit 0, all checks passed |
| Native CTest without the campaign or the engine suite | `ctest --test-dir build/passive-core -E "campaign|dcdc_engine_tests"` | 7/7 passed in 35.7 s, exit 0 |
| Frontend typecheck | `npm --prefix frontend run typecheck` | exit 0 (log `.git/passive-ui-typecheck.log`, empty) |
| Scripted frontend suite | `npm --prefix frontend test` | 33/33 passed in 15.8 s, one worker, retries 0: 31 prior checks plus the new passive route and its unit check (log `.git/passive-ui-scripted.log`) |
| Frontend production build | `npm --prefix frontend run build` | exit 0, `tsc --noEmit` clean, Vite 7.3.8, 11 modules, 34.37 kB js + 6.47 kB css (log `.git/passive-ui-build.log`) |
| New native route alone | `npx playwright test --config playwright.expedition.config.ts -g "buys focusing_lens"`, retries 0 | exit 0, 1 passed in 8.9 s (log `.git/passive-native-route-targeted.log`) |
| Full native suite | same config, all ten routes, retries 0 | exit 0, 10/10 passed in 1.3 m, no failures, nothing retried (log `.git/passive-native-suite.log`) |

The loopback host check exposed a pre-existing race: its client cached the revision of the
snapshot instead of the newest publication it had read. The client now records the previous
publication, so the exact `baseRevision` assertion is deterministic; the assertion was not
relaxed.

The browser client decodes `acquiredPassives` strictly: a snapshot that omits the key (a v1 host
or an older v2 baseline) reads `[]`, a delta that omits it retains the baseline array, and a
published array replaces it, so `[]` clears the HUD. The `Passives` block renders the published
`itemId` and definition only (`Focusing lens · Item 3`), never an innate passive and never a
recomputed effect, and it stays hidden when the host publishes no v2 loadout or economy. These
are scripted-double results (`tests/test-peer.ts` over `tests/host-sim.ts`): they prove wire
decoding, retention semantics and HUD text, not the engine's purchase or damage rule.

The extra offer changed one preserved native expectation, deliberately and narrowly: the eighth
route's shop tail was `offers.slice(-2) == [ashen_edge, ember_staff]` and is now
`offers.slice(-3) == [ashen_edge, focusing_lens, ember_staff]`, the engine's real order for an
unbought window. The assertion is not loosened (no subset or subsequence check), the ninth
route's "magic weapon last" check still holds, and all nine preserved routes passed in the same
full attempt.

On the real engine (seed 2, host `build/passive-core/dcdc_host.exe`, sha256 `9d7e6e36…134f50`)
the tenth route measured: the control blade hit removed 5 from the floor-one boss (16 to 11), the
run earned the difference to 6 coins on that floor, the accepted purchase published one acquired
item with an id above 2 while `weapons` kept ids `[1, 2]`, spent the price and withdrew the
offer; a reconnect kept run, floor, balance and item, the floor change carried it, and a new run
published `[]` with 0 coins. The first floor-two boss hit then removed exactly 7
(`floor((3 + 2) × 3/2)`) with no other bonus bought, so the lens was counted once on the melee
root in a live run.

Scope and limits: the captured `contracts/expedition-v2.json` entries publish
`acquiredPassives: []` because those captures predate the purchase and never buy it, so parity
with the trace is an empty-inventory claim only, and the 1000-tape parity argument holds only
while those choices leave `loadout.passives` empty. The once-per-run rule, item-id ownership and
the single 3/2 gather across weapon roots rest on the core's native tests, and the browser route
proves one purchase in a live run; neither is a stability claim. The native finish is one
isolated pass plus one full ten-route attempt. The 10,000-floor generation campaign, benchmark
and manual visual review were not run for this slice.

Final follow-up evidence (`.git/passive-last-checks.txt` and
`.git/passive-validation-report.txt`) closes the remaining test gaps:

* A funded duplicate purchase with six coins, an open shop and a live player is rejected
  without changing the balance, acquired item or item/effect allocators. The unfunded case
  remains covered separately.
* The focused engine suite passed on Windows (GCC 15.2) and WSL/Linux (GCC 9.4). Both exported
  946,337-byte traces with 1000 records, SHA-256
  `864eef8c078e01092727f6fa562adfad7b4cc8c71b91fd2702217f33a7b1406c`.
  This confirms the unchanged empty-passive tape, not replay coverage of a lens purchase.
* The separately executed effects campaign passed all 1000 generated/reference/production
  comparisons after correcting DLL search order to put MSYS2 first. The earlier launch failed
  from DLL shadowing; the test binary was unchanged. This is separate from the 7/7 CTest run.
* The host expedition check passed its one targeted follow-up in 6.13 seconds. An earlier
  floor-two defeat remains recorded as a timing-sensitive result; this pass is not a
  stability certificate.
* The metaprogression tests built and passed on Linux after adding the missing POSIX
  `unistd.h` include, without a forced compiler include.

Linux validation used one Windows/WSL environment pair on one physical machine, existing
staged headers (SQLite 3.52) and the system SQLite 3.31 runtime. The replay tape has no profile;
profile behavior is exercised by the separate native cases. No Linux host or network
concurrency certification is claimed.

### Build-choice and loot slice (2026-11-30)

The one-item build-choice slice was verified on this working tree without rerunning the
five-floor route, the full browser suite or the generation campaign:

* `dcdc_engine_tests.exe --skip-generation-campaign` passed, including the four new focused
  cases: the seeded drop is reproducible from the run seed and carries no item identity, a
  pickup on its tile allocates the next identity and equips `duelist_coat`/`rare`, a `vanguard`
  is refused with the drop, the worn vest and the allocator unchanged, and collecting the coat
  after buying `spiked_vest` replaces the body item and changes the next-floor blade hit from 11
  to 9 remaining boss HP (the control hit removes 5, the coat's 3/2 makes 7, and the vest's +1 is
  gone).
* `dcdc_host_tests.exe` passed, including a loot snapshot with its tier and character list, a
  no-loot floor omitting the field, a v1 snapshot without it, a pickup delta with an explicit
  `loot: null` plus the rare `armor`, and `pickUpLoot` decoding on v2.
* `npm --prefix frontend run typecheck` passed.
* The one focused real-host route (`npx playwright test --config playwright.expedition.config.ts
  -g "collects the seeded rare drop"`) passed in 6.7 s: it read the drop from the wire, walked to
  the tile, pressed `G`, and checked the authoritative item identity, `rare` tier, cleared drop,
  HUD armor row/tier and the hidden loot block.

Limits: the drop's rarity is presentation only and the catalogue modifier stays the whole
stat; the slice proves one drop and one replacement, not a loot or rarity framework. No visual
review, full suite, stability claim or five-floor rerun was performed for it.

### Five-floor real-browser acceptance, tactical comparison (2026-11-30)

The five-floor browser route (`plays five configured floors`, seed 28, `retries: 0`, host
`build/vertical-native/dcdc_host.exe`, port 8791) is still open. The reference walk keeps its
fight-enabled baseline (`fight: true`, Sunder/ranged during the walk); no test tactic or engine
rule from these attempts is kept.

Baseline measurement (focused run, `build/ff-baseline.log`): floors one to four were cleared and
floor five was entered at 6 HP against 8 enemies. The warden fell to 7 of 16 HP while the player
dropped to 1 HP and died at tick 1095 with all seven regulars still alive; the Ascendant never
spawned.

Concrete first tactical difference at the floor-five approach: the winning native pilot
(`drive_expedition`, seed 28, 738 ticks) issues one `AttackAt` per simulation tick against the
adjacent lowest-id enemy while holding a BFS step toward the boss tile, so each attack resolves on
the first cadence tick the engine allows. The browser pilot decides once per publication (up to
three ticks of engine time) and must round-trip a keyboard press before the engine acts, so it
takes roughly 3-5 HP of avoidable damage per floor and reaches the fifth warden with no margin.

Two health-preserving deviations were tried and reverted because both lost earlier: clearing a
floor's regulars before its boss (floor five entered at 4 HP, dead tick 1195) and wand-first shots
at published range (dead on floor two, tick 526).

Remaining action: a publication-driven combat loop that keeps the attack intent queued across the
weapon cooldown without leaving the walk (or the native 738-tick route replayed at tick pace),
then the two no-retry runs and the restart profile check.
