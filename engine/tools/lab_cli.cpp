#include "campaign.hpp"
#include "campaign_recording.hpp"
#include "content.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace {

using namespace dcdc;
using Json = nlohmann::json;

Json view(const Simulation& simulation) {
    return Json::parse(simulation.view().campaign_view);
}

void action(Simulation& simulation, std::string name, std::string value = {}) {
    simulation.step({CampaignAction{std::move(name), std::move(value)}});
}

Json await(Simulation& simulation, const std::string& field) {
    for (unsigned attempt = 0; attempt < 120000; ++attempt) {
        simulation.step({});
        auto state = view(simulation);
        if (state[field] == false) return state;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    throw std::runtime_error("Timed out waiting for the engine");
}

void open(Simulation& simulation, const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("Cannot open " + path);
    std::vector<char> bytes(kCampaignArchiveBytes + 1);
    input.read(bytes.data(), bytes.size());
    const std::string source(bytes.data(), static_cast<std::size_t>(input.gcount()));
    read_campaign_archive(source);
    action(simulation, "openStart");
    for (std::size_t offset = 0; offset < source.size(); offset += 4096) {
        action(simulation, "openPart", source.substr(offset, 4096));
    }
    action(simulation, "openFinish");
    const auto state = await(simulation, "opening");
    if (state["comparison"].is_null()) throw std::runtime_error(state.at("notice").get<std::string>());
}

Id seed_of(const std::string& seed) {
    Id result = 0;
    const auto parsed = std::from_chars(seed.data(), seed.data() + seed.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != seed.data() + seed.size()) {
        throw std::runtime_error("Invalid seed");
    }
    return result;
}

Json catalogue(const std::string& command, const std::string& file) {
    auto definitions = load_catalogue(DCDC_DATA_DIR);
    const auto content = load_campaign(file, definitions);
    if (command == "effects") return Json::parse(content.source).at("effects");
    if (command == "catalogue") return Json::parse(content.source);
    if (command == "encounters") return Json::parse(content.source).at("encounters");
    return {{"fingerprint", content.fingerprint}, {"characters", content.characters.size()},
            {"effects", content.skills.size()}, {"items", content.items.size()},
            {"encounters", content.encounters.size()}, {"floors", content.floors.size()}};
}

void write_file(const std::filesystem::path& path, const std::string& text) {
    if (std::filesystem::exists(path)) throw std::runtime_error("File already exists: " + path.string());
    std::ofstream output(path, std::ios::binary);
    output << text;
    if (!output) throw std::runtime_error("Cannot write " + path.string());
}

Json sample(SimulationConfig config, const std::string& character, const std::filesystem::path& output) {
    auto simulation = make_simulation(config);
    simulation->step({SelectCharacter{character}});
    if (simulation->view().phase == Phase::selection) throw std::runtime_error("Unknown character: " + character);
    for (Id tick = 0; tick < (config.campaign_arena.empty() ? 72000u : 9000u); ++tick) {
        if (!campaign_bot_step(*simulation)) break;
    }
    const auto phase = simulation->view().phase;
    if (phase == Phase::running) action(*simulation, "stop");
    action(*simulation, "save");
    const auto state = view(*simulation);
    if (state["recording"] == "") throw std::runtime_error("No completed combat to record");
    write_file(output, state.at("recording").get<std::string>());
    return {{"file", output.string()}, {"history", state.at("history")}, {"tick", simulation->view().tick},
            {"won", phase == Phase::victory}, {"limitReached", phase == Phase::running},
            {"lastRoom", state.at("encounter")}, {"floor", simulation->view().floor_id.value_or(0)}};
}

} // namespace

