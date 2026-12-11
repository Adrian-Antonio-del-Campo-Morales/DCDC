#include "simulation.hpp"
#include "campaign.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <thread>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

namespace {

using Json = nlohmann::json;

void expect(bool passed, const char* message) {
    if (!passed) throw std::runtime_error(message);
}

Json campaign(const dcdc::Simulation& simulation) {
    const auto view = simulation.view();
    expect(!view.campaign_view.empty(), "campaign view is missing");
    return Json::parse(view.campaign_view);
}

template <class Predicate>
Json wait_for(dcdc::Simulation& simulation, Predicate ready) {
    for (int attempt = 0; attempt < 15000; ++attempt) {
        simulation.step({});
        auto view = campaign(simulation);
        if (ready(view)) return view;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    throw std::runtime_error("Timed out waiting for the DCDC lab");
}

void test_campaign(const std::string& data) {
    dcdc::SimulationConfig config;
    config.content_directory = data;
    config.scenario = dcdc::Scenario::expedition;
    config.campaign_enabled = true;
    config.seed = 2;
    auto simulation = dcdc::make_simulation(config);

    expect(simulation->view().characters.size() == 5, "all five DCDC characters must be selectable");
    expect(campaign(*simulation)["encounters"].size() == 22, "all 22 encounters must be available to practice");
    simulation->step({dcdc::SelectCharacter{"vessa"}});
    const auto start = simulation->view();
    expect(start.phase == dcdc::Phase::running && start.floor_id == 1, "the campaign must begin on floor one");
    auto view = campaign(*simulation);
    expect(view["encounter"] == "Entrance" && view["safe"] == true, "the entrance must be safe");

    simulation->step({dcdc::CampaignAction{"skill", "vampirism"}});
    view = campaign(*simulation);
    expect(view["points"] == 0, "learning a skill must spend one point");
    const auto& skills = view.at("skills");
    expect(std::any_of(skills.begin(), skills.end(), [](const auto& skill) {
        return skill["id"] == "vampirism" && skill["level"] == 1;
    }), "the learned skill must be published");

    for (int tick = 0; tick < 240 && campaign(*simulation)["room"] == 1; ++tick) {
        simulation->step({dcdc::SetMovement{1, 0}});
    }
    view = campaign(*simulation);
    expect(view["room"] == 2 && view["safe"] == false, "crossing the first doorway must start a combat room");
    expect(simulation->view().entities.size() > 1, "the entered room must spawn its first wave");
    expect(simulation->view().floor->rows != start.floor->rows, "the door behind the player must close");
}

void test_arena_replay(const std::string& data) {
    dcdc::SimulationConfig config;
    config.content_directory = data;
    config.scenario = dcdc::Scenario::expedition;
    config.campaign_enabled = true;
    config.seed = 2;
    auto simulation = dcdc::make_simulation(config);
    simulation->step({dcdc::CampaignAction{"arena", "three-goblins"}});
    expect(campaign(*simulation)["arena"] == "three-goblins", "practice selection must be authoritative");
    simulation->step({dcdc::SelectCharacter{"brannoc"}});
    expect(campaign(*simulation)["inventory"].size() == 8, "practice must equip the complete Iron preset");
    simulation->step({dcdc::CampaignAction{"pause", ""}});
    const auto frozen = simulation->view().tick;
    simulation->step({dcdc::SetMovement{1, 0}});
    expect(simulation->view().tick == frozen, "pause must freeze the engine clock");
    simulation->step({dcdc::CampaignAction{"resume", ""}});
    for (int tick = 0; tick < 3500 && dcdc::campaign_bot_step(*simulation); ++tick) {}
    expect(simulation->view().phase == dcdc::Phase::victory, "the arena must end after all enemies die");
    expect(campaign(*simulation)["canCompare"] == true, "a completed arena must be replayable");

    simulation->step({dcdc::CampaignAction{"compare", ""}});
    auto replay = campaign(*simulation)["comparison"];
    expect(replay["same"] == true, "the same native inputs must reproduce the arena report");
    expect(replay["scene"]["original"] == replay["scene"]["replay"] &&
           replay["scene"]["original"].size() > 2, "unchanged playback must provide identical board frames");
    const auto& original_events = replay["original"]["events"];
    expect(std::any_of(original_events.begin(), original_events.end(), [](const auto& event) {
        return event["kind"] == "roll" && event.contains("base") && event["value"] >= event["base"];
    }), "the trace must include failed rolls and the threshold");
    expect(std::any_of(original_events.begin(), original_events.end(), [](const auto& event) {
        return (event["kind"] == "hit" || event["kind"] == "critical") && event.contains("base") &&
            event.contains("before") && event.contains("after") &&
            event["before"].template get<int>() - event["after"].template get<int>() == event["value"].template get<int>();
    }), "the trace must include base damage and target health before and after the hit");
    expect(std::any_of(original_events.begin(), original_events.end(), [](const auto& event) {
        return event["kind"] == "windup";
    }), "the goblins must show an attack windup");
    expect(replay["original"]["dealt"].get<int>() > 0, "the journal must include actual applied damage");
    const auto live_health = simulation->view().player_health;
    simulation->step({dcdc::CampaignAction{"branch", "24:weapon:1"}});
    replay = campaign(*simulation)["comparison"];
    expect(replay["branch"] == 24 && replay["omitted"] == "weapon:1", "turning point must apply the selected change");
    expect(replay["scene"]["original"][0] == replay["scene"]["replay"][0],
           "the two runs must begin in the same state when the branch is later");
    simulation->step({dcdc::CampaignAction{"compare", "wardens-maul"}});
    replay = campaign(*simulation)["comparison"];
    expect(replay["same"] == false, "removing the equipped maul must change the replay");
    simulation->step({dcdc::CampaignAction{"compare", "build:Frost"}});
    replay = campaign(*simulation)["comparison"];
    expect(replay["omitted"] == "build:Frost" && replay["same"] == false,
           "the lab must be able to rerun the room with a complete preset");
    expect(simulation->view().player_health == live_health && simulation->view().phase == dcdc::Phase::victory,
           "what-if replays must leave the live expedition intact");

    const auto& events = replay["original"]["events"];
    const auto defeat = std::find_if(events.begin(), events.end(), [](const auto& event) {
        return event["kind"] == "defeat" && event["cause"].template get<dcdc::Id>() != 0;
    });
    expect(defeat != events.end(), "a defeated actor must link to the hit that killed it");
    const auto cause = std::find_if(events.begin(), defeat, [&](const auto& event) {
        return event["id"] == (*defeat)["cause"] && event["target"] == (*defeat)["target"];
    });
    expect(cause != defeat, "the defeat's source event must precede it in the journal");

    simulation->step({dcdc::CampaignAction{"save", ""}});
    const auto file = campaign(*simulation)["recording"].get<std::string>();
    expect(Json::parse(file)["format"] == "dcdc-campaign-1", "saving must produce a portable recording");
    config.seed = 99;
    auto reopened = dcdc::make_simulation(config);
    reopened->step({dcdc::CampaignAction{"openStart", ""}});
    for (std::size_t offset = 0; offset < file.size(); offset += 2048) {
        reopened->step({dcdc::CampaignAction{"openPart", file.substr(offset, 2048)}});
    }
    reopened->step({dcdc::CampaignAction{"openFinish", ""}});
    auto state = wait_for(*reopened, [](const Json& view) { return view["opening"] == false; });
    expect(state["notice"] == "Recording opened and tick trace verified." && state["comparison"]["same"] == true,
           "a different host seed must reopen and verify the original recording");
    expect(reopened->view().phase == dcdc::Phase::selection, "opening a recording must not start a live run");
    reopened->step({dcdc::CampaignAction{"compare", "build:Frost"}});
    expect(campaign(*reopened)["comparison"]["alternative"] == replay["alternative"],
           "a reopened recording must reproduce the same alternative build");

    auto modified = Json::parse(file);
    expect(modified["definitions"]["encounters"].size() == 22 && modified["trace"] != "0",
           "new archives must carry the definitions and tick trace");
    modified["expected"] = "999";
    reopened->step({dcdc::CampaignAction{"openStart", ""}, dcdc::CampaignAction{"openPart", modified.dump()},
                    dcdc::CampaignAction{"openFinish", ""}});
    state = wait_for(*reopened, [](const Json& view) { return view["opening"] == false; });
    expect(state["notice"] == "The recording differs when replayed on this engine" &&
           state["comparison"]["omitted"] == "build:Frost",
           "a mismatching archive must leave the last verified result available");
    modified = Json::parse(file);
    modified["trace"] = "999";
    reopened->step({dcdc::CampaignAction{"openStart", ""}, dcdc::CampaignAction{"openPart", modified.dump()},
                    dcdc::CampaignAction{"openFinish", ""}});
    state = wait_for(*reopened, [](const Json& view) { return view["opening"] == false; });
    expect(state["notice"] == "The recording state trace differs when replayed",
           "changing the tick trace must fail even when the final result matches");

    modified = Json::parse(file);
    modified["rules"] = 3;
    reopened->step({dcdc::CampaignAction{"openStart", ""}, dcdc::CampaignAction{"openPart", modified.dump()},
                    dcdc::CampaignAction{"openFinish", ""}});
    state = wait_for(*reopened, [](const Json& view) { return view["opening"] == false; });
    expect(state["notice"] == "Unsupported recording rules" && state["comparison"]["omitted"] == "build:Frost",
           "earlier rules must be rejected without replacing the open replay");
    simulation->step({dcdc::CampaignAction{"replayStudy", "luck"}});
    state = wait_for(*simulation, [](const Json& view) { return !view["study"].is_null(); });
    expect(state["study"]["rows"].size() == 2 && state["study"]["rows"][1]["runs"] == 32,
           "luck must replay the recording with 32 different combat rolls");

    reopened->step({dcdc::CampaignAction{"study", "three-goblins"}});
    state = wait_for(*reopened, [](const Json& view) { return !view["study"].is_null(); });
    const auto& rows = state["study"]["rows"];
    expect(rows.size() == 5 && std::all_of(rows.begin(), rows.end(), [](const auto& row) {
        return row["runs"] == 8;
    }), "all five presets must use the same eight study seeds");
    reopened->step({dcdc::CampaignAction{"ablation", "Iron"}});
    state = wait_for(*reopened, [](const Json& view) {
        return !view["study"].is_null() && view["study"]["preset"] == "Iron";
    });
    const auto& parts = state["study"]["rows"];
    expect(parts.size() == 12 && parts[0]["name"] == "Full Iron" &&
           std::all_of(parts.begin(), parts.end(), [](const auto& row) { return row["runs"] == 8; }),
           "the full Iron preset and its eleven ablations must each run eight times");
    reopened->step({dcdc::CampaignAction{"matrix", ""}});
    state = wait_for(*reopened, [](const Json& view) {
        return !view["study"].is_null() && view["study"].contains("matrix");
    });
    const auto& encounters = state["study"]["matrix"];
    expect(encounters.size() == 22 && std::all_of(encounters.begin(), encounters.end(), [](const auto& row) {
        return row["rows"].size() == 5 && row["rows"][0]["runs"] == 8;
    }), "the campaign matrix must cover every encounter and build on the shared seeds");
    expect(reopened->view().phase == dcdc::Phase::selection, "the study must not start a live run");
}

void test_custom_portal(const std::string& data) {
    dcdc::SimulationConfig config;
    config.content_directory = data;
    config.scenario = dcdc::Scenario::expedition;
    config.campaign_enabled = true;
    config.campaign_arena = "pack-in-threes";
    auto simulation = dcdc::make_simulation(config);
    simulation->step({dcdc::CampaignAction{"setup", R"({"character":"brannoc","items":["wardens-maul","iron-band"],"skills":{"thorns":2}})"}});
    simulation->step({dcdc::SelectCharacter{"vessa"}});
    expect(campaign(*simulation)["inventory"].size() == 2, "practice setup must apply the selected loadout");
    const auto start = simulation->view();
    expect(start.entities.front().definition == "brannoc", "practice setup must apply the selected character");
    simulation->step({});
    for (int tick = 0; tick < 59; ++tick) simulation->step({});
    expect(simulation->view().entities.size() == 1, "portal must wait 60 ticks before the first arrival");
    simulation->step({});
    expect(simulation->view().entities.size() == 4, "the grouping must deliver three enemies in the first arrival");
    simulation->step({dcdc::CampaignAction{"stop", ""}});
    expect(campaign(*simulation)["stopped"] == true && campaign(*simulation)["canCompare"] == true,
           "ending an unfinished expedition must preserve its current fight");
    simulation->step({dcdc::CampaignAction{"compare", ""}});
    expect(campaign(*simulation)["comparison"]["original"]["phase"] == "Stopped" &&
           campaign(*simulation)["comparison"]["same"] == true, "stopping must replay deterministically");
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return EXIT_FAILURE;
    try {
        test_campaign(argv[1]);
        test_arena_replay(argv[1]);
        test_custom_portal(argv[1]);
        std::cout << "DCDC selection, gear, room transition, combat, causal replay, archive and study passed\n";
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
