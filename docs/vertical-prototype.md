# Vertical prototype plan

The playable baseline is `main` at `dd02ec2`. It already runs a two- to five-floor expedition in the browser using the native host. The next milestone is one complete five-floor run that demonstrates every agreed gameplay system through the layers that own it. Use a small set of representative content. The production catalogue minimums remain in [Design and scope](design.md), and individual defects and checks live in the [TODO](../TODO.md).

## Proposed prototype scope

- Use five generated floors, with a floor boss on each and a distinct final encounter reached after the fifth floor boss. Reuse existing floor-boss content where possible. Prototype the two encounters on floor five before changing the supported floor count.
- Keep Wanderer and Vanguard as the two contrasting builds. Demonstrate melee, ranged and magic combat, two weapons where allowed, the character ability, one equipped armor choice, passive accumulation and an effect interaction that changes a combat outcome.
- Keep the post-boss shop. Add one deterministic loot drop and pickup, two visible rarity tiers, an alternative body armor piece and one demonstrable character equipment restriction. Use the existing content catalogue, item identities and damage resolver for both shop and loot acquisition.
- Keep direct-hit combat and the staff arc. Add one travelling projectile to exercise the projectile path described in the architecture. The engine owns its lifetime, motion, wall collision and hit resolution. The browser draws its published state. A moving target can dodge it before impact.
- Retain local single-player operation and the SQLite profile for permanent rewards. Resolve whether a reward pending after a failed write must survive host exit. Active expeditions remain in memory, so reconnect concerns the same running host.

## Milestones and acceptance

Apply the [testing policy](verification.md#testing-policy) to each milestone. Focused native,
host and browser cases gate changes. Record the full browser playthrough separately as a smoke
and playability check.

| Milestone | Work and owners | Acceptance |
| --- | --- | --- |
| 1. Reliable control and reconnect | Exercise authoritative progress, keyboard intents and reconnect near a controlled state. Keep the fixed-floor fixture and the native and browser entry points. | A short check interrupts a moving session, preserves its run and position, clears stale input and accepts fresh commands after a new baseline. |
| 2. Floor progression and final encounter | In `content`, `dungeon`, `world`, `enemies`, `run` and `simulation`, define the floor roster and boss progression. Share the reachability checks between generation and fallback. Add one distinct final-boss behavior with a browser-visible cue. Keep final victory and rewards gated by that encounter. | The native generated-floor route reaches the fifth floor. Focused cases prove both boss transitions, defeat, one-time reward eligibility, host publication and the browser cue. |
| 3. Build choice and combat | In `content`, `equipment`, `run`, `combat` and `effects`, implement the rarity, acquisition and equip rules with shared item and modifier instances. Use the world and tick loop for one travelling projectile and the effects resolver for its hit. Publish the required v2 state and show equipment choices in the HUD. | Two builds take different equipment decisions that produce different combat outcomes. Native checks cover seeded acquisition, invalid equipment, duplicate pickup, and projectile hit, miss and wall collision. The browser verifies a drop, shop purchase, armor replacement, passive carry and a visible projectile. |
| 4. Complete browser and profile loop | In the native host, protocol, Canvas client, and `metaprogression`, integrate reconnect, the last-floor presentation, victory and defeat, and restart with the same SQLite profile. Cover failed writes and duplicate reward delivery according to the chosen durability rule. | In controlled cases, reconnect preserves the published run state. The actual host restart exposes Vanguard and applies exactly one new Vigor level. The browser renders victory, defeat and selection and sends the Play Again intent. |
| 5. Reproducible prototype gate | Run the focused native, scripted-browser and real-host cases. Record generation, replay, effects and performance evidence with the tested revision, environment and seeds. | Run the 10,000-floor generation campaign. Compare canonical state after each step on generated runs across 1, 2 and 4 participants and retain a cross-platform replay artifact. Run the effects campaign with representative full-simulation build cases. Measure approximately 100 active entities against the agreed 16 ms statistic. Run focused cases without retries and record the five-floor smoke or manual playthrough separately. |

## Decisions before the affected milestones

| Decision | Proposed default |
| --- | --- |
| Final encounter placement | Second encounter on floor five. Decide the trigger and whether the player gets a breather or supplies between encounters before changing run progression. |
| Early loot and rarity | One drop source, one pickup rule, two rarity labels and one meaningful equipment choice. Let rarity communicate a content distinction and keep the actual stats and modifiers authoritative. |
| Equipment restriction | Exercise one catalogue-defined rule with Wanderer and Vanguard. The engine decides and the browser shows the reason an item cannot be equipped. |
| Projectile behavior | Give one ranged enemy a telegraphed shot with fixed speed and lifetime. Keep existing weapon and archer attacks on their current paths. |
| Failed SQLite write at exit | Document the current in-process retry behavior. Add durable pending delivery only if the prototype requires recovery across host exit. |
| Replay and performance sign-off | Agree on the generated replay corpus and the representative performance fixture before running the gate. The full-game replay criterion calls for 1,000 action sequences. Record how many the prototype actually covers. |

## Delivery order

Use the focused cases to verify floor progression and the build-choice slice independently. Coordinate `run`, simulation views and the v2 wire contract before concurrent implementation. Integrate both slices before verifying the browser and profile loop. Keep the fixed-floor fixture as a small contract regression and the generated expeditions as broad smoke paths.

The prototype's implementation gate closes when focused cases and reproducible checks cover the declared scope on one revision. Record the tested revision and outcomes in [verification](verification.md), together with the separate five-floor playability result. The full catalogue, production balance and remaining full-game acceptance work follow this milestone.
