#pragma once

#include "simulation.hpp"
#include <memory>

namespace dcdc { struct BroodContent; }

namespace dcdc {

inline constexpr std::size_t kBroodArchiveBytes = 2 * 1024 * 1024;
inline constexpr Id kBroodArchiveTicks = 240000;

struct BroodArchiveInput {
    Id offset;
    bool released;
    std::vector<Command> commands;
};

struct BroodArchive {
    Id seed = 0, start = 0, duration = 0;
    int profile_damage = 0;
    unsigned rules = 3;
    std::string character, arena, catalogue, expected, setup;
    std::vector<BroodArchiveInput> inputs;
    std::shared_ptr<const BroodContent> definitions;
    std::string definition_source;
    Id trace = 0;
};

std::string brood_fingerprint(const std::string& value);
std::vector<Command> brood_gameplay_commands(const std::vector<Command>& commands);
std::string write_brood_archive(const BroodArchive& archive);
BroodArchive read_brood_archive(const std::string& source);

} // namespace dcdc
