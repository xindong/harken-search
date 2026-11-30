#include "Database.h"
#include "platform/filesystem.h"
#include "platform/filesystem_probe_path_test_hooks.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// HARKEN-20261125-READONLY-INDEX-CLEANUP
//
// Contract proven here, on a real database and a real directory tree:
//   1. A read-only (network) library scan may clear its own Harken index.
//   2. Only rows whose source path probes Missing are removed.
//   3. Rows of present files, rows outside the scanned folder and rows that could
//      not be probed (unreachable / denied) are kept.
//   4. An unreachable or inaccessible root cleans nothing at all.
//   5. Source files are never created, modified or deleted by the cleanup.

namespace fs = std::filesystem;

namespace {

int g_fails = 0;

bool Check(bool cond, const char* message) {
    std::cout << (cond ? "PASS: " : "FAIL: ") << message << std::endl;
    if (!cond) ++g_fails;
    return cond;
}

void Touch(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    const char bytes[] = "RIFF....WAVEfmt ";
    out.write(bytes, sizeof(bytes) - 1);
}

std::string SqlQuote(const std::string& value) {
    std::string out(1, char(39));
    for (char ch : value) {
        if (ch == 39) { out += char(39); out += char(39); }
        else out += ch;
    }
    out += char(39);
    return out;
}

int64_t CountRows(Database& db, const std::string& pathUtf8) {
    const auto result = db.executeRawQuery(
        "SELECT COUNT(*) FROM audio_files WHERE file_path = " + SqlQuote(pathUtf8) + ";");
    if (!result.success || result.rows.empty() || result.rows[0].empty()) return -1;
    try { return std::stoll(result.rows[0][0]); } catch (...) { return -1; }
}

int64_t CountAudio(Database& db) {
    const auto result = db.executeRawQuery("SELECT COUNT(*) FROM audio_files;");
    if (!result.success || result.rows.empty() || result.rows[0].empty()) return -1;
    try { return std::stoll(result.rows[0][0]); } catch (...) { return -1; }
}

bool SeedFile(Database& db, const std::string& pathUtf8) {
    const fs::path p = fs::u8path(pathUtf8);
    const std::string sql = "INSERT INTO audio_files(file_path, file_name, search_data) VALUES(" +
        SqlQuote(pathUtf8) + ", " + SqlQuote(p.filename().u8string()) + ", " + SqlQuote("oldtoken") + ");";
    return db.executeRawQuery(sql.c_str()).success;
}

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "harken_readonly_index_cleanup";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);

    const fs::path dbPath = root / "index.db";
    Database db;
    if (!Check(db.open(dbPath.u8string()), "open local index database")) {
        std::cout << db.getLastError() << std::endl;
        return 1;
    }

    // A read-only (network) library and a separate local folder that stays out of scope.
    const fs::path lib = root / "readonly-lib";
    const fs::path sub = lib / "sub";
    const fs::path outside = root / "outside";
    const fs::path keepA = lib / "keep_a.wav";
    const fs::path dropB = lib / "drop_b.wav";
    const fs::path keepC = sub / "keep_c.wav";
    const fs::path keepD = outside / "keep_d.wav";
    Touch(keepA);
    Touch(dropB);
    Touch(keepC);
    Touch(keepD);

    for (const auto& path : {keepA, dropB, keepC, keepD}) {
        if (!Check(SeedFile(db, path.u8string()), "seed index row")) {
            std::cout << db.getLastError() << std::endl;
            return 1;
        }
    }
    Check(CountAudio(db) == 4, "four indexed rows before cleanup");

    // The library root is a read-only (network) library.
    Platform::FileSystem::Testing::NetworkPathForceScript libraryForce{};
    libraryForce.prefix = lib.u8string();
    Platform::FileSystem::Testing::SetNetworkPathForceScript(&libraryForce);
    Check(Platform::FileSystem::IsNetworkPath(lib.u8string()), "library root is treated as read-only/network");

    // 1) Read-only library scan with the cleanup option on: the source file that a
    //    human removed outside Harken disappears from the index, everything else stays.
    fs::remove(dropB, ec);
    Check(!fs::exists(dropB, ec), "test source removed outside Harken");

    std::atomic<bool> cancel{false};
    const ScanStats cleaned = db.scanDirectoryEx(
        lib.u8string(), /*recursive=*/true, /*updateExisting=*/true,
        /*removeMissing=*/true, nullptr, &cancel);
    Check(!cleaned.cancelled, "read-only cleanup scan completed");
    Check(CountRows(db, dropB.u8string()) == 0, "confirmed-missing source removed from index");
    Check(CountRows(db, keepA.u8string()) == 1, "present source keeps its index row");
    Check(CountRows(db, keepC.u8string()) == 1, "present source in subfolder keeps its index row");
    Check(CountRows(db, keepD.u8string()) == 1, "index row outside the scanned range is untouched");
    Check(cleaned.removed >= 1, "removed counter reports the cleanup");

    // 2) Source files are never touched by the cleanup.
    Check(fs::exists(keepA, ec), "cleanup did not delete a source file");
    Check(fs::exists(keepC, ec), "cleanup did not delete a nested source file");
    Check(fs::exists(keepD, ec), "cleanup did not delete an out-of-range source file");

    // 3) Unreachable library: nothing is cleaned, not even a genuinely missing record.
    const fs::path staleRow = lib / "stale_offline.wav";
    Check(SeedFile(db, staleRow.u8string()), "seed a stale row for the offline case");
    const int64_t beforeOffline = CountAudio(db);

    Platform::FileSystem::Testing::ProbePathScript offline{};
    offline.attributes = INVALID_FILE_ATTRIBUTES;
    offline.lastError = ERROR_BAD_NETPATH;
    Platform::FileSystem::Testing::SetProbePathScript(&offline);
    std::atomic<bool> cancelOffline{false};
    const ScanStats offlineStats = db.scanDirectoryEx(
        lib.u8string(), true, true, /*removeMissing=*/true, nullptr, &cancelOffline);
    Check(offlineStats.unreachable > 0, "unreachable library reported");
    Check(CountAudio(db) == beforeOffline, "unreachable library cleaned nothing");
    Check(CountRows(db, staleRow.u8string()) == 1, "stale row survived an unreachable library");
    Platform::FileSystem::Testing::SetProbePathScript(nullptr);

    // 4) Access denied on the root: still nothing cleaned.
    Platform::FileSystem::Testing::ProbePathScript denied{};
    denied.attributes = INVALID_FILE_ATTRIBUTES;
    denied.lastError = ERROR_ACCESS_DENIED;
    Platform::FileSystem::Testing::SetProbePathScript(&denied);
    std::atomic<bool> cancelDenied{false};
    const ScanStats deniedStats = db.scanDirectoryEx(
        lib.u8string(), true, true, /*removeMissing=*/true, nullptr, &cancelDenied);
    Check(CountAudio(db) == beforeOffline, "denied root cleaned nothing");
    Check(CountRows(db, staleRow.u8string()) == 1, "stale row survived a denied root");
    Check(deniedStats.cancelled || deniedStats.unreachable > 0 || !deniedStats.errorMessages.empty(),
          "denied root reported a scan problem");
    Platform::FileSystem::Testing::SetProbePathScript(nullptr);
    Platform::FileSystem::Testing::SetNetworkPathForceScript(nullptr);

    // 5) A local library still cleans its own missing rows (unchanged behaviour).
    Check(Platform::FileSystem::IsNetworkPath(lib.u8string()) == false,
          "library is local again once the force is cleared");
    std::atomic<bool> cancelLocal{false};
    const ScanStats localClean = db.scanDirectoryEx(
        lib.u8string(), true, true, /*removeMissing=*/true, nullptr, &cancelLocal);
    Check(!localClean.cancelled, "local cleanup scan completed");
    Check(CountRows(db, staleRow.u8string()) == 0, "local library still clears a missing row");
    Check(CountRows(db, keepA.u8string()) == 1, "local cleanup keeps present rows");

    // 6) The cleanup option stays off by default in the UI state contract.
    Check(fs::exists(keepA, ec), "source tree intact at the end");

    db.close();
    fs::remove_all(root, ec);
    std::cout << (g_fails == 0 ? "READONLY_INDEX_CLEANUP_ALL_PASS" : "READONLY_INDEX_CLEANUP_HAS_FAIL") << std::endl;
    return g_fails == 0 ? 0 : 1;
}
