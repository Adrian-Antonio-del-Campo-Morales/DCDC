// Native verification for the SQLite permanent reward ledger: atomic grants, idempotent
// retries, upgrade levels, unlocks, and persistence across a reopened database.

#include "metaprogression.hpp"

#include <sqlite3.h>

#include <cstdio>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h> // ::rmdir
#endif

namespace {

int g_failures = 0;

void check(bool condition, const std::string& expression, int line) {
    if (condition) return;
    std::cerr << "metaprogression_tests.cpp:" << line << ": check failed: " << expression << "\n";
    ++g_failures;
}

template <typename Actual, typename Expected>
void check_equal(const Actual& actual, const Expected& expected, const std::string& expression, int line) {
    if (actual == expected) return;
    std::cerr << "metaprogression_tests.cpp:" << line << ": check failed: " << expression << "\n"
              << "  actual:   " << actual << "\n"
              << "  expected: " << expected << "\n";
    ++g_failures;
}

#define CHECK(condition) check((condition), #condition, __LINE__)
#define CHECK_EQ(actual, expected) check_equal((actual), (expected), #actual, __LINE__)

const char* const kDatabase = "dcdc_profile_test.sqlite";

void remove_file(const std::string& path) { std::remove(path.c_str()); }

void remove_database() {
    remove_file(kDatabase);
    remove_file(std::string(kDatabase) + "-journal");
    remove_file(std::string(kDatabase) + "-wal");
    remove_file(std::string(kDatabase) + "-shm");
}

bool file_exists(const std::string& path) {
    std::ifstream input(path.c_str(), std::ios::in | std::ios::binary);
    return input.good();
}

bool make_directory(const std::string& path) {
#ifdef _WIN32
    return _mkdir(path.c_str()) == 0;
#else
    return ::mkdir(path.c_str(), 0755) == 0;
#endif
}

void remove_directory(const std::string& path) {
#ifdef _WIN32
    _rmdir(path.c_str());
#else
    ::rmdir(path.c_str());
#endif
}

// Direct SQLite access for the checks that inspect the ledger and force failures.
class RawDatabase {
public:
    explicit RawDatabase(const char* path) {
        if (sqlite3_open_v2(path, &handle_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
            const std::string message = handle_ != nullptr ? sqlite3_errmsg(handle_) : "cannot open";
            sqlite3_close(handle_);
            handle_ = nullptr;
            throw std::runtime_error(message);
        }
    }
    ~RawDatabase() { sqlite3_close(handle_); }
    RawDatabase(const RawDatabase&) = delete;
    RawDatabase& operator=(const RawDatabase&) = delete;

    void exec(const char* sql) {
        char* message = nullptr;
        if (sqlite3_exec(handle_, sql, nullptr, nullptr, &message) != SQLITE_OK) {
            std::string text = message != nullptr ? message : sqlite3_errmsg(handle_);
            sqlite3_free(message);
            throw std::runtime_error(text);
        }
    }

    sqlite3_int64 scalar(const char* sql) {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(handle_, sql, -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(handle_));
        }
        const int status = sqlite3_step(statement);
        if (status != SQLITE_ROW && status != SQLITE_DONE) {
            const std::string message = sqlite3_errmsg(handle_);
            sqlite3_finalize(statement);
            throw std::runtime_error(message);
        }
        const sqlite3_int64 result = status == SQLITE_ROW ? sqlite3_column_int64(statement, 0) : 0;
        sqlite3_finalize(statement);
        return result;
    }

