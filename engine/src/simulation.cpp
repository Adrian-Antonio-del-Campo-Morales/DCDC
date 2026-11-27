// Planned engine implementation for the fixed-timestep execution of the C++ engine.
//
// Advance gameplay in fixed steps and coordinate work across threads. Replaying the same
// actions from the same initial conditions must give equivalent results with one, two, or
// four threads.
// Workers read a frozen view and return intentions. The simulation owner commits in ID order.
//
// The module boundary is described in engine/include/simulation.hpp.
