#pragma once
#include "simulation.hpp"

namespace dcdc {
// Output selected after a tick or when the client needs a fresh baseline.
enum class Publication { none, snapshot, delta };
// Prefer snapshots on baseline changes; otherwise publish on the configured tick cadence.
Publication choose_publication(Id tick, bool baseline_reset);
// Command accepted by the wire decoder; the host checks identity again at tick time.
struct QueuedCommand { Id session; std::optional<Id> run_id; Id sequence; Command command; };
// A session keeps its acknowledged sequence and last successfully sent baseline.
struct HostSession { Id id, acknowledged, revision; std::optional<GameView> last_sent; };
// Decode a command envelope. Return no value for malformed or unsupported commands.
std::optional<QueuedCommand> decode_command(const std::string& json);
// Format a complete baseline with the supplied outgoing revision.
std::string encode_snapshot(const HostSession& session, const GameView& current, Id revision);
// Diff against last_sent. Caller must have a compatible, successfully delivered baseline.
std::string encode_delta(const HostSession& session, const GameView& current, Id revision);
// Run the localhost WebSocket endpoint and fixed-step clock until shutdown.
// Validate incoming session/sequence/run IDs, pass accepted commands to Simulation,
// and serialize immutable views according to the shared v1 wire contract.
void run_local_host(Simulation& simulation, std::uint16_t port);
} // namespace dcdc
