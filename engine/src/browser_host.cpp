#include "connection.hpp"
#include "metaprogression.hpp"

#include <emscripten.h>
#include <nlohmann/json.hpp>

#include <stdexcept>

namespace dcdc {

Profile load_profile(const std::string&) { return {}; }
std::string allocate_run_key(const std::string&) { return {}; }
void commit_reward(const std::string&, const RewardGrant&) {}

} // namespace dcdc

namespace {

std::unique_ptr<dcdc::Simulation> simulation;
dcdc::HostSession session{1, 0, 0, std::nullopt};
std::vector<dcdc::Command> pending;
std::string output;
bool connected = false;
unsigned frame = 0;

const char* snapshot(bool full) {
    const auto view = simulation->view();
    const auto revision = ++session.revision;
    output = full ? "" : dcdc::encode_delta_v2(session, view, revision);
    if (output.empty()) output = dcdc::encode_snapshot_v2(session, view, revision);
    session.last_sent = view;
    return output.c_str();
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE const char* dcdc_init() {
    try {
        dcdc::SimulationConfig config;
        config.content_directory = "data";
        config.scenario = dcdc::Scenario::expedition;
        config.brood_warren = true;
        config.seed = 2;
        simulation = dcdc::make_simulation(config);
        output.clear();
    } catch (const std::exception& error) {
        output = error.what();
    }
    return output.c_str();
}

EMSCRIPTEN_KEEPALIVE const char* dcdc_message(const char* text) {
    if (!simulation) return "";
    const auto message = nlohmann::json::parse(text, nullptr, false);
    if (!message.is_object()) return "";
    const auto type = message.value("type", "");
    if (type == "hello" || type == "resync") {
        connected = true;
        return snapshot(true);
    }
    const auto command = dcdc::decode_command(text);
    if (command && command->sequence > session.acknowledged && command->session == session.id &&
        session.last_sent && command->run_id == session.last_sent->run_id) {
        pending.push_back(command->command);
        session.acknowledged = command->sequence;
    }
    return "";
}

EMSCRIPTEN_KEEPALIVE const char* dcdc_step() {
    if (!simulation || !connected) return "";
    simulation->step(pending);
    pending.clear();
    return ++frame % 3 == 0 ? snapshot(false) : "";
}

}
