// Engine process entry point: build the simulation from the content catalogue and hand it
// to the local WebSocket host.

#include "connection.hpp"
#include "host_control.hpp"
#include "run.hpp"
#include "simulation.hpp"

#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

constexpr std::uint16_t kDefaultPort = 8765;

struct Options {
    std::string content_directory = "data";
    std::string scenario = "campaign";
    bool campaign_enabled = false;
    std::string campaign_arena;
    std::uint16_t port = kDefaultPort;
    std::uint64_t seed = 1;
    unsigned participants = 1;
    // Expedition length, 2..5; the default is the shipped two-floor run.
    unsigned floors = 2;
    bool floors_given = false;
    // Optional permanent progression database; the fixture scenario has no rewards.
    std::string profile_path;
    bool help = false;
};

void print_usage() {
    std::cout
        << "usage: dcdc_host [options]\n"
           "\n"
           "  --content <dir>     catalogue directory, default DCDC_CONTENT_DIR or \"data\"\n"
           "  --scenario <name>   campaign: play DCDC on protocol v2 (default)\n"
           "                      expedition: procedural regression scenario on protocol v2\n"
           "                      fixture: the first-slice regression scenario\n"
           "  --arena <id>       play one campaign encounter (implies --campaign)\n"
           "  --floors <n>        expedition floors, 2 to 5, default 2\n"
           "  --seed <number>     floor generation and run seed, default 1\n"
           "  --port <port>       loopback WebSocket port, default 8765\n"
           "  --participants <n>  enemy-intent partitions: 1, 2 or 4, default 1\n"
           "  --profile <path>    keep permanent rewards in this SQLite profile\n"
           "  --help              print this text\n"
           "\n"
           "Serves ws://127.0.0.1:<port>/ with the DCDC WebSocket subprotocol \"dcdc\".\n"
           "See engine/HOST.md for the launch and check commands and docs/protocol-v2.md\n"
           "for the expedition wire contract.\n";
}

std::uint64_t parse_number(const std::string& text, const char* option) {
    try {
        std::size_t consumed = 0;
        const unsigned long long value = std::stoull(text, &consumed);
        if (consumed != text.size()) throw std::invalid_argument(text);
        return value;
    } catch (const std::exception&) {
        throw std::runtime_error(std::string(option) + ": expected a number, got '" + text + "'");
    }
}

Options parse_options(int argc, char* argv[]) {
    Options options;
    if (const char* content = std::getenv("DCDC_CONTENT_DIR")) options.content_directory = content;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        const auto next = [&](const char* option) -> std::string {
            if (index + 1 >= argc) {
                throw std::runtime_error(std::string(option) + ": missing value");
            }
            return argv[++index];
        };
        if (argument == "--help" || argument == "-h") {
            options.help = true;
        } else if (argument == "--content") {
            options.content_directory = next("--content");
        } else if (argument == "--campaign") {
            options.campaign_enabled = true;
        } else if (argument == "--arena") {
            options.campaign_enabled = true;
            options.campaign_arena = next("--arena");
            if (options.campaign_arena.empty()) throw std::runtime_error("--arena requires an encounter ID");
        } else if (argument == "--scenario") {
            options.scenario = next("--scenario");
            if (options.scenario != "campaign" && options.scenario != "expedition" && options.scenario != "fixture") {
                throw std::runtime_error("--scenario: expected 'campaign', 'expedition' or 'fixture', got '" +
                                         options.scenario + "'");
            }
        } else if (argument == "--port") {
            const std::uint64_t port = parse_number(next("--port"), "--port");
            if (port == 0 || port > 65535) {
                throw std::runtime_error("--port: expected 1-65535, got " + std::to_string(port));
            }
            options.port = static_cast<std::uint16_t>(port);
        } else if (argument == "--seed") {
            options.seed = parse_number(next("--seed"), "--seed");
        } else if (argument == "--floors") {
            const std::uint64_t floors = parse_number(next("--floors"), "--floors");
            if (floors < dcdc::kMinimumFloors || floors > dcdc::kMaximumFloors) {
                throw std::runtime_error("--floors: expected " +
                                         std::to_string(dcdc::kMinimumFloors) + " to " +
                                         std::to_string(dcdc::kMaximumFloors) + ", got " +
                                         std::to_string(floors));
            }
            options.floors = static_cast<unsigned>(floors);
            options.floors_given = true;
        } else if (argument == "--participants") {
            const std::uint64_t participants = parse_number(next("--participants"), "--participants");
            if (participants != 1 && participants != 2 && participants != 4) {
                throw std::runtime_error("--participants: expected 1, 2 or 4, got " +
                                         std::to_string(participants));
            }
            options.participants = static_cast<unsigned>(participants);
        } else if (argument == "--profile") {
            options.profile_path = next("--profile");
            if (options.profile_path.empty()) throw std::runtime_error("--profile: the path is empty");
        } else {
            throw std::runtime_error("unknown argument '" + argument + "'");
        }
    }
    if (options.campaign_enabled) {
        if (options.scenario == "fixture") throw std::runtime_error("The fixture cannot run a campaign encounter");
        options.scenario = "campaign";
    }
    // Historical --floors invocations select the procedural regression scenario.
    if (options.floors_given && options.scenario == "campaign" && !options.campaign_enabled) options.scenario = "expedition";
    options.campaign_enabled = options.scenario == "campaign";
    if (!options.campaign_arena.empty() && !options.profile_path.empty()) {
        throw std::runtime_error("Practice arenas do not grant profile progression");
    }
    if (!options.profile_path.empty() && options.scenario == "fixture") {
        throw std::runtime_error(
            "--profile: the fixture scenario has no permanent rewards; use --scenario expedition");
    }
    // The fixture is one fixed floor, so a configured expedition length has no meaning there,
    // even when the value repeats the default.
    if (options.floors_given && options.scenario == "fixture") {
        throw std::runtime_error(
            "--floors: the fixture scenario has one fixed floor; use --scenario expedition");
    }
    return options;
}

void on_signal(int) { dcdc::host::request_shutdown(); }

} // namespace

int main(int argc, char* argv[]) {
    try {
        const Options options = parse_options(argc, argv);
        if (options.help) {
            print_usage();
            return 0;
        }

        dcdc::SimulationConfig config;
        config.content_directory = options.content_directory;
        config.seed = options.seed;
        config.scenario = options.scenario == "fixture" ? dcdc::Scenario::fixture
                                                         : dcdc::Scenario::expedition;
        config.participants = options.participants;
        config.floors = options.campaign_enabled ? 3 : options.floors;
        config.campaign_enabled = options.campaign_enabled;
        config.campaign_arena = options.campaign_arena;
        config.profile_path = options.profile_path;

        dcdc::HostOptions host_options;
        host_options.port = options.port;
        host_options.scenario = config.scenario;

        const std::unique_ptr<dcdc::Simulation> simulation = dcdc::make_simulation(config);
        std::cout << "catalogue: " << options.content_directory << "\n";
        std::cout << "scenario: " << options.scenario << " (seed " << options.seed
                  << ", participants " << options.participants << ", floors " << config.floors
                  << ")\n";
        if (!options.profile_path.empty()) {
            std::cout << "profile: " << options.profile_path << "\n";
        }

        std::signal(SIGINT, on_signal);
        std::signal(SIGTERM, on_signal);

        dcdc::run_local_host(*simulation, host_options);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "dcdc_host: " << error.what() << "\n";
        return 1;
    }
}
