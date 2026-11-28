// SQLite implementation of the permanent reward ledger.
//
// A grant is identified by its run key and ordinal, so replaying the same grant after a
// retry, a reconnect or a process restart leaves the profile unchanged. The grant key and
// its effect are written in one transaction: a failure rolls both back and the caller may
// retry the same grant. Active runs are deliberately not stored here; only the permanent
// unlocks and upgrade levels survive the process.
//
// The module boundary is described in engine/include/metaprogression.hpp.

#include "metaprogression.hpp"

#include <sqlite3.h>

#include <cstdint>
#include <limits>
#include <stdexcept>
#include <string>

namespace dcdc {
namespace {

// Give a concurrent reader or writer a chance to finish instead of failing immediately.
constexpr int kBusyTimeoutMilliseconds = 5000;

// Created on every open. Every statement is idempotent so an existing profile is untouched.
const char* const kSchema = R"sql(
CREATE TABLE IF NOT EXISTS reward_grants (
    run_key    TEXT    NOT NULL,
    ordinal    INTEGER NOT NULL CHECK (ordinal >= 1),
    kind       TEXT    NOT NULL CHECK (kind IN ('unlock', 'upgrade')),
    content_id TEXT    NOT NULL,
    PRIMARY KEY (run_key, ordinal)
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS unlocks (
    content_id TEXT PRIMARY KEY
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS upgrades (
    upgrade_id TEXT PRIMARY KEY,
    level      INTEGER NOT NULL CHECK (level >= 1)
) WITHOUT ROWID;
CREATE TABLE IF NOT EXISTS profile_state (
    key   TEXT PRIMARY KEY,
    value INTEGER NOT NULL CHECK (value >= 1)
) WITHOUT ROWID;
)sql";

const char* kind_name(RewardKind kind) {
    switch (kind) {
    case RewardKind::unlock: return "unlock";
    case RewardKind::upgrade: return "upgrade";
    }
    throw std::invalid_argument("reward grant: unknown kind");
}

// Owns one SQLite connection and keeps the path for error messages.
class Database {
public:
    explicit Database(const std::string& path) : path_(path) {
        const int status = sqlite3_open_v2(path.c_str(), &handle_,
                                           SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
        if (status != SQLITE_OK) {
            const std::string message =
                handle_ != nullptr ? sqlite3_errmsg(handle_) : sqlite3_errstr(status);
            sqlite3_close(handle_);
            handle_ = nullptr;
            throw std::runtime_error(path + ": cannot open the profile database: " + message);
        }
        sqlite3_busy_timeout(handle_, kBusyTimeoutMilliseconds);
    }
    ~Database() {
        if (handle_ != nullptr) sqlite3_close(handle_);
    }
    Database(const Database&) = delete;
    Database& operator=(const Database&) = delete;

    sqlite3* handle() const { return handle_; }
    const std::string& path() const { return path_; }

    // Run SQL that returns no rows; throws with the SQLite message on failure.
    void execute(const char* sql) {
        char* message = nullptr;
        if (sqlite3_exec(handle_, sql, nullptr, nullptr, &message) != SQLITE_OK) {
            std::string text = message != nullptr ? message : sqlite3_errmsg(handle_);
            sqlite3_free(message);
            throw std::runtime_error(path_ + ": " + text);
        }
    }
    // Best-effort rollback while unwinding an error; never throws.
    void rollback() noexcept { sqlite3_exec(handle_, "ROLLBACK", nullptr, nullptr, nullptr); }

private:
    std::string path_;
    sqlite3* handle_ = nullptr;
};

class Statement {
public:
    Statement(Database& database, const char* sql) : database_(database) {
        if (sqlite3_prepare_v2(database.handle(), sql, -1, &handle_, nullptr) != SQLITE_OK) {
            throw std::runtime_error(database.path() + ": " + sqlite3_errmsg(database.handle()));
        }
    }
    ~Statement() {
        if (handle_ != nullptr) sqlite3_finalize(handle_);
    }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void bind_text(int index, const std::string& value) {
        if (sqlite3_bind_text(handle_, index, value.c_str(), static_cast<int>(value.size()),
                              SQLITE_TRANSIENT) != SQLITE_OK) {
            throw_error();
        }
    }
    void bind_int64(int index, sqlite3_int64 value) {
        if (sqlite3_bind_int64(handle_, index, value) != SQLITE_OK) throw_error();
    }
    // Step once for a statement that changes state and returns no rows.
    void run() {
        if (sqlite3_step(handle_) != SQLITE_DONE) throw_error();
    }
    // Step once for a query: true when a row is available, false at the end.
    bool next() {
        const int status = sqlite3_step(handle_);
        if (status == SQLITE_ROW) return true;
        if (status == SQLITE_DONE) return false;
        throw_error();
        return false; // throw_error() does not return
    }
    sqlite3_int64 integer(int column) const { return sqlite3_column_int64(handle_, column); }
    std::string text(int column) const {
        const unsigned char* value = sqlite3_column_text(handle_, column);
        return value == nullptr ? std::string() : std::string(reinterpret_cast<const char*>(value));
    }

private:
    [[noreturn]] void throw_error() const {
        throw std::runtime_error(database_.path() + ": " + sqlite3_errmsg(database_.handle()));
    }

    Database& database_;
    sqlite3_stmt* handle_ = nullptr;
};

// One write transaction. commit() makes the grant durable; leaving the scope early rolls back.
class Transaction {
public:
    explicit Transaction(Database& database) : database_(database) {
        database_.execute("BEGIN IMMEDIATE");
    }
    ~Transaction() {
        if (!committed_) database_.rollback();
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit() {
        database_.execute("COMMIT");
        committed_ = true;
    }

private:
    Database& database_;
    bool committed_ = false;
};

void create_schema(Database& database) { database.execute(kSchema); }

// Apply one new grant. The caller has already inserted its key in the same transaction.
void apply_grant(Database& database, const RewardGrant& grant) {
    switch (grant.kind) {
    case RewardKind::unlock: {
        // Another run may already have unlocked this content ID; the set stays the same.
        Statement statement(database, "INSERT OR IGNORE INTO unlocks (content_id) VALUES (?1)");
        statement.bind_text(1, grant.content_id);
        statement.run();
        return;
    }
    case RewardKind::upgrade: {
        Statement statement(database,
                            "INSERT INTO upgrades (upgrade_id, level) VALUES (?1, 1) "
                            "ON CONFLICT(upgrade_id) DO UPDATE SET level = level + 1");
        statement.bind_text(1, grant.content_id);
        statement.run();
        return;
    }
    }
    throw std::invalid_argument("reward grant: unknown kind");
}

void validate(const RewardGrant& grant) {
    if (grant.run_key.empty()) throw std::invalid_argument("reward grant: run_key must not be empty");
    if (grant.ordinal == 0) throw std::invalid_argument("reward grant: ordinal starts at 1");
    if (grant.ordinal > static_cast<Id>(std::numeric_limits<sqlite3_int64>::max())) {
        throw std::invalid_argument("reward grant: ordinal is too large to store");
    }
    if (grant.content_id.empty()) throw std::invalid_argument("reward grant: content_id must not be empty");
    (void)kind_name(grant.kind); // Reject an out-of-range enum before touching the database.
}

} // namespace

Profile load_profile(const std::string& database_path) {
    Database database(database_path);
    create_schema(database);

    Profile profile;
    {
        Statement statement(database, "SELECT content_id FROM unlocks ORDER BY content_id");
        while (statement.next()) profile.unlocks.insert(statement.text(0));
    }
    {
        Statement statement(database, "SELECT upgrade_id, level FROM upgrades ORDER BY upgrade_id");
        while (statement.next()) {
            profile.upgrades[statement.text(0)] = static_cast<int>(statement.integer(1));
        }
    }
    return profile;
}

std::string allocate_run_key(const std::string& database_path) {
    Database database(database_path);
    create_schema(database);
    Transaction transaction(database);

    {
        Statement statement(database,
                            "INSERT INTO profile_state (key, value) VALUES ('run_sequence', 1) "
                            "ON CONFLICT(key) DO UPDATE SET value = value + 1");
        statement.run();
    }

    sqlite3_int64 sequence = 0;
    {
        Statement statement(database, "SELECT value FROM profile_state WHERE key = 'run_sequence'");
        if (!statement.next()) throw std::runtime_error(database.path() + ": the run sequence is missing");
        sequence = statement.integer(0);
    }
    transaction.commit();

    // The transaction owns the rollback until here, so a failed read leaves no consumed identity.
    return "run-" + std::to_string(sequence);
}

void commit_reward(const std::string& database_path, const RewardGrant& grant) {
    validate(grant);

    Database database(database_path);
    create_schema(database);
    Transaction transaction(database);

    // Only a new key applies its effect. A duplicate key is a harmless retry of a grant that
    // is already durable, so it neither errors nor changes the profile.
    bool is_new = false;
    {
        Statement statement(database,
                            "INSERT INTO reward_grants (run_key, ordinal, kind, content_id) "
                            "VALUES (?1, ?2, ?3, ?4) "
                            "ON CONFLICT(run_key, ordinal) DO NOTHING");
        statement.bind_text(1, grant.run_key);
        statement.bind_int64(2, static_cast<sqlite3_int64>(grant.ordinal));
        statement.bind_text(3, kind_name(grant.kind));
        statement.bind_text(4, grant.content_id);
        statement.run();
        is_new = sqlite3_changes(database.handle()) == 1;
    }
    if (is_new) apply_grant(database, grant);

    // The key and its effect become visible together, so a restart sees either both or neither.
    transaction.commit();
}

} // namespace dcdc
