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
// Throws std::runtime_error naming the database path when it cannot be opened or read.
Profile load_profile(const std::string& database_path);
// Allocate the next profile-wide run identity for a reward grant's run_key, formatted as
// "run-<n>". The sequence lives in the same database, so identities stay unique across runs,
// retries and process restarts, and two hosts sharing a profile never reuse one.
// Throws std::runtime_error naming the database path on a database error.
std::string allocate_run_key(const std::string& database_path);
// Commit a reward and its unique key atomically. Duplicate grants succeed harmlessly.
// The grant key is (run_key, ordinal) and the ordinal starts at 1; an unlock is added to the
// profile once and an upgrade raises its level by one. A failed transaction rolls back both the
// key and its effect, throws std::runtime_error naming the database path, and leaves the grant
// retryable. Invalid grants throw std::invalid_argument before the database is touched.
void commit_reward(const std::string& database_path, const RewardGrant& grant);
} // namespace dcdc
