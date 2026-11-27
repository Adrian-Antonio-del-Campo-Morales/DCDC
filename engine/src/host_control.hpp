#pragma once

// Internal control surface of the local host. It is not part of the wire contract and not
// exposed to the engine core: it only lets the entry point and the host checks stop the
// fixed-step loop cleanly.
namespace dcdc {
namespace host {

// Ask run_local_host to leave its loop after the current tick. Safe from a signal handler
// or another thread.
void request_shutdown();
// Clear a previous shutdown request. run_local_host calls it when it starts.
void reset_shutdown();
bool shutdown_requested();

} // namespace host
} // namespace dcdc
