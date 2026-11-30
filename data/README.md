# Game content

JSON files in this directory define character and enemy attributes, weapon and body armor stats, and the damage modifiers and triggers the engine installs on actors. `catalogue.json` is the only file here today; it defines the two active character abilities alongside the actors, weapons and effects.

The engine content module reads these shared definitions when preparing a run. Equipment and combat use their values alongside the current loadout of each character. Permanent unlocks and upgrade levels are kept by the engine's metaprogression module in a SQLite profile; only an expedition run configured with `SimulationConfig::profile_path` (the host's `--profile <path>` flag) opens it, while a host without the flag and the fixture scenario never read or write it. A victory with a profile commits the `vigor` upgrade and unlocks the `vanguard` character, which is then selectable after `returnToSelection` or a restart. Coins, shop offers and prices, and the `vigor`/`vanguard` victory reward IDs are engine constants in `engine/include/run.hpp` and `engine/src/simulation.cpp`; this directory supplies the damage each stored upgrade level is worth and the character definitions selection publishes.

## Catalogue format

`engine/src/content.cpp` reads `catalogue.json` from the directory named by `SimulationConfig::content_directory`:

```json
{
  "version": 1,
  "modifiers": [
    { "id": "blade_focus", "kind": "multiplier", "numerator": 3, "denominator": 2 },
    { "id": "spiked_plate", "kind": "flat", "flat": 1 },
    { "id": "whetted_edge", "kind": "flat", "flat": 1 }
  ],
  "triggers": [
    { "id": "hit_echo", "event": "hit_dealt", "target": "event_target", "damage": 1 },
    { "id": "death_backlash", "event": "defeat_taken", "target": "event_source", "damage": 2 }
  ],
  "weapons": [
    { "id": "blade", "kind": "melee", "damage": 3, "range": 1, "cooldown_ticks": 12 },
    { "id": "wand", "kind": "ranged", "damage": 2, "range": 5, "cooldown_ticks": 18 },
    { "id": "ashen_edge", "kind": "melee", "damage": 4, "range": 1, "cooldown_ticks": 12,
      "roll_pool": ["whetted_edge", "blade_focus"] }
  ],
  "passives": [
    { "id": "keen_edge", "damage_bonus": 2 }
  ],
  "armor": [
    { "id": "spiked_vest", "rarity": "common", "modifiers": ["spiked_plate"] },
    { "id": "duelist_coat", "rarity": "rare", "characters": ["wanderer"],
      "modifiers": ["blade_focus"] }
  ],
  "abilities": [
    { "id": "sunder", "damage": 2, "radius": 2, "cooldown_ticks": 180 }
  ],
  "upgrades": [
    { "id": "vigor", "damage_bonus_per_level": 1 }
  ],
  "actors": [
    { "id": "wanderer", "kind": "player", "initial_hp": 10,
      "weapons": ["blade", "wand"], "passives": ["keen_edge"], "ability": "sunder" },
    { "id": "vanguard", "kind": "player", "initial_hp": 14,
      "weapons": ["blade"], "unlock": "vanguard" },
    { "id": "sentinel", "kind": "enemy", "initial_hp": 5, "attack_damage": 1,
      "attack_range": 1, "attack_cooldown_ticks": 60 },
    { "id": "archer", "kind": "enemy", "initial_hp": 4, "attack_damage": 1,
      "attack_range": 4, "attack_cooldown_ticks": 120 },
    { "id": "slinger", "kind": "enemy", "initial_hp": 4, "attack_damage": 1,
      "attack_range": 4, "attack_cooldown_ticks": 150,
      "projectile": { "telegraph_ticks": 30, "lifetime_ticks": 8 } },
    { "id": "warden", "kind": "enemy", "initial_hp": 16, "attack_damage": 2,
      "attack_range": 1, "attack_cooldown_ticks": 45 }
  ]
}
```

