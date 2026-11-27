# Game content

JSON files in this directory will define character and enemy attributes, equipment stats, and parameters for abilities and effects. The C++ engine will implement the corresponding behaviors.

The engine content module reads these shared definitions when preparing a run. Equipment and combat use their values alongside the current loadout of each character. Permanent player upgrades are stored separately in SQLite.
