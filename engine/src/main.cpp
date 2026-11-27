// Engine process entry point. Bring up the local game engine and its browser connection.
//
// Connect run setup, content loading, simulation, and transport at startup. Once the engine
// is running, simulation.cpp owns game updates and connection.cpp handles browser messages.

// Parse launch options, construct the simulation, and enter run_local_host.
int main(int argc, char* argv[]);