* `version` is optional and must be `1`.
* `modifiers` is an optional array of damage modifier definitions.
  * `kind` is `flat` or `multiplier`.
  * A `flat` modifier has `flat` (−100 to 100). Flat adjustments are summed before any multiplier.
  * A `multiplier` modifier has `numerator` (0 to 100) and `denominator` (1 to 100). The order of the multipliers is the order of the runtime instances, which is ascending instance ID; each step multiplies before dividing and truncates toward zero.
* `triggers` is an optional array of fixed-damage trigger definitions.
  * `event` is `hit_dealt`, `hit_taken`, `defeat_dealt` or `defeat_taken`, read from the actor that owns the trigger: damage it dealt or took, or the positive-to-zero transition it caused or suffered.
  * `target` is `event_source` or `event_target`: the attacker or the victim of the event that fired the trigger.
  * `damage` is 0 to 100. It is a fixed value and never re-applies weapon, passive, sharpen or profile bonuses. Zero still matches, resolves, and fires further triggers, but removes no health.
* `weapons` is an optional array of weapon definitions. Fields are `id`, `kind` (`melee`, `ranged` or `magic`), `damage` (1 to 100), `range` (1 to 24, exactly 1 for melee and validated like `ranged` for magic), `cooldown_ticks` (1 to 600), the number of ticks until the weapon may attack again, and optional `modifiers` (up to eight IDs). A `magic` weapon casts along the ranged geometry and then arcs once to the nearest other live enemy within two Manhattan tiles of the primary, ignoring walls and excluding the caster; its range uses the same bound as `ranged`, and the kind changes only the combat behaviour. A weapon's modifier instances apply only while it is the active weapon. Optional `roll_pool` holds 1 to 4 distinct modifier IDs: a weapon sold as a rolled item takes exactly one of them when it is bought. An empty pool, a duplicate entry and an unresolved ID are rejected at load; a weapon without the field behaves as before. A purchase keeps the definition's own `modifiers` and appends the rolled entry, so a definition may name the same modifier in both lists and then contributes two independent instances.
* `passives` is an optional array of passive definitions. Fields are `id`, optional `damage_bonus` (0 to 20, a flat bonus added to every attack by an actor holding it), and optional `modifiers` (up to eight IDs). Omitting `damage_bonus` means 0, so a passive may carry only modifiers. A character's passive modifier instances are installed on the player when the run starts and survive a floor change. The shop's one passive offer appends a passive item with a run-local identity and installs its instances once, owned by that item identity like a weapon's, so the acquisition is one item and never a replacement.
* `armor` is an optional array of body armor definitions. Fields are `id`, optional `modifiers` (up to eight IDs), optional `rarity` (`common` or `rare`, default `common`) and optional `characters` (a non-empty list of defined player IDs; absent or empty means every character may wear it). An armor entry has no stat outside the shared modifier path: the equipped body item contributes those modifier instances to every player weapon hit. The run has one body slot and starts unarmored. The shop offers `spiked_vest` (six coins, once per run, auto-equipped); it never offers the drop. Floor one instead places one seeded `duelist_coat` on a reachable, unoccupied tile drawn from the run seed and publishes it without an item identity. A pickup on that tile equips the drop, replacing the current body item and its instances and allocating the next run-local item ID; a character outside `characters` is refused and keeps both the drop and the equipment. Modifier instances are owned by the player's actor ID, like the shop path. `rarity` is presentation only and never changes damage; the modifier is the only stat. IDs are unique within `armor`; unknown modifier references, unknown fields, duplicate armor IDs, an unknown rarity and an undefined character are rejected at load.
* `abilities` is an optional array of active character abilities. Fields are `id`, `damage` (1 to 100), `radius` (1 to 3 Manhattan tiles) and `cooldown_ticks` (1 to 600). An ability is independent of the weapon: using it deals exactly `damage` to every live enemy within `radius` tiles, diagonals included, with no weapon, passive, sharpen, profile or armor bonus. Each use is one root hit per target in ascending entity ID, so the `hit_dealt`, `hit_taken`, `defeat_dealt` and `defeat_taken` triggers of the actors still fire, and defeat coins and the exit finalize exactly as for a weapon hit. The cooldown starts when the ability resolves and is reset by a floor transition and a new run. IDs are unique within `abilities`; unknown references and duplicate IDs are rejected at load.
* `upgrades` is an optional array of permanent upgrade definitions. Fields are `id` and `damage_bonus_per_level` (1 to 20), the attack damage added per stored level of that upgrade in a profile. IDs are unique within `upgrades`; a profile level for an upgrade ID this file does not define adds nothing.
* `actors` is required and holds every actor definition. Common fields are `id`, `kind`, `initial_hp` (1 to 100000), and optional `triggers` and `modifiers` (up to eight IDs each). Every actor installs those instances once when it enters the world; a player keeps them across floors. A list may name the same definition more than once: every occurrence installs its own independent instance with its own instance ID, so the effect applies once per occurrence and each entry uses one of the eight slots.
* A `player` actor adds `weapons` (one or two weapon IDs, in slot order), optional `passives` (up to eight IDs), optional `unlock` (a player character ID the loaded profile must contain before this character is listed or selectable) and optional `ability` (one ability ID, independent of the loadout). The reference `wanderer` declares no `unlock` and declares `sunder`; `vanguard` declares `vanguard`, so a profile victory that commits that unlock makes it available, and it declares `cleave`. `unlock` must resolve to a defined player actor and is rejected on enemies; `ability` must resolve to a defined ability and is rejected on enemies; enemy-only fields are rejected on players.
* An `enemy` actor adds `attack_damage` (1 to 100), `attack_range` (1 to 24), `attack_cooldown_ticks` (1 to 600) and the optional `projectile` behavior. Player-only fields are rejected on enemies. Every generated expedition floor places its regular enemies beside room centres: the shipped `sentinel` (5 HP, 1 damage, range 1, 60 ticks) on floors 1 and 2, and from floor 3 index 2 is the travelling-shot `slinger` (4 HP, 1 damage, range 4, 150 ticks, 30-tick telegraph, 8-tick lifetime), every odd index is the direct-strike `archer` (4 HP, 1 damage, range 4, 120 ticks) and the other even indexes stay sentinels. From floor 3 every accepted floor, fallback layout included, therefore carries at least one archer and one slinger: when no odd spawn index could be placed, the generator turns one already placed regular into the archer without moving it. A default two-floor run therefore meets sentinels only; a three- or four-floor configured run meets the slinger on its third floor. An enemy strikes along one cardinal ray within its `attack_range`, and every tile strictly between the two actors must be open; a range-1 enemy has no between tile. The ray tests only the wall grid, so a shot can pass over another enemy on the line; a ranged player attack still stops at the first live enemy. The floor boss is the `warden` (16 HP, 2 damage, range 1, 45 ticks).
* An enemy `projectile` is an optional object with exactly `telegraph_ticks` (0 to 600) and `lifetime_ticks` (1 to 600); both are whole ticks. It changes the ranged attack behavior, not the damage: the bolt keeps `attack_damage`, fires on a clear cardinal ray within `attack_range`, starts on the shooter's tile, stays visible and motionless for `telegraph_ticks`, then moves exactly one tile per tick for up to `lifetime_ticks` moves. It stops on the first solid tile, never homes, and only checks the player, so leaving the line before impact is a dodge. The impact uses the shared effects resolver with the modifiers captured at fire time. Only enemies may declare it; a missing field keeps the old direct strike, so the shipped `archer` is unchanged.
* `id` is a stable string of lowercase letters, digits, `_` and `-`, starting with a letter, at most 64 characters.
* At least one `player` definition is required; only player definitions can be selected, and an actor declaring `unlock` is selectable only while the profile holds that unlock.
* Unknown fields, duplicate definition IDs, unresolved weapon, passive, modifier or trigger references, malformed JSON and type errors are rejected at startup; repeated references inside one list are accepted and install one instance each (see `actors`). The message names the file, the definition and the failing field, for example `data/catalogue.json: actors[1].initial_hp: expected an integer`.