    std::string text(const char* sql) {
        sqlite3_stmt* statement = nullptr;
        if (sqlite3_prepare_v2(handle_, sql, -1, &statement, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(handle_));
        }
        std::string result;
        if (sqlite3_step(statement) == SQLITE_ROW) {
            const unsigned char* value = sqlite3_column_text(statement, 0);
            if (value != nullptr) result = reinterpret_cast<const char*>(value);
        }
        sqlite3_finalize(statement);
        return result;
    }

private:
    sqlite3* handle_ = nullptr;
};

dcdc::RewardGrant unlock_grant(const std::string& run_key, dcdc::Id ordinal, const std::string& content_id) {
    return dcdc::RewardGrant{run_key, ordinal, dcdc::RewardKind::unlock, content_id};
}

dcdc::RewardGrant upgrade_grant(const std::string& run_key, dcdc::Id ordinal, const std::string& content_id) {
    return dcdc::RewardGrant{run_key, ordinal, dcdc::RewardKind::upgrade, content_id};
}

void test_first_open_creates_an_empty_profile() {
    remove_database();
    const dcdc::Profile profile = dcdc::load_profile(kDatabase);
    CHECK(profile.unlocks.empty());
    CHECK(profile.upgrades.empty());
    CHECK(file_exists(kDatabase));
    CHECK(!file_exists(std::string(kDatabase) + "-journal")); // no transaction left open

    RawDatabase raw(kDatabase);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM reward_grants"), 0LL);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM unlocks"), 0LL);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM upgrades"), 0LL);

    // A second read of the same database is still empty, not merely missing tables.
    const dcdc::Profile again = dcdc::load_profile(kDatabase);
    CHECK(again.unlocks.empty());
    CHECK(again.upgrades.empty());
}

void test_unlock_and_upgrade_grants() {
    remove_database();
    dcdc::commit_reward(kDatabase, unlock_grant("run-a", 1, "sigil"));
    dcdc::commit_reward(kDatabase, upgrade_grant("run-a", 2, "vigor"));

    dcdc::Profile profile = dcdc::load_profile(kDatabase);
    CHECK_EQ(profile.unlocks.size(), static_cast<std::size_t>(1));
    CHECK(profile.unlocks.count("sigil") == 1);
    CHECK_EQ(profile.upgrades.size(), static_cast<std::size_t>(1));
    if (profile.upgrades.count("vigor") == 1) CHECK_EQ(profile.upgrades.at("vigor"), 1);

    // Each further upgrade grant raises the level by exactly one.
    dcdc::commit_reward(kDatabase, upgrade_grant("run-a", 3, "vigor"));
    profile = dcdc::load_profile(kDatabase);
    if (profile.upgrades.count("vigor") == 1) CHECK_EQ(profile.upgrades.at("vigor"), 2);

    // Another run unlocking the same content keeps a single permanent unlock.
    dcdc::commit_reward(kDatabase, unlock_grant("run-b", 1, "sigil"));
    profile = dcdc::load_profile(kDatabase);
    CHECK_EQ(profile.unlocks.size(), static_cast<std::size_t>(1));
    CHECK(profile.unlocks.count("sigil") == 1);

    // The ledger keeps one row per grant for auditing.
    RawDatabase raw(kDatabase);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM reward_grants"), 4LL);
    CHECK_EQ(raw.text("SELECT kind FROM reward_grants WHERE run_key = 'run-b' AND ordinal = 1"),
             std::string("unlock"));
    CHECK_EQ(raw.text("SELECT content_id FROM reward_grants WHERE run_key = 'run-a' AND ordinal = 2"),
             std::string("vigor"));
}

void test_duplicate_grant_is_idempotent() {
    remove_database();
    const dcdc::RewardGrant grant = upgrade_grant("run-c", 7, "vigor");
    dcdc::commit_reward(kDatabase, grant);
    dcdc::commit_reward(kDatabase, grant);
    dcdc::commit_reward(kDatabase, grant);

    const dcdc::Profile profile = dcdc::load_profile(kDatabase);
    CHECK_EQ(profile.upgrades.size(), static_cast<std::size_t>(1));
    if (profile.upgrades.count("vigor") == 1) CHECK_EQ(profile.upgrades.at("vigor"), 1);

    RawDatabase raw(kDatabase);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM reward_grants"), 1LL);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM upgrades"), 1LL);
}

