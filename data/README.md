# Game content

JSON files in this directory define character and enemy attributes and equipment stats. `catalogue.json` is the only file here today; abilities and effects arrive with a later milestone and will bring their own parameters.

The engine content module reads these shared definitions when preparing a run. Equipment and combat use their values alongside the current loadout of each character. Permanent player upgrades will live in SQLite in a later milestone; nothing in this milestone opens that database.

## Catalogue format

`engine/src/content.cpp` reads `catalogue.json` from the directory named by `SimulationConfig::content_directory`:

```json
{
  "version": 1,
  "weapons": [
    { "id": "blade", "kind": "melee", "damage": 3, "range": 1, "cooldown_ticks": 12 },
    { "id": "wand", "kind": "ranged", "damage": 2, "range": 5, "cooldown_ticks": 18 }
  ],
  "passives": [
    { "id": "keen_edge", "damage_bonus": 2 }
  ],
  "actors": [
    { "id": "wanderer", "kind": "player", "initial_hp": 10,
      "weapons": ["blade", "wand"], "passives": ["keen_edge"] },
    { "id": "sentinel", "kind": "enemy", "initial_hp": 5, "attack_damage": 1,
      "attack_range": 1, "attack_cooldown_ticks": 60 },
    { "id": "warden", "kind": "enemy", "initial_hp": 16, "attack_damage": 2,
      "attack_range": 1, "attack_cooldown_ticks": 45 }
  ]
}
```

* `version` is optional and must be `1`.
* `weapons` is an optional array of weapon definitions. Fields are `id`, `kind` (`melee` or `ranged`), `damage` (1 to 100), `range` (1 to 24, and exactly 1 for melee) and `cooldown_ticks` (1 to 600), the number of ticks until the weapon may attack again.
* `passives` is an optional array of passive definitions. Fields are `id` and `damage_bonus` (1 to 20), a flat bonus added to every attack by an actor holding it.
* `actors` is required and holds every actor definition. Common fields are `id`, `kind` and `initial_hp` (1 to 100000).
* A `player` actor adds `weapons` (one or two weapon IDs, in slot order) and optional `passives` (up to eight IDs). Enemy-only fields are rejected on players.
* An `enemy` actor adds `attack_damage` (1 to 100), `attack_range` (1 to 24) and `attack_cooldown_ticks` (1 to 600). Player-only fields are rejected on enemies.
* `id` is a stable string of lowercase letters, digits, `_` and `-`, starting with a letter, at most 64 characters.
* At least one `player` definition is required; only player definitions can be selected.
* Unknown fields, duplicate IDs, unresolved weapon or passive references, malformed JSON and type errors are rejected at startup. The message names the file, the definition and the failing field, for example `data/catalogue.json: actors[1].initial_hp: expected an integer`.
