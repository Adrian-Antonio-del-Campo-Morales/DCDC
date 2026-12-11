#pragma once

#include "simulation.hpp"
#include <memory>

namespace dcdc { struct CampaignContent; }

namespace dcdc {

inline constexpr std::size_t kCampaignArchiveBytes = 2 * 1024 * 1024;
inline constexpr Id kCampaignArchiveTicks = 240000;

struct CampaignArchiveInput {
    Id offset;
    bool released;
    std::vector<Command> commands;
};

struct CampaignArchive {
    Id seed = 0, start = 0, duration = 0;
    int profile_damage = 0;
    std::string character, arena, catalogue, expected, setup;
    std::vector<CampaignArchiveInput> inputs;
    std::shared_ptr<const CampaignContent> definitions;
    std::string definition_source;
    Id trace = 0;
};

std::string campaign_fingerprint(const std::string& value);
std::vector<Command> campaign_gameplay_commands(const std::vector<Command>& commands);
std::string write_campaign_archive(const CampaignArchive& archive);
CampaignArchive read_campaign_archive(const std::string& source);

} // namespace dcdc