## Shipped effects and catalogue examples

The top-level effect definitions include:

* `blade_focus` multiplies root damage by `3/2`, truncating toward zero at that step.
* `whetted_edge` adds one flat point of damage; it is one of the two `ashen_edge` roll entries.
* `hit_echo` adds a fixed one-damage hit against the victim of a `hit_dealt` event.
* `death_backlash` deals two fixed damage to the killer when its owner suffers a defeat
  (`defeat_taken`, targeting `event_source`).

The starting loadouts do not attach any of these effects. Wanderer starts with the innate `keen_edge` passive, and Vanguard is the unlock-gated character. The shop adds the acquisition paths below.

The shipped body armors are real content, not unused examples. `spiked_vest` is `common`, references
the flat `spiked_plate` modifier (+1 damage), costs six coins in the inter-floor shop and is
once per run. `duelist_coat` is `rare`, is restricted to `wanderer`, and references the existing
`blade_focus` 3/2 multiplier; floor one's seeded drop is this coat. With the starting blade (3)
and `keen_edge` (2), the vest makes the same hit remove 6 instead of 5, and collecting the coat
replaces it so the hit becomes floor((3 + 2) * 3/2) = 7.

The two shipped purchasable weapons are real content, and both replace the weapon in the ACTIVE
slot, so the player's existing weapon selection decides which one is traded. `ashen_edge`
(melee, base damage 4, price six coins) carries its definition's own `modifiers` plus exactly
one modifier rolled from its `roll_pool`: the flat `whetted_edge` (+1) or the multiplier
`blade_focus` (3/2). `ember_staff` (magic, base damage 3, range 4, 24-tick cadence, price six
coins) declares no `roll_pool`, so its purchase installs the definition's own modifiers and
rolls nothing. The roll is resolved once at purchase from the run seed and the allocated item ID
with the documented splitmix64 formula, so it is reproducible and unchanged by a reconnect or a
floor change; the result reaches the player only through the published weapon record after the
purchase. One run-scoped purchased-weapon ledger is shared by both weapon offers and is never
cleared by a floor transition, so each can be acquired once per run and a replaced weapon is never
re-offered or rerolled; a new run restores them and the starting loadout. The replaced weapon
leaves with its modifier instances.

