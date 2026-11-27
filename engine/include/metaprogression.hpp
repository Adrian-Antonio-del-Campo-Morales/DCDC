#pragma once
#include "simulation.hpp"
#include <map>
#include <set>

namespace dcdc {
// Durable profile state read before character selection.
struct Profile { std::set<std::string> unlocks; std::map<std::string, int> upgrades; };
enum class RewardKind { unlock, upgrade };
// The run key and ordinal identify the grant across retries and process restarts.
struct RewardGrant { std::string run_key; Id ordinal; RewardKind kind; std::string content_id; };
// Read the profile from SQLite, initializing an empty profile on first use.
Profile load_profile(const std::string& database_path);
// Commit a reward and its unique key atomically. Duplicate grants succeed harmlessly.
void commit_reward(const std::string& database_path, const RewardGrant& grant);
} // namespace dcdc
