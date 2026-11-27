// Planned engine implementation for the way abilities, passive items, and equipment
// modifiers interact.
//
// Evaluate applicable interactions and carry their consequences into the simulation.
// Overlapping effects must finish resolving and leave a valid state.
// Resolve follow-up triggers in stable FIFO order with per-path cycle protection.
//
// The module boundary is described in engine/include/effects.hpp.
