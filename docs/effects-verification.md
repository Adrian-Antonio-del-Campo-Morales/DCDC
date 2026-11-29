# Effects verification

The effects suite checks the policy in `engine/include/effects.hpp` and
`engine/include/content.hpp` through an independent reference, hand-calculated cases,
a 1,000-combination campaign and real Simulation integration.

| File | Purpose |
| --- | --- |
| `engine/tests/effects_tests.cpp` | Reference, hand cases, production adapter and integration |
| `engine/tests/synergy_campaign.cpp` | Generator and independent arithmetic/path expectations |
| `engine/effects-tests.cmake` | Three disjoint CTest entries |
| `.git/effects-test-report.txt` | Final execution evidence and limits |

## Semantics and hand checks

Flats apply once before multipliers. Multipliers apply in ascending instance ID order,
with integer truncation toward zero after each multiplication/division and one final clamp.
For base 5 plus flat 2, instance 10 times 1/2 then instance 20 times 3 gives 9;
reversing the input vector still gives 9, while swapping instance IDs gives 10.
Base 5 times 3/2 twice gives 10; the incorrect single-rounding result is 11.
The reference checks bounded arithmetic and positive denominators and uses the same 10^15
intermediate magnitude bound as production, so it rejects exactly what production rejects.
A hand case covers the bound with independent powers of ten: a valid 10^12 intermediate is
accepted, exactly 10^15 is accepted, and 2 * 10^15 is rejected with the offending multiplier
and the root named in the provenance.

Each operation matches attacker hit_dealt and victim hit_taken triggers in stable instance
order; a positive-to-zero transition also matches defeat_dealt/defeat_taken once.
Zero damage still matches; dead targets are skipped. Children belong to their trigger owner,
address event_source or event_target and use fixed damage without root modifiers.
One FIFO resolves all hit and defeat children matching one outcome in a single global
ascending instance-ID order, regardless of event type. Each trigger fires once per causal
path. The root and skipped operations count toward the 256-operation cap; operation 257
fails before processing and reports root/trigger provenance.

Hand cases cover flat order, per-step truncation, the 10^15 arithmetic bound, stable source
order, clamp, zero damage,
zero damage at 1 HP, dealt/taken merging, FIFO siblings, independent causal branches,
cycles, secondary kills, one defeat per entity, actual versus requested damage, dead skips,
simultaneous player/boss transitions, global cross-event sibling order, exactly 256 operations and failure before 257.
Each hand case compares the actual production operation sequence, roles, instance and
definition provenance, requested/applied damage, defeat/skip flags, count and final HP.

## The 1,000-combination campaign

Every generated case is a two-actor non-lethal duel. Root base damage varies 0..20,
flat bonus -3..7, 0..2 flat instances (-6..6), 0..3 multiplier instances selected from
{1/2, 2/3, 1, 3/2, 2, 3, 5/4}, and 1..3 attacker hit_dealt/event_target triggers
with fixed damage 0..30. Both actors start at 1,000,000 HP.

Semantic deduplication uses operation count, root damage and every trigger's damage;
seed/name changes or equivalent modifier expressions cannot inflate the case count.
Expected arithmetic uses a separate insertion sort and expression, sharing no damage
helper with the reference resolver. Trigger expectations count ordered sequences without
repeated instances: for N triggers, S(N) = sum(P(N,k), k=0..N). Each particular trigger
ends e(N) = sum(P(N-1,k), k=0..N-1) sequences. Thus operations = S(N) and total target
damage = root damage + e(N) * sum(trigger damage). Each trigger's firing count is checked.
The production adapter executes every case, using actual installation functions, and
compares all operations and final HP. Missing production support fails acceptance.

`--case <index>` reproduces the same earlier seed/dedup history. `--seed <number>` rebuilds
the reported seed directly. `--campaign --reference-only` explicitly prints NOT acceptance.
Those paths were preserved but not re-executed in the final focused run.

## Production integration

Temporary JSON catalogues are loaded by the real loader; shared `data/` is untouched.
The test creates and removes only its fixture file and empty directory in the build working
directory. The internal arena factory is test support, not a new public API.

* Simulation clears floor 1, then kills the final-floor boss whose defeat backlash kills
  the player. It requires defeat, zero player HP, both bodies removed and no exit.
* Actual start_run/advance_floor instances prove player trigger/modifier, weapon modifier
  and passive modifier IDs survive unchanged. New enemy entity/effect IDs advance
  monotonically, retain their owners and do not reuse prior IDs.
* A five-trigger catalogue forces the root cap. Simulation reports root/trigger provenance,
  aborts before enemy combat despite a living player, ignores later gameplay commands,
  accepts ReturnToSelection and starts a fresh running expedition.

## Recorded decisions