void test_grant_keys_are_scoped_by_run_and_ordinal() {
    remove_database();
    dcdc::commit_reward(kDatabase, upgrade_grant("run-d", 1, "vigor"));
    // Same ordinal in a different run is a different grant.
    dcdc::commit_reward(kDatabase, upgrade_grant("run-e", 1, "vigor"));
    // The same run may grant more than one reward.
    dcdc::commit_reward(kDatabase, unlock_grant("run-d", 2, "sigil"));
    // Repeating the first grant is still a duplicate.
    dcdc::commit_reward(kDatabase, upgrade_grant("run-d", 1, "vigor"));

    const dcdc::Profile profile = dcdc::load_profile(kDatabase);
    CHECK_EQ(profile.upgrades.size(), static_cast<std::size_t>(1));
    if (profile.upgrades.count("vigor") == 1) CHECK_EQ(profile.upgrades.at("vigor"), 2);
    CHECK(profile.unlocks.count("sigil") == 1);

    RawDatabase raw(kDatabase);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM reward_grants"), 3LL);
}

void test_profile_survives_reopen() {
    remove_database();
    dcdc::commit_reward(kDatabase, unlock_grant("run-f", 1, "sigil"));
    dcdc::commit_reward(kDatabase, upgrade_grant("run-f", 2, "vigor"));

    // Every call opens its own connection, so this is the state a restarted process reads.
    {
        const dcdc::Profile reopened = dcdc::load_profile(kDatabase);
        CHECK(reopened.unlocks.count("sigil") == 1);
        CHECK_EQ(reopened.upgrades.at("vigor"), 1);
    }

    // A later grant continues from the committed profile instead of resetting it.
    dcdc::commit_reward(kDatabase, upgrade_grant("run-g", 1, "vigor"));
    const dcdc::Profile continued = dcdc::load_profile(kDatabase);
    CHECK(continued.unlocks.count("sigil") == 1);
    CHECK_EQ(continued.upgrades.at("vigor"), 2);
}

void test_failed_grant_rolls_back_and_can_be_retried() {
    remove_database();
    (void)dcdc::load_profile(kDatabase); // creates the schema the trigger needs
    {
        // The grant row itself would be written, but applying the upgrade must fail.
        RawDatabase raw(kDatabase);
        raw.exec("CREATE TRIGGER reject_upgrade BEFORE INSERT ON upgrades "
                 "BEGIN SELECT RAISE(ABORT, 'forced failure'); END");
    }

    bool threw = false;
    std::string message;
    try {
        dcdc::commit_reward(kDatabase, upgrade_grant("run-h", 1, "vigor"));
    } catch (const std::runtime_error& error) {
        threw = true;
        message = error.what();
    }
    CHECK(threw);
    CHECK(message.find("forced failure") != std::string::npos);
    CHECK(message.find(kDatabase) != std::string::npos);

    // Nothing half-applied: no upgrade, and no grant key that would block a retry.
    dcdc::Profile after_failure = dcdc::load_profile(kDatabase);
    CHECK(after_failure.upgrades.empty());
    CHECK(after_failure.unlocks.empty());
    {
        RawDatabase raw(kDatabase);
        CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM reward_grants"), 0LL);
        raw.exec("DROP TRIGGER reject_upgrade");
    }

    // Retrying the same pending grant commits it exactly once.
    dcdc::commit_reward(kDatabase, upgrade_grant("run-h", 1, "vigor"));
    const dcdc::Profile retried = dcdc::load_profile(kDatabase);
    CHECK_EQ(retried.upgrades.size(), static_cast<std::size_t>(1));
    if (retried.upgrades.count("vigor") == 1) CHECK_EQ(retried.upgrades.at("vigor"), 1);
    {
        RawDatabase raw(kDatabase);
        CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM reward_grants"), 1LL);
        CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM unlocks WHERE content_id = ''"), 0LL);
    }
}

