# Design and scope

DCDC is a single-player fantasy roguelite dungeon crawler with a 2.5D isometric view. The focus is on experimenting with character builds through interactions between weapons, abilities, equipment, and passive items.

## A run

The player chooses a character with distinct attributes, starting equipment, and a unique ability. Floors follow a linear sequence of increasing difficulty. Both the floor layout and its rooms are procedurally generated. The boss must be reachable on every floor.

Enemies act individually. Combat combines melee, ranged, and magic weapons. The player can carry up to two weapons and switch between them. Weapons and equipment vary in rarity, stats, and modifiers. Players choose what to equip within their character's limits and can accumulate passive items. Character-wide abilities can apply regardless of the active weapon.

The economy includes coins and shops. Save data is limited to unlocks and permanent upgrades that carry over between runs.

## Completion criteria

A full run must be playable in the browser, from character selection through at least five procedurally generated floors to the final boss fight.

The playable expedition supports up to five floors and uses the Warden on every floor. A five-floor expedition adds the Warden Ascendant after the fifth Warden. The [vertical prototype plan](vertical-prototype.md) defines the next milestone. The [TODO](../TODO.md) tracks the gap between the current catalogue and the full-game minimums.

| Content | Minimum |
| --- | ---: |
| Playable characters | 5 |
| Distinct regular enemies | 20 |
| Floor bosses | 5 |
| Additional final boss | 1 |
| Weapons | 10 |
| Pieces of armor | 50 |

## Planned development sequence

1. C++ engine, simulation loop, entities, and multithreaded execution.
2. Browser communication, controls, isometric rendering, and interpolation.
3. Procedural floor and room generation.
4. Movement, collisions, combat, and enemy behavior.
5. Equipment, character abilities, and synergies.
6. Run progression, increasing difficulty, and persistent upgrades.
7. Additional playable content and interface refinements.
8. Test automation, performance optimization, and bug fixes.
