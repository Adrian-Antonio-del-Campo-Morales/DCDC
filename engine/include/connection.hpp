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
// Diff against last_sent. Return an empty string when no compatible baseline was delivered
// or the change needs fields a delta cannot carry.
std::string encode_delta(const HostSession& session, const GameView& current, Id revision);
// Format a protocol v2 baseline. See docs/protocol-v2.md and contracts/expedition-v2.json.
// It carries the expedition fields of GameView, and every actor names whether it is the boss.
std::string encode_snapshot_v2(const HostSession& session, const GameView& current, Id revision);
// Diff a v2 view against last_sent into "upsert", "remove" and the changed "view" fields.
// Return an empty string when the change needs a full baseline (floor, run or phase change).
std::string encode_delta_v2(const HostSession& session, const GameView& current, Id revision);

// Host configuration. The wire version negotiates on hello:
//   * version 2 is always accepted;
//   * version 1 is accepted only in Scenario::fixture, because v1 cannot express the
//     expedition phases, loadout, boss flag or exit.
struct HostOptions {
    std::uint16_t port = 8765;
    Scenario scenario = Scenario::fixture;
    // Queued publications kept for one connection before its backlog is dropped and the
    // session falls back to a snapshot. A client that stops reading cannot stall the clock.
    std::size_t outbound_backlog = 128;
};

// Run the localhost WebSocket endpoint and fixed-step clock until shutdown.
// Validate incoming session/sequence/run IDs, pass accepted commands to Simulation,
// and serialize immutable views according to the negotiated wire contract.
void run_local_host(Simulation& simulation, const HostOptions& options);
} // namespace dcdc