int main(int argc, char** argv) {
    using namespace dcdc;
    try {
        const std::string command = argc > 1 ? argv[1] : "";
        Json result;
        if (command == "set" && argc == 6) {
            std::ifstream input(argv[2], std::ios::binary);
            if (!input) throw std::runtime_error("Cannot open the source catalogue");
            auto document = Json::parse(input);
            document.at(Json::json_pointer(argv[3])) = Json::parse(argv[4]);
            const auto text = document.dump(2) + "\n";
            std::istringstream proposed(text);
            auto definitions = load_catalogue(DCDC_DATA_DIR);
            const auto updated = parse_campaign(proposed, definitions);
            write_file(argv[5], text);
            result = {{"file", argv[5]}, {"fingerprint", updated.fingerprint}};
        } else if (command == "validate" || command == "effects" || command == "catalogue" || command == "encounters") {
            result = catalogue(command, argc > 2 ? argv[2] : std::string(DCDC_DATA_DIR) + "/campaign.json");
        } else {
            SimulationConfig config;
            config.content_directory = DCDC_DATA_DIR;
            config.scenario = Scenario::expedition;
            config.campaign_enabled = true;
            if (command == "sample" && argc == 6) {
                if (std::string(argv[2]) != "expedition") config.campaign_arena = argv[2];
                config.seed = seed_of(argv[4]);
                result = sample(config, argv[3], argv[5]);
            } else if (command == "corpus" && argc == 5) {
                const std::filesystem::path directory = argv[2];
                config.seed = seed_of(argv[4]);
                if (!std::filesystem::create_directory(directory)) throw std::runtime_error("Use a new corpus directory");
                result = Json::array();
                for (const auto& encounter : catalogue("encounters", config.content_directory + "/campaign.json")) {
                    config.campaign_arena = encounter.at("id").get<std::string>();
                    result.push_back(sample(config, argv[3], directory / (config.campaign_arena + ".dcdc-fight")));
                }
                write_file(directory / "index.json", result.dump(2) + "\n");
            } else if ((command == "check" || command == "rooms" || command == "trace" || command == "compare" ||
                        command == "replay-study") && argc >= 3) {
                auto simulation = make_simulation(config);
                open(*simulation, argv[2]);
                if (command == "check") result = view(*simulation).at("notice");
                else if (command == "rooms") result = view(*simulation).at("history");
                else if (command == "replay-study" && argc == 4) {
                    action(*simulation, "replayStudy", argv[3]);
                    result = await(*simulation, "studying").at("study");
                    if (result.is_null()) throw std::runtime_error("Unknown replay study");
                } else {
                    if (argc > 3 && command == "compare") action(*simulation, "compare", argv[3]);
                    else if (argc > 3 && command == "trace") action(*simulation, "history", argv[3]);
                    result = view(*simulation).at("comparison");
                    if (command == "trace") result = Json(result.at("original"));
                    else result.erase("scene");
                }
            } else if (command == "compare-files" && argc == 4) {
                auto simulation = make_simulation(config);
                open(*simulation, argv[2]);
                action(*simulation, "pin");
                open(*simulation, argv[3]);
                action(*simulation, "comparePinned");
                result = view(*simulation).at("comparison");
                result.erase("scene");
            } else if (command == "study" && argc >= 3) {
                auto simulation = make_simulation(config);
                const std::string mode = argv[2];
                if (mode.find(':') != std::string::npos) action(*simulation, "studyMode", mode);
                else if (mode == "all") action(*simulation, "matrix");
                else action(*simulation, "study", mode);
                result = await(*simulation, "studying").at("study");
                if (result.is_null()) throw std::runtime_error("Unknown study or encounter");
            } else {
                throw std::runtime_error("Use validate|catalogue|effects|encounters [file], set <file> <pointer> <json> <output>, "
                    "sample <encounter|expedition> <character> <seed> <file>, corpus <new directory> <character> <seed>, "
                    "check|rooms <file>, trace <file> [room index], compare <file> [change], compare-files <first> <second>, "
                    "replay-study <file> <luck|turns:item|replacements:item>, or study <encounter|all|mode:seeds:preset>");
            }
        }
        std::cout << result.dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