void test_invalid_grants_are_rejected() {
    remove_database();
    (void)dcdc::load_profile(kDatabase);

    const auto expect_invalid = [](const dcdc::RewardGrant& grant, const std::string& field, int line) {
        try {
            dcdc::commit_reward(kDatabase, grant);
        } catch (const std::invalid_argument& error) {
            const std::string message = error.what();
            if (message.find(field) != std::string::npos) return;
            std::cerr << "metaprogression_tests.cpp:" << line << ": error does not name " << field
                      << ": " << message << "\n";
            ++g_failures;
            return;
        }
        std::cerr << "metaprogression_tests.cpp:" << line << ": invalid grant was accepted\n";
        ++g_failures;
    };
    expect_invalid(unlock_grant("", 1, "sigil"), "run_key", __LINE__);
    expect_invalid(unlock_grant("run-i", 0, "sigil"), "ordinal", __LINE__);
    expect_invalid(unlock_grant("run-i", 1, ""), "content_id", __LINE__);

    const dcdc::Profile profile = dcdc::load_profile(kDatabase);
    CHECK(profile.unlocks.empty());
    CHECK(profile.upgrades.empty());
    RawDatabase raw(kDatabase);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM reward_grants"), 0LL);
}

void test_run_keys_are_unique_across_reopen() {
    remove_database();
    CHECK_EQ(dcdc::allocate_run_key(kDatabase), std::string("run-1"));
    CHECK_EQ(dcdc::allocate_run_key(kDatabase), std::string("run-2"));
    // Every call opens its own connection, so this is what a restarted process sees.
    CHECK_EQ(dcdc::allocate_run_key(kDatabase), std::string("run-3"));

    // Another profile keeps its own identity space.
    const char* const other = "dcdc_profile_test_other.sqlite";
    remove_file(other);
    CHECK_EQ(dcdc::allocate_run_key(other), std::string("run-1"));
    remove_file(other);

    // Allocating identities never touches the reward tables.
    const dcdc::Profile profile = dcdc::load_profile(kDatabase);
    CHECK(profile.unlocks.empty());
    CHECK(profile.upgrades.empty());
    RawDatabase raw(kDatabase);
    CHECK_EQ(raw.scalar("SELECT COUNT(*) FROM reward_grants"), 0LL);
}

void test_unusable_database_path_reports_the_path() {
    remove_database();
    const std::string directory = "dcdc_profile_test_directory";
    remove_directory(directory);
    if (!make_directory(directory)) {
        std::cerr << "metaprogression_tests.cpp: cannot create " << directory << "\n";
        ++g_failures;
        return;
    }

    bool threw = false;
    std::string message;
    try {
        (void)dcdc::load_profile(directory);
    } catch (const std::runtime_error& error) {
        threw = true;
        message = error.what();
    }
    CHECK(threw);
    CHECK(message.find(directory) != std::string::npos);

    remove_directory(directory);
}

} // namespace

int main() {
    try {
        test_first_open_creates_an_empty_profile();
        test_unlock_and_upgrade_grants();
        test_duplicate_grant_is_idempotent();
        test_grant_keys_are_scoped_by_run_and_ordinal();
        test_profile_survives_reopen();
        test_failed_grant_rolls_back_and_can_be_retried();
        test_invalid_grants_are_rejected();
        test_run_keys_are_unique_across_reopen();
        test_unusable_database_path_reports_the_path();
    } catch (const std::exception& error) {
        std::cerr << "metaprogression_tests: unexpected exception: " << error.what() << "\n";
        remove_database();
        return 1;
    }

    remove_database();
    if (g_failures == 0) {
        std::cout << "dcdc metaprogression tests: all checks passed\n";
        return 0;
    }
    std::cerr << "dcdc metaprogression tests: " << g_failures << " check(s) failed\n";
    return 1;
}
