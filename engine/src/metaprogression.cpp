// Planned engine implementation for the permanent player progress available across runs.
//
// Read and write permanent progression in SQLite. Current floor geometry, entity positions,
// and the active combat state belong to the live run.
// Commit each permanent reward and its unique grant key in one SQLite transaction.
//
// The module boundary is described in engine/include/metaprogression.hpp.