* **Content failure is a defeat with the reason on stderr.** When resolution fails
  (arithmetic overflow, non-positive denominator, 256-operation limit), Simulation writes
  `dcdc effects: ...` with root and trigger provenance to stderr and ends the run in
  `Phase::defeat` without finalizing. The player entity keeps its positive health, the world
  keeps its bodies and the client renders the ordinary "The wanderer fell on floor N"
  defeat, because the wire protocol has no failure-reason carrier. That shape is intentional
  until the protocol carries a distinct error state; the integration gate asserts exactly it:
  defeat, player health still 10, two bodies, no exit, later gameplay commands ignored,
  ReturnToSelection and a fresh expedition still work.
* **Repeated references install independent instances.** A weapon, actor or passive list may
  name one definition twice; installation creates one instance per occurrence, each with its
  own monotonic instance ID, so the effect applies twice and both entries count against the
  eight-slot limit. Validation rejects unknown references but not repeats. This is the
  smallest behaviour and it is documented in `data/README.md`; validation was not tightened.
* **A modifier-only passive is representable.** A passive's `damage_bonus` is optional and
  defaults to 0 (range 0..20), so a passive may carry only `modifiers`. This widening is
  intentional; the shipped catalogue defines no passive modifiers and is unaffected.

## Build and results

Include `engine/effects-tests.cmake` after dcdc_core exists (already done by core.cmake).
The snippet enables production, adds the internal arena include path and registers
three disjoint entries: hand, campaign and integration. The 1,000 cases run once. All three
entries set `WORKING_DIRECTORY` to the build directory, so the integration gate always writes
and removes its relative temporary catalogue there; a failed fixture write removes it too.

Final execution on 2026-11-28: MSYS2 GCC 15.2, Ninja, Release,
C:/msys64/mingw64/bin on PATH and C:/msys64/mingw64 as CMAKE_PREFIX_PATH.

```text
cmake --build build/effects-final-validation/out --target dcdc_effects_tests
Incremental build after ordering correction succeeded, exit 0 (6/6; final expectation fix 2/2)
ctest --test-dir build/effects-final-validation/out -R "^dcdc_effects_(hand|campaign|integration)$" --output-on-failure -V
hand: PASS (0.06 s)
campaign: PASS (0.02 s)
integration: PASS (0.02 s)
3/3 passed, exit 0, total 0.10 s
1000 generated, 1000 reference-compared, 1000 production-compared, 0 failed
8047 operations; at most 16 per root; 735 multiplier cases;
66 zero-damage triggers; 78 roots clamped to zero
```

## Limits

The generated campaign uses non-lethal hit_dealt/event_target triggers; other event roles,
defeats, cycles, skips and the cap are hand cases. Integration uses controlled JSON,
one worker and no profile database. No full engine suite, browser, host, 10,000-floor
campaign or benchmark was run.

## Cross-event ordering correction

The former implementation sorted hit and defeat groups separately, placing every hit child
before every defeat child. This violated global source order for siblings. Production now
gathers all matching events before sorting once. The independent reference follows the same
policy without using the production helper. A hand-calculated regression kills actor 2,
whose defeat_taken instance 1 damages living actor 1 for 2, before actor 1's hit_dealt
instance 2 damages itself for 1. Expected operation IDs are 0, 1, 2; final HP is 0/7.
The first child runs even though its owner is already dead. The old event-priority policy
would produce IDs 0, 2, 1, so this assertion distinguishes the bug directly.

## Final review corrections (2026-11-29)

Owner-side corrections from `.git/effects-peer-review-report.txt`; production, content and
other owners' files were not changed.

* The reference bound is aligned to production at 10^15 and the hand case above was added
  (`engine/tests/effects_tests.cpp`, `kMaxMagnitude`).
* The unused `void resolve_effects(World&, const Hit&, int)` shim is gone; the only entry point
  is the `EffectResolution` overload, so no caller can discard a content failure. No tracked
  caller existed before the removal.
* Repeats, modifier-only passives and the content-abort-as-defeat decision are recorded above
  and in `data/README.md`; none of them changed behaviour.
* The three CTest entries set `WORKING_DIRECTORY`, and a failed temporary-catalogue write
  removes the fixture.

Focused rerun on 2026-11-29, MSYS2 GCC 15.2, Ninja, Release, `build/effects-supervised`:

```text
cmake --build build/effects-supervised                        exit 0 (11/11, every target)
dcdc_engine_tests.exe --skip-generation-campaign              exit 0, "all checks passed", "campaign skipped"
ctest -R "^dcdc_effects_(hand|campaign|integration)$"         3/3 passed, exit 0
  hand 0.05 s, campaign 0.02 s, integration 0.01 s
  1000 generated, 1000 reference-compared, 1000 production-compared, 0 failed
  8047 operations; at most 16 per root
```

The earlier 8/8 host ledger capture and 3/3 browser results were not rerun because their
sources are unchanged, and the 10,000-floor campaign and benchmark were outside this run.
