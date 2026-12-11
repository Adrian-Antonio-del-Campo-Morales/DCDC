#include "campaign_recording.hpp"
#include "campaign.hpp"

#include <nlohmann/json.hpp>

#include <charconv>
#include <stdexcept>
#include <type_traits>

namespace dcdc {
namespace {

using Json = nlohmann::json;
constexpr unsigned kRecordingRules = 4;

Json write_command(const Command& command) {
    return std::visit([](const auto& action) -> Json {
        using Type = std::decay_t<decltype(action)>;
        if constexpr (std::is_same_v<Type, SetMovement>) return Json::array({"move", action.dx, action.dy});
        else if constexpr (std::is_same_v<Type, AttackAt>) return Json::array({"attack", action.dx, action.dy});
        else if constexpr (std::is_same_v<Type, SelectWeapon>) return Json::array({"weapon", action.slot});
        else if constexpr (std::is_same_v<Type, BuyOffer>) return Json::array({"buy", action.offer});
        else if constexpr (std::is_same_v<Type, UseAbility>) return Json::array({"ability"});
        else if constexpr (std::is_same_v<Type, PickUpLoot>) return Json::array({"pickup"});
        else if constexpr (std::is_same_v<Type, AdvanceFloor>) return Json::array({"advance"});
        else if constexpr (std::is_same_v<Type, CampaignAction>) {
            if (action.action == "equip" || action.action == "skill" || action.action == "reward" ||
                action.action == "replace" || action.action == "unequip" || action.action == "stop") {
                return Json::array({action.action, action.id});
            }
        }
        return nullptr;
    }, command);
}

Id integer(const Json& value, Id max) {
    if (!value.is_number_integer() || (!value.is_number_unsigned() && value.get<std::int64_t>() < 0)) {
        throw std::runtime_error("Expected a non-negative integer");
    }
    const Id result = value.get<Id>();
    if (result > max) throw std::runtime_error("Recording integer is out of range");
    return result;
}

std::string text(const Json& value) {
    const auto result = value.get<std::string>();
    if (result.size() > 80) throw std::runtime_error("Recording identifier is too long");
    return result;
}

Command read_command(const Json& row) {
    if (!row.is_array() || row.empty()) throw std::runtime_error("Invalid recording command");
    const auto kind = text(row[0]);
    if ((kind == "move" || kind == "attack") && row.size() == 3 &&
        row[1].is_number_integer() && row[2].is_number_integer()) {
        const auto axis = [](const Json& value) {
            if (value == -1) return -1;
            return static_cast<int>(integer(value, 1));
        };
        const int dx = axis(row[1]), dy = axis(row[2]);
        if (dx != 0 && dy != 0) throw std::runtime_error("Diagonal input in tile recording");
        if (kind == "attack") return AttackAt{dx, dy};
        return SetMovement{dx, dy};
    }
    if (row.size() == 2) {
        if (kind == "weapon") return SelectWeapon{static_cast<unsigned>(integer(row[1], 31))};
        if (kind == "buy") return BuyOffer{text(row[1])};
        if (kind == "equip" || kind == "skill" || kind == "reward" || kind == "replace" || kind == "unequip" || kind == "stop") return CampaignAction{kind, text(row[1])};
    }
    if (row.size() == 1) {
        if (kind == "advance") return AdvanceFloor{};
        if (kind == "ability") return UseAbility{};
        if (kind == "pickup") return PickUpLoot{};
    }
    throw std::runtime_error("Unknown recording command");
}

} // namespace

std::string campaign_fingerprint(const std::string& value) {
    Id hash = 14695981039346656037ULL;
    for (unsigned char byte : value) hash = (hash ^ byte) * 1099511628211ULL;
    return std::to_string(hash);
}

std::vector<Command> campaign_gameplay_commands(const std::vector<Command>& commands) {
    std::vector<Command> result;
    for (const auto& command : commands) {
        if (std::holds_alternative<SetMovement>(command) || std::holds_alternative<AttackAt>(command) ||
            std::holds_alternative<SelectWeapon>(command) || std::holds_alternative<BuyOffer>(command) ||
            std::holds_alternative<UseAbility>(command) || std::holds_alternative<PickUpLoot>(command) ||
            std::holds_alternative<AdvanceFloor>(command)) result.push_back(command);
        else if (const auto* action = std::get_if<CampaignAction>(&command);
                 action && (action->action == "equip" || action->action == "skill" || action->action == "reward" ||
                            action->action == "replace" || action->action == "unequip" || action->action == "stop")) {
            result.push_back(command);
        }
    }
    return result;
}

std::string write_campaign_archive(const CampaignArchive& archive) {
    Json inputs = Json::array();
    for (const auto& input : archive.inputs) {
        Json commands = Json::array();
        for (const auto& command : input.commands) {
            const auto row = write_command(command);
            if (!row.is_null()) commands.push_back(row);
        }
        inputs.push_back(Json::array({input.offset, input.released, commands}));
    }
    return Json{{"format", "dcdc-campaign-1"}, {"seed", std::to_string(archive.seed)},
                {"start", archive.start}, {"duration", archive.duration},
                {"profileDamage", archive.profile_damage}, {"rules", kRecordingRules}, {"catalogue", archive.catalogue},
                {"character", archive.character}, {"arena", archive.arena},
                {"expected", archive.expected}, {"setup", archive.setup}, {"inputs", inputs},
                {"definitions", archive.definitions ? Json::parse(archive.definitions->source) : Json(nullptr)},
                {"trace", std::to_string(archive.trace)}}.dump();
}

CampaignArchive read_campaign_archive(const std::string& source) {
    if (source.size() > kCampaignArchiveBytes) throw std::runtime_error("The recording exceeds 2 MiB");
    const Json root = Json::parse(source, nullptr, false);
    if (!root.is_object() || root.find("format") == root.end() || root["format"] != "dcdc-campaign-1") {
        throw std::runtime_error("Expected a current DCDC recording (.dcdc-fight)");
    }
    if (!root.contains("rules") || !root["rules"].is_number_integer() || root["rules"] != kRecordingRules) {
        throw std::runtime_error("Unsupported recording rules");
    }
    CampaignArchive archive;
    const auto seed = text(root.at("seed"));
    const auto converted = std::from_chars(seed.data(), seed.data() + seed.size(), archive.seed);
    if (converted.ec != std::errc{} || converted.ptr != seed.data() + seed.size()) {
        throw std::runtime_error("Invalid recording seed");
    }
    archive.start = integer(root.at("start"), 1000000000);
    archive.duration = integer(root.at("duration"), kCampaignArchiveTicks);
    archive.profile_damage = static_cast<int>(integer(root.at("profileDamage"), 10000));
    archive.character = text(root.at("character"));
    archive.arena = text(root.at("arena"));
    archive.catalogue = text(root.at("catalogue"));
    archive.expected = text(root.at("expected"));
    archive.setup = root.value("setup", "");
    if (!root.contains("definitions") || !root["definitions"].is_object()) {
        throw std::runtime_error("The recording is missing its campaign definitions");
    }
    archive.definition_source = root["definitions"].dump();
    if (campaign_fingerprint(archive.definition_source) != archive.catalogue) {
        throw std::runtime_error("Recording definition fingerprint differs");
    }
    const auto trace = text(root.at("trace"));
    const auto traced = std::from_chars(trace.data(), trace.data() + trace.size(), archive.trace);
    if (traced.ec != std::errc{} || traced.ptr != trace.data() + trace.size() || archive.trace == 0) {
        throw std::runtime_error("Invalid recording trace");
    }
    if (archive.setup.size() > 4096) throw std::runtime_error("Recording setup is too long");
    if (!archive.start || !archive.duration || archive.character.empty() || archive.expected.empty()) {
        throw std::runtime_error("The recording is missing its start or result");
    }
    const auto& inputs = root.at("inputs");
    if (!inputs.is_array()) throw std::runtime_error("Expected a recording input list");
    for (const auto& input : inputs) {
        if (!input.is_array() || input.size() != 3 || !input[1].is_boolean() || !input[2].is_array() ||
            input[2].size() > 256) throw std::runtime_error("Invalid recording input batch");
        const auto offset = integer(input[0], archive.duration);
        if (!offset || (!archive.inputs.empty() && offset <= archive.inputs.back().offset)) {
            throw std::runtime_error("Recording input ticks must be strictly increasing");
        }
        CampaignArchiveInput frame{offset, input[1].get<bool>(), {}};
        for (const auto& command : input[2]) frame.commands.push_back(read_command(command));
        archive.inputs.push_back(std::move(frame));
    }
    return archive;
}

} // namespace dcdc
