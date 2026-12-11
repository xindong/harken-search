#include "SimilarityAnalysisStore.h"
#include "SqliteNaturalCollation.h"
#include "sqlite3.h"
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
namespace fs = std::filesystem;
using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

Connection Open(const fs::path& path, int flags) {
    sqlite3* raw = nullptr;
    const int result = sqlite3_open_v2(path.u8string().c_str(), &raw, flags, nullptr);
    Connection database(raw, sqlite3_close);
    if (result != SQLITE_OK) throw std::runtime_error(raw ? sqlite3_errmsg(raw) : sqlite3_errstr(result));
    sqlite3_busy_timeout(database.get(), 1000);
    if (HarkenSearch::RegisterSqliteNaturalCollation(database.get()) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(database.get()));
    return database;
}

void CopySnapshot(const fs::path& source, const fs::path& destination) {
    const auto input = Open(source, SQLITE_OPEN_READONLY);
    const auto output = Open(destination, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    auto* backup = sqlite3_backup_init(output.get(), "main", input.get(), "main");
    if (!backup) throw std::runtime_error(sqlite3_errmsg(output.get()));
    const int copied = sqlite3_backup_step(backup, -1);
    const int finished = sqlite3_backup_finish(backup);
    if (copied != SQLITE_DONE || finished != SQLITE_OK)
        throw std::runtime_error(sqlite3_errstr(copied != SQLITE_DONE ? copied : finished));
}

void Execute(sqlite3* database, const char* sql) {
    if (sqlite3_exec(database, sql, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error(sqlite3_errmsg(database));
}

void Verify(sqlite3* database) {
    sqlite3_stmt* raw = nullptr;
    const auto status = sqlite3_prepare_v2(database, "PRAGMA main.integrity_check", -1, &raw, nullptr);
    Statement check(raw, sqlite3_finalize);
    if (status != SQLITE_OK || sqlite3_step(check.get()) != SQLITE_ROW)
        throw std::runtime_error(sqlite3_errmsg(database));
    const auto* result = sqlite3_column_text(check.get(), 0);
    if (!result || std::string(reinterpret_cast<const char*>(result)) != "ok" ||
        sqlite3_step(check.get()) != SQLITE_DONE)
        throw std::runtime_error("integrity check failed");
}

int Run(const fs::path& source, const fs::path& destination) {
    try {
        if (source.filename() != "main.db" || !fs::is_regular_file(source))
            throw std::runtime_error("source must be an existing Harken main.db");
        if (!fs::create_directory(destination))
            throw std::runtime_error("output directory already exists");

        const auto staging = destination / "main.pending.db";
        std::cout << "Copying source database..." << std::endl;
        CopySnapshot(source, staging);
        const auto originalSize = fs::file_size(staging);
        int64_t migrated = 0;
        {
            auto output = Open(staging, SQLITE_OPEN_READWRITE);
            Execute(output.get(), "PRAGMA journal_mode=DELETE");
            std::cout << "Compressing acoustic analysis..." << std::endl;
            std::string error;
            migrated = HarkenSearch::SimilarityAnalysisStore::MigrateAcousticStorage(output.get(), error);
            if (migrated < 0) throw std::runtime_error(error);
            if (migrated > 0) {
                std::cout << "Reclaiming space in the copy..." << std::endl;
                Execute(output.get(), "VACUUM");
            }
            std::cout << "Checking the copy..." << std::endl;
            Verify(output.get());
        }
        for (const char* name : {"blobs.db", "waveforms.db"}) {
            const auto companion = source.parent_path() / name;
            if (fs::exists(companion)) CopySnapshot(companion, destination / name);
        }
        const auto finalSize = fs::file_size(staging);
        fs::rename(staging, destination / "main.db");
        std::cout << "migrated_rows=" << migrated << " main_bytes_before=" << originalSize
                  << " main_bytes_after=" << finalSize << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    if (argc == 3) return Run(fs::path(argv[1]), fs::path(argv[2]));
    std::cerr << "Usage: HarkenSimilarityMaintenance <source main.db> <new output directory>\n";
    return 2;
}
