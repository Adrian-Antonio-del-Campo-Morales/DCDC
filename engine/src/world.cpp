// Planned engine implementation for the state and composed capabilities of entities on the
// active floor.
//
// Maintain live entity state as the simulation advances. A JSON definition describes an
// enemy type; the world holds each individual enemy on the floor.
// Store live entities by stable run-local ID and compose their optional capabilities.
//
// The module boundary is described in engine/include/world.hpp.