The shop sells `hit_echo` for five coins and `focusing_lens` for six, each once per run.
`hit_echo` installs a trigger on the player. `focusing_lens` adds a passive item with one
`blade_focus` modifier, retained across floors and discarded at the start of a new run.
`death_backlash` is exercised by controlled tests. The expedition has no item drops.

The two shipped active abilities are real content. `sunder` deals exactly 2 damage to every
live enemy within Manhattan radius 2 of the caster, including diagonals, on a 180-tick cooldown
that is independent of the active weapon, and only `wanderer` declares it. `cleave` deals
exactly 5 damage to every live enemy within Manhattan radius 1 - the four cardinal neighbours;
diagonals and distance 2 stay outside - on a 240-tick cooldown, and only `vanguard` declares
it: a close-quarters burst, deliberately distinct from the wanderer's wider, weaker pulse.
Both are manual actions with no shop, pickup or slot.

Real Simulation integration was checked using controlled catalogues in the core owner's
recorded probe (multiplier, retaliation, defeat backlash, defeat precedence and work-cap
failure). The independent effects suite separately reports 1,000 combinations compared with
the production resolver; its hand cases cover lethal and queue-boundary behavior, and its
permanent controlled-JSON integration target covers final-floor defeat precedence, retained
instance IDs and cap-abort recovery. See [verification](../docs/verification.md) for the runs and their scope.
