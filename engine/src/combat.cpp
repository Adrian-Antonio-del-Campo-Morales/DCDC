// Planned engine implementation for how the simulation resolves attacks.
//
// Resolve melee, ranged, and magic attacks against the current world state. Feed their
// outcomes back into the simulation so subsequent actions and client updates see the result.
//
// The module boundary is described in engine/include/combat.hpp.
