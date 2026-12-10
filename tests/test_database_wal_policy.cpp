#include "DatabaseWalPolicy.h"
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>

namespace {
namespace fs = std::filesystem;
using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

Connection Open(const fs::path& path) {
    sqlite3* database = nullptr;
    const int status = sqlite3_open(path.u8string().c_str(), &database);
    Connection opened(database, sqlite3_close);
    if (status != SQLITE_OK) return {nullptr, sqlite3_close};
    return opened;
}

bool Exec(sqlite3* database, const char* sql) {
    return sqlite3_exec(database, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

int64_t Scalar(sqlite3* database, const char* sql) {
    sqlite3_stmt* raw = nullptr;
    const int status = sqlite3_prepare_v2(database, sql, -1, &raw, nullptr);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(raw, sqlite3_finalize);
    if (status != SQLITE_OK || sqlite3_step(statement.get()) != SQLITE_ROW) return -1;
    return sqlite3_column_int64(statement.get(), 0);
}

uintmax_t WalBytes(const fs::path& path) {
    std::error_code error;
    const auto bytes = fs::file_size(path, error);
    return error ? 0 : bytes;
}
}

int main() {
    using namespace HarkenSearch;
    const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto directory = fs::temp_directory_path() / ("harken-wal-policy-" + std::to_string(unique));
    if (!fs::create_directory(directory)) return 1;
    const auto path = directory / "main.db";
    const auto wal = directory / "main.db-wal";
    int failures = 0;
    auto check = [&](bool condition, const char* message) {
        std::cout << (condition ? "PASS: " : "FAIL: ") << message << '\n';
        failures += !condition;
    };
    auto writer = Open(path);
    if (!writer) return 1;
    check(Exec(writer.get(), "PRAGMA page_size=4096; PRAGMA journal_mode=WAL; PRAGMA wal_autocheckpoint=0;"
                            "CREATE TABLE entries(value BLOB); INSERT INTO entries VALUES(1)") &&
          TryTruncateWal(writer.get(), "main").complete(), "starts with a clean WAL baseline");

    auto reader = Open(path);
    if (!reader) return 1;
    check(Exec(writer.get(), "INSERT INTO entries VALUES(2)") &&
          Exec(reader.get(), "BEGIN") && Scalar(reader.get(), "SELECT count(*) FROM entries") == 2 &&
          Exec(writer.get(), "INSERT INTO entries VALUES(3)"), "a reader retains an older WAL snapshot");
    int pragmaBusy = -1;
    const auto oldStatus = sqlite3_exec(writer.get(), "PRAGMA main.wal_checkpoint(TRUNCATE)",
        [](void* context, int columns, char** values, char**) {
            if (columns == 3 && values[0]) *static_cast<int*>(context) = values[0][0] - '0';
            return 0;
        }, &pragmaBusy, nullptr);
    check(oldStatus == SQLITE_OK && pragmaBusy == 1, "legacy SQL success masks a busy checkpoint");

    sqlite3_busy_timeout(writer.get(), 5000);
    const auto start = std::chrono::steady_clock::now();
    const auto busy = TryTruncateWal(writer.get(), "main");
    const auto elapsed = std::chrono::steady_clock::now() - start;
    check(!busy.complete() && busy.status == SQLITE_BUSY && busy.logFrames > 0 &&
          busy.checkpointedFrames >= 0 && WalBytes(wal) > 0 &&
          elapsed < std::chrono::seconds(2) && Scalar(writer.get(), "PRAGMA busy_timeout") == 5000,
          "busy reclamation defers promptly and restores the normal writer timeout");
    check(Exec(reader.get(), "COMMIT") && TryTruncateWal(writer.get(), "main").complete() &&
          WalBytes(wal) == 0 && Scalar(writer.get(), "SELECT count(*) FROM entries") == 3,
          "retry after the reader leaves reclaims the WAL without losing committed rows");
    reader.reset();

    constexpr auto testLimit = 32768;
    check(SetWalRecycleLimit(writer.get(), "main", testLimit) == SQLITE_OK &&
          Scalar(writer.get(), "PRAGMA main.journal_size_limit") == testLimit &&
          Exec(writer.get(), "INSERT INTO entries VALUES(zeroblob(200000))") && WalBytes(wal) > testLimit,
          "the recycle limit never caps an active WAL transaction");
    check(sqlite3_wal_checkpoint_v2(writer.get(), "main", SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr) == SQLITE_OK &&
          Exec(writer.get(), "INSERT INTO entries VALUES(5)") && WalBytes(wal) <= testLimit &&
          Scalar(writer.get(), "SELECT count(*) FROM entries") == 5,
          "the next WAL cycle trims reusable space to the limit");
    check(Exec(writer.get(), "BEGIN IMMEDIATE") && !TryTruncateWal(writer.get(), "main").complete() &&
          Exec(writer.get(), "ROLLBACK"), "an active writer transaction is never checkpointed");
    writer.reset();
    fs::remove(wal);
    fs::remove(directory / "main.db-shm");
    fs::remove(path);
    fs::remove(directory);
    return failures == 0 ? 0 : 1;
}
