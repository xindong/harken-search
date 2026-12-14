#include "Database.h"
#include "UcsMetadataCsv.h"
#include "UcsSubcategory.h"
#include "sqlite3.h"

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <future>
#include <thread>

namespace fs = std::filesystem;

namespace {
int failures = 0;
int checks = 0;

void Check(bool condition, const std::string& description) {
    ++checks;
    std::cout << (condition ? "PASS: " : "FAIL: ") << description << '\n';
    if (!condition) ++failures;
}

std::string Scalar(const Database::SqlResult& result) {
    if (!result.success || result.rows.empty() || result.rows.front().empty()) return {};
    return result.rows.front().front();
}

int64_t ExpectedIndexRows(Database& db) {
    const auto result = db.executeRawQuery("SELECT subcategory, user_subcategory FROM audio_files");
    if (!result.success) return -1;
    int64_t expected = 0;
    for (const auto& row : result.rows) {
        expected += static_cast<int64_t>(UcsSubcategory::SplitValues(row[0]).size());
        expected += static_cast<int64_t>(UcsSubcategory::SplitValues(row[1]).size());
    }
    return expected;
}

int BinaryCollation(void*, int leftLength, const void* leftBytes, int rightLength, const void* rightBytes) {
    const int commonLength = std::min(leftLength, rightLength);
    const int compared = std::memcmp(leftBytes, rightBytes, static_cast<size_t>(commonLength));
    if (compared != 0) return compared;
    return leftLength < rightLength ? -1 : leftLength > rightLength ? 1 : 0;
}

bool RawExec(sqlite3* db, const std::string& sql, std::string& error) {
    char* message = nullptr;
    const int rc = sqlite3_exec(db, sql.c_str(), nullptr, nullptr, &message);
    if (rc == SQLITE_OK) return true;
    error = message ? message : sqlite3_errmsg(db);
    if (message) sqlite3_free(message);
    return false;
}

bool HasColumn(sqlite3* db, const char* table, const char* column) {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db, (std::string("PRAGMA table_info(") + table + ")").c_str(),
                           -1, &statement, nullptr) != SQLITE_OK) return false;
    bool found = false;
    while (sqlite3_step(statement) == SQLITE_ROW) {
        const char* name = reinterpret_cast<const char*>(sqlite3_column_text(statement, 1));
        if (name && std::string(name) == column) { found = true; break; }
    }
    sqlite3_finalize(statement);
    return found;
}

bool HasObject(sqlite3* db, const char* type, const char* name) {
    sqlite3_stmt* statement = nullptr;
    if (sqlite3_prepare_v2(db,
            "SELECT 1 FROM sqlite_master WHERE type=? AND name=? LIMIT 1",
            -1, &statement, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_text(statement, 1, type, -1, SQLITE_STATIC);
    sqlite3_bind_text(statement, 2, name, -1, SQLITE_STATIC);
    const bool found = sqlite3_step(statement) == SQLITE_ROW;
    sqlite3_finalize(statement);
    return found;
}

bool AddFile(Database& db, const std::string& path,
             const std::string& vendorSubcategory,
             const std::string& userSubcategory,
             const std::string& userCategory,
             const std::string& vendorCategory,
             const std::string& catId = {}) {
    AudioRecord record;
    record.filePath = path;
    record.fileName = fs::u8path(path).filename().u8string();
    record.extension = ".wav";
    record.format = "WAV";
    record.sampleRate = 48000;
    record.channels = 2;
    record.durationSeconds = 1.0f;
    record.meta["subcategory"] = vendorSubcategory;
    record.meta["user_category"] = userCategory;
    record.meta["vendor_category"] = vendorCategory;
    if (!catId.empty()) record.meta["cat_id"] = catId;
    if (!userSubcategory.empty()) record.meta["user_subcategory"] = userSubcategory;
    return db.addFile(record);
}

std::string CsvRow(const std::string& path, const std::string& category, const std::string& subcategory) {
    return UcsMetadataCsv::EscapeField(path) + "," +
           UcsMetadataCsv::EscapeField(category) + "," +
           UcsMetadataCsv::EscapeField(subcategory) + "\r\n";
}

// Minimal PCM WAV (mono, 8-bit, 48 kHz, one second) so the real scan path can read it.
bool WriteTinyWav(const fs::path& path) {
    constexpr uint32_t kSampleRate = 48000;
    constexpr uint32_t kSampleCount = kSampleRate;
    constexpr uint16_t kChannels = 1;
    constexpr uint16_t kBitsPerSample = 8;
    const uint32_t dataBytes = kSampleCount * kChannels * (kBitsPerSample / 8);
    std::vector<char> header(44, 0);
    auto put32 = [&](size_t offset, uint32_t value) { std::memcpy(header.data() + offset, &value, 4); };
    auto put16 = [&](size_t offset, uint16_t value) { std::memcpy(header.data() + offset, &value, 2); };
    std::memcpy(header.data(), "RIFF", 4);
    put32(4, 36 + dataBytes);
    std::memcpy(header.data() + 8, "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1);
    put16(22, kChannels);
    put32(24, kSampleRate);
    put32(28, kSampleRate * kChannels * (kBitsPerSample / 8));
    put16(32, kChannels * (kBitsPerSample / 8));
    put16(34, kBitsPerSample);
    std::memcpy(header.data() + 36, "data", 4);
    put32(40, dataBytes);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(header.data(), static_cast<std::streamsize>(header.size()));
    out.write(std::vector<char>(dataBytes, 0).data(), static_cast<std::streamsize>(dataBytes));
    return out.good();
}
bool WaitForUcsStartupRepair(Database& database, Database::UcsIndexStartupState expected) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (database.ucsIndexStartupState() == Database::UcsIndexStartupState::Pending &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return database.ucsIndexStartupState() == expected;
}

void CheckDeferredUcsStartupRepair(const fs::path& root) {
    using Policy = Database::UcsIndexOpenPolicy;
    using Status = Database::UcsIndexStartupState;
    const auto path = (root / "startup-dirty.db").u8string();
    const auto otherPath = (root / "startup-other.db").u8string();
    constexpr auto dirtySql = "SELECT value FROM app_meta WHERE key='subcategory_index_dirty'";
    {
        Database other;
        Check(other.open(otherPath, true), "prepares an independent switch target");
    }
    Database database;
    if (!database.open(path, true)) {
        Check(false, "opens deferred UCS startup fixture");
        return;
    }
    std::string error;
    Check(AddFile(database, (root / "startup.wav").u8string(), "Forest", "", "", ""),
          "seeds a UCS result before making the index stale");
    Check(RawExec(database.db(),
          "UPDATE app_meta SET value='1' WHERE key='subcategory_index_dirty';"
          "UPDATE audio_files SET subcategory='Metal';"
          "DROP TRIGGER trg_subcategory_index_ai;", error),
          "marks stale rows and removes a trigger to match the dirty startup fixture");
    database.close();

    Check(database.open(path, true, Policy::DeferDirtyRepair), "opens current dirty schema without repairing");
    Check(database.ucsIndexStartupState() == Status::Pending, "holds repair until requested after presentation");
    Check(HasObject(database.db(), "trigger", "trg_subcategory_index_ai"),
          "restores the existing trigger before publishing the library");
    Check(Scalar(database.executeRawQuery(dirtySql)) == "1", "opening did not clear the dirty marker");
    Check(Scalar(database.executeRawQuery("SELECT normalized_value FROM subcategory_index")) == "FOREST",
          "deferred fixture still has stale index rows");
    Check(database.getUcsSubcategoryFacets(20).empty() &&
          database.getUcsSubcategoryFacetValues("FOREST").empty(),
          "UCS facet and hover readers cannot expose stale rows while pending");
    Check(database.getFileCount() == 1, "normal library rows remain available");
    std::atomic<bool> scanCancelled{false};
    std::promise<void> scanRequested;
    auto scanRequestStarted = scanRequested.get_future();
    auto earlyScan = std::async(std::launch::async, [&] {
        Database scan;
        scanRequested.set_value();
        return scan.openForScan(path, database, [] { return false; });
    });
    scanRequestStarted.wait();
    Check(earlyScan.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout,
          "a scan requested at first paint waits instead of failing on pending UCS repair");

    std::promise<void> cancelScanRequested;
    auto cancelScanStarted = cancelScanRequested.get_future();
    auto cancelledScan = std::async(std::launch::async, [&] {
        Database scan;
        cancelScanRequested.set_value();
        return scan.openForScan(path, database, [&] {
            return scanCancelled.load(std::memory_order_acquire);
        });
    });
    cancelScanStarted.wait();
    Check(cancelledScan.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout,
          "the queued scan has not started writing before it can be cancelled");
    scanCancelled.store(true, std::memory_order_release);
    Check(cancelledScan.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready,
          "cancelling a waiting scan does not require the startup repair to finish");
    const auto initialRevision = database.dataRevision();
    database.startDeferredUcsIndexRepair();
    Check(WaitForUcsStartupRepair(database, Status::Ready), "publishes ready after background commit");
    Check(earlyScan.get(), "the same scan opens after startup repair commits without a retry from the user");
    Check(!cancelledScan.get(), "the cancelled scan does not open the library");
    Check(database.dataRevision() > initialRevision, "invalidates cached results after repair");
    Check(Scalar(database.executeRawQuery(dirtySql)) == "0", "successful repair commits the clean marker");
    SearchFilter filter;
    filter.ucsSubcategoryValue = "METAL";
    Check(database.searchFiles(filter, 20, 0).size() == 1 &&
          database.getUcsSubcategoryFacetValues("METAL").size() == 1 &&
          database.getUcsSubcategoryFacetValues("FOREST").empty(),
          "post-commit results and raw spelling come from repaired rows");

    Check(RawExec(database.db(),
          "UPDATE app_meta SET value='1' WHERE key='subcategory_index_dirty';"
          "CREATE TRIGGER fail_deferred_ucs_repair BEFORE INSERT ON subcategory_index "
          "BEGIN SELECT RAISE(ABORT, 'startup fixture induced failure'); END;", error),
          "prepares a transactional failure");
    Check(database.open(path, true, Policy::DeferDirtyRepair), "dirty startup remains open before a repair failure");
    database.startDeferredUcsIndexRepair();
    Check(WaitForUcsStartupRepair(database, Status::Failed), "reports failure instead of publishing stale results");
    Check(Scalar(database.executeRawQuery(dirtySql)) == "1" &&
          Scalar(database.executeRawQuery("SELECT normalized_value FROM subcategory_index")) == "METAL" &&
          database.getUcsSubcategoryFacets(20).empty(),
          "repair failure rolls back data and leaves the derived index unavailable");
    Check(RawExec(database.db(), "DROP TRIGGER IF EXISTS fail_deferred_ucs_repair", error),
          "removes failure injection from the disposable fixture");
    Check(RawExec(database.db(),
          "CREATE TRIGGER slow_deferred_ucs_repair BEFORE INSERT ON subcategory_index "
          "BEGIN SELECT (WITH RECURSIVE step(n) AS (VALUES(0) UNION ALL "
          "SELECT n+1 FROM step WHERE n<100000000) SELECT sum(n) FROM step); END;", error),
          "prepares a long SQLite statement to exercise in-transaction cancellation");
    Check(database.open(path, true, Policy::DeferDirtyRepair), "opens a dirty library for cancellation");

    sqlite3* observer = nullptr;
    const bool openedObserver = sqlite3_open(path.c_str(), &observer) == SQLITE_OK;
    Check(openedObserver, "opens an independent observer for the old library");
    database.startDeferredUcsIndexRepair();
    bool repairWriting = false;
    const auto writerDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (openedObserver && std::chrono::steady_clock::now() < writerDeadline) {
        const int result = sqlite3_exec(observer, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr);
        if (result == SQLITE_BUSY) {
            repairWriting = true;
            break;
        }
        if (result != SQLITE_OK) break;
        RawExec(observer, "ROLLBACK", error);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    Check(repairWriting && database.ucsIndexStartupState() == Status::Pending,
          "repair is already in its background write transaction");
    const auto closeStart = std::chrono::steady_clock::now();
    database.close();
    const auto closeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - closeStart).count();
    Check(closeMs < 3000,
          "closing the old library interrupts the in-flight repair: " +
          std::to_string(closeMs) + "ms");
    Check(database.open(otherPath, true), "opens the next library after cancelling the old repair");
    Check(database.ucsIndexStartupState() == Status::Ready && database.getFileCount() == 0,
          "cancelled old library cannot publish status or results into a new library");
    Check(database.openReadOnly(path) && Scalar(database.executeRawQuery(dirtySql)) == "1",
          "cancelled library remains dirty on disk");
    database.close();
    if (observer) {
        Check(RawExec(observer, "DROP TRIGGER IF EXISTS slow_deferred_ucs_repair", error),
              "removes the long statement before testing recovery");
        sqlite3_close(observer);
    }
    Check(database.open(path, true) &&
          Scalar(database.executeRawQuery(dirtySql)) == "0" &&
          database.searchFiles(filter, 20, 0).size() == 1,
          "reopening a cancelled library recovers the original result via the normal repair");
}
} // namespace

int testUcsSubcategoryDatabase() {
    const fs::path root = fs::current_path() / "ucs_subcategory_db_test";
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root / "library", ec);
    Check(!ec, "creates isolated fixture under the E:/tmp build directory");
    const fs::path dbPath = root / "library" / "fixture.db";

    Database database;
    const bool opened = database.open(dbPath.u8string(), true);
    Check(opened, "opens a fresh isolated database and applies the UCS schema: " + database.getLastError());
    if (!opened) return failures == 0 ? 1 : failures;

    const std::string bothPath = (root / "library" / "impact, heavy.wav").u8string();
    const std::string vendorOnlyPath = (root / "library" / "vendor.wav").u8string();
    const std::string userOnlyPath = (root / "library" / "user.wav").u8string();
    const std::string neitherPath = (root / "library" / "empty.wav").u8string();
    Check(AddFile(database, bothPath, " Forest,FOREST,, Metal ", "Custom, custom", "Props", "VendorOnly", "DOORWood"),
          "inserts a file with vendor and user multi-values");
    Check(AddFile(database, vendorOnlyPath, "Forest", "", "", "VendorOnly", "DOORWood"),
          "inserts vendor-only state");
    Check(AddFile(database, userOnlyPath, "", "Forest", "Props", "VendorOnly", "FEETGrvl"),
          "inserts user-only state");
    Check(AddFile(database, neitherPath, "", "", "", "VendorOnly"),
          "inserts neither-source state");

    SearchFilter catIdFilter;
    catIdFilter.keyword = "catid:doorwood";
    const auto catIdMatches = database.searchFiles(catIdFilter, 20, 0);
    Check(database.searchFilesCount(catIdFilter) == 2 && catIdMatches.size() == 2 &&
          std::all_of(catIdMatches.begin(), catIdMatches.end(), [&](const AudioRecord& record) {
              return record.filePath == bothPath || record.filePath == vendorOnlyPath;
          }), "CatID filters the stored code case-insensitively in both results and count");
    catIdFilter.keyword = "catid:DOOR%";
    Check(database.searchFilesCount(catIdFilter) == 0, "CatID treats wildcard characters as literals");
    catIdFilter.keyword = "catid:DOORWood OR catid:FEETGrvl";
    Check(database.searchFilesCount(catIdFilter) == 3, "CatID supports OR between field queries");
    catIdFilter.keyword = "cat_id:DOORWood name:vendor";
    Check(database.searchFilesCount(catIdFilter) == 1, "CatID combines with a text field filter");
    catIdFilter.keyword = "NOT catid:DOORWood";
    Check(database.searchFilesCount(catIdFilter) == 2, "CatID exclusion preserves files without a code");

    auto rows = database.executeRawQuery(
        "SELECT COUNT(*) FROM subcategory_index WHERE file_id=(SELECT id FROM audio_files WHERE file_path='" +
        bothPath + "')");
    Check(Scalar(rows) == "3", "derived index splits, trims, folds case, drops blanks, and deduplicates per source");
    auto eqp = database.executeRawQuery(
        "EXPLAIN QUERY PLAN SELECT file_id FROM subcategory_index INDEXED BY idx_subcategory_lookup "
        "WHERE normalized_value GLOB 'FOR*' AND source='vendor'");
    Check(eqp.success && !eqp.rows.empty() &&
          eqp.rows.front().back().find("SEARCH subcategory_index USING COVERING INDEX idx_subcategory_lookup") != std::string::npos,
          "GLOB prefix query uses the covering subcategory lookup index");

    SearchFilter prefixFilter;
    prefixFilter.ucsSubcategoryPrefix = " fOr ";
    const auto prefixResults = database.searchFiles(prefixFilter, 20, 0);
    Check(prefixResults.size() == 3, "search prefix is normalized and matches either source");
    SearchFilter exactFilter;
    exactFilter.ucsSubcategoryValue = "custom";
    Check(database.searchFiles(exactFilter, 20, 0).size() == 1,
          "exact facet filter matches a user-source value");
    SearchFilter emptyFilter;
    emptyFilter.ucsSubcategoryEmptyOnly = true;
    const auto emptyResults = database.searchFiles(emptyFilter, 20, 0);
    Check(emptyResults.size() == 1 && emptyResults.front().filePath == neitherPath,
          "unassigned filter selects only files with neither source");

    const auto facets = database.getUcsSubcategoryFacets(100);
    bool forestFacetOk = false;
    bool unassignedFacetOk = false;
    for (const auto& facet : facets) {
        if (facet.unassigned) unassignedFacetOk = facet.fileCount == 1;
        if (facet.normalizedValue == "FOREST") {
            bool hasVendor = false;
            bool hasUser = false;
            for (const auto& value : facet.values) {
                hasVendor = hasVendor || value.source == "vendor";
                hasUser = hasUser || value.source == "user";
            }
            forestFacetOk = facet.fileCount == 3 && hasVendor && hasUser;
        }
    }
    Check(forestFacetOk, "facet folds case for grouping while preserving vendor/user source values and distinct file counts");
    Check(unassignedFacetOk, "facet includes a separate unassigned state with a file count");

    // The picker now loads counts/sources from a background read-only connection and fetches
    // original spellings per row on demand; both must match the synchronous full getter.
    {
        std::vector<Database::UcsSubcategoryFacet> summary;
        std::string summaryError;
        const bool summaryOk = Database::loadUcsSubcategoryFacetSummaryFromFile(
            dbPath.u8string(), 100, &summary, &summaryError);
        Check(summaryOk, "background facet summary loads from a readonly connection: " + summaryError);
        bool summaryMatch = summaryOk && summary.size() == facets.size();
        if (summaryMatch) {
            for (size_t i = 0; i < facets.size(); ++i) {
                summaryMatch = summaryMatch &&
                    summary[i].normalizedValue == facets[i].normalizedValue &&
                    summary[i].fileCount == facets[i].fileCount &&
                    summary[i].unassigned == facets[i].unassigned &&
                    summary[i].sources == facets[i].sources;
            }
        }
        Check(summaryMatch, "background facet summary matches the synchronous getter");

        bool valuesMatch = true;
        for (const auto& facet : facets) {
            if (facet.unassigned) continue;
            const auto lazyValues = database.getUcsSubcategoryFacetValues(facet.normalizedValue);
            auto keys = [](std::vector<Database::UcsSubcategoryFacetValue> values) {
                std::vector<std::string> result;
                for (const auto& value : values) result.push_back(value.source + "\n" + value.rawValue);
                std::sort(result.begin(), result.end());
                return result;
            };
            valuesMatch = valuesMatch && keys(lazyValues) == keys(facet.values);
        }
        Check(valuesMatch, "per-row facet values match the synchronous getter");
    }

    // A library whose derived index is empty must still offer the unassigned facet.
    {
        const fs::path emptyDbPath = root / "library" / "unassigned_only.db";
        Database emptyDb;
        Check(emptyDb.open(emptyDbPath.u8string(), true), "opens an unassigned-only database");
        Check(AddFile(emptyDb, (root / "library" / "unassigned.wav").u8string(), "", "", "", "VendorOnly"),
              "adds a file without any subcategory");
        std::vector<Database::UcsSubcategoryFacet> emptySummary;
        std::string emptyError;
        const bool emptyOk = Database::loadUcsSubcategoryFacetSummaryFromFile(
            emptyDbPath.u8string(), 100, &emptySummary, &emptyError);
        Check(emptyOk, "background summary loads for an empty derived index: " + emptyError);
        Check(emptyOk && emptySummary.size() == 1 && emptySummary.front().unassigned &&
              emptySummary.front().fileCount == 1,
              "empty derived index still returns the unassigned facet");
        emptyDb.close();
    }

    AudioRecord rescan;
    rescan.filePath = bothPath;
    rescan.fileName = fs::u8path(bothPath).filename().u8string();
    rescan.extension = ".wav";
    rescan.format = "WAV";
    rescan.sampleRate = 48000;
    rescan.channels = 2;
    rescan.durationSeconds = 1.0f;
    rescan.meta["subcategory"] = "Forest, Metal";
    rescan.meta["vendor_category"] = "VendorOnly";
    const bool rescanOk = database.addFile(rescan);
    Check(rescanOk, "rescan upsert succeeds without a user_subcategory value: " + database.getLastError());
    auto preserved = database.executeRawQuery(
        "SELECT user_subcategory FROM audio_files WHERE file_path='" + bothPath + "'");
    Check(Scalar(preserved) == "Custom, custom", "rescan does not overwrite the user_subcategory column");

    const std::string csv = database.exportUcsMetadataCsv();
    Check(csv.find("FilePath,user_category,user_subcategory\r\n") == 0 &&
          csv.find("vendor_category") == std::string::npos &&
          csv.find("VendorOnly") == std::string::npos,
          "CSV export contains user_* columns only and excludes vendor metadata");
    Check(csv.find("\"" + bothPath + "\"") != std::string::npos,
          "CSV export quotes a path containing a comma");
    auto clear = database.executeRawQuery(
        "UPDATE audio_files SET user_category='', user_subcategory='' WHERE file_path='" + bothPath + "'");
    Check(clear.success && clear.rowsAffected == 1, "clears user_* values only in the disposable test database");
    const auto restored = database.importUcsMetadataCsv(csv);
    Check(restored.success && restored.written == 1 && restored.skipped == 3 &&
          restored.conflicts == 0 && restored.inserted == 0,
          "CSV import restores user_* values and reports written/skipped/conflict/inserted counts");
    const auto repeated = database.importUcsMetadataCsv(csv);
    Check(repeated.success && repeated.written == 0 && repeated.skipped == 4 && repeated.conflicts == 0,
          "second import of identical CSV makes zero changes");
    const auto conflict = database.importUcsMetadataCsv(
        "FilePath,user_category,user_subcategory\r\n" + CsvRow(bothPath, "Other", "Different"));
    Check(conflict.success && conflict.written == 0 && conflict.conflicts == 1,
          "non-empty user values are not overwritten and are reported as conflicts");
    const auto vendorIgnored = database.importUcsMetadataCsv(
        "FilePath,UserSubCategory,VendorCategory\r\n" +
        UcsMetadataCsv::EscapeField(bothPath) + ",\"Custom, custom\",\"attempted-change\"\r\n");
    auto vendorValue = database.executeRawQuery(
        "SELECT vendor_category FROM audio_files WHERE file_path='" + bothPath + "'");
    Check(vendorIgnored.success && Scalar(vendorValue) == "VendorOnly",
          "CSV User* mapping cannot write the vendor_category column");

    database.close();

    // Real scan path: bulk batches mark the index dirty, then one post-scan rebuild, and a
    // rescan must not overwrite the user column. Fixture is synthetic and lives under E:/tmp.
    {
        const fs::path scanRoot = root / "scan";
        const fs::path scanLibrary = scanRoot / "library";
        fs::create_directories(scanLibrary, ec);
        bool wroteAll = true;
        for (int i = 0; i < 250; ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "sfx_%03d.wav", i);
            wroteAll = WriteTinyWav(scanLibrary / name) && wroteAll;
        }
        Check(wroteAll, "creates 250 tiny real WAV files for the scan path");

        Database scanDb;
        Check(scanDb.open((scanRoot / "library.db").u8string(), true), "opens the scan fixture database");
        const ScanStats firstScan = scanDb.scanDirectoryEx(
            scanLibrary.u8string(), true, false, false, nullptr, nullptr, 4, false, false);
        std::string firstScanErrors;
        for (const auto& message : firstScan.errorMessages) firstScanErrors += " | " + message;
        Check(firstScan.added == 250 && !firstScan.fatalFailure,
              "scan inserts 250 rows through the real ingest path (added=" +
              std::to_string(firstScan.added) + ", fatal=" +
              std::to_string(firstScan.fatalFailure ? 1 : 0) + ")" + firstScanErrors);
        Check(Scalar(scanDb.executeRawQuery(
              "SELECT COUNT(*) FROM audio_files")) == "250",
              "scan fixture contains 250 indexed files");
        Check(Scalar(scanDb.executeRawQuery(
              "SELECT value FROM app_meta WHERE key='subcategory_index_dirty'")) == "0",
              "scan leaves the derived index clean after its post-scan rebuild");

        Check(scanDb.executeRawQuery(
              "UPDATE audio_files SET user_subcategory='UcsUser', subcategory='Forest, Metal'").success,
              "seeds user and vendor subcategory values before the rescan");
        Check(Scalar(scanDb.executeRawQuery(
              "SELECT COUNT(*) FROM subcategory_index WHERE source='user'")) == "250",
              "user writes refresh the derived index through the update trigger");

        const ScanStats rescan = scanDb.scanDirectoryEx(
            scanLibrary.u8string(), true, true, false, nullptr, nullptr, 4, false, false);
        Check(!rescan.fatalFailure,
              "full rescan completes without a subcategory index failure");
        Check(Scalar(scanDb.executeRawQuery(
              "SELECT COUNT(*) FROM audio_files WHERE user_subcategory='UcsUser'")) == "250",
              "full rescan preserves every user_subcategory value");
        Check(Scalar(scanDb.executeRawQuery(
              "SELECT COUNT(*) FROM subcategory_index WHERE source='user'")) == "250",
              "full rescan rebuilds exactly one user index row per file");
        const int64_t rescannedExpectedRows = ExpectedIndexRows(scanDb);
        Check(Scalar(scanDb.executeRawQuery(
              "SELECT COUNT(*) FROM subcategory_index")) == std::to_string(rescannedExpectedRows),
              "rescan index row count equals raw split count (expected=" +
              std::to_string(rescannedExpectedRows) + ")");
        Check(Scalar(scanDb.executeRawQuery(
              "SELECT value FROM app_meta WHERE key='subcategory_index_dirty'")) == "0",
              "rescan finishes with the index marked clean");
        scanDb.close();

        Database reopened;
        Check(reopened.open((scanRoot / "library.db").u8string(), true),
              "reopens the scan fixture (restart path) without a repair error");
        Check(Scalar(reopened.executeRawQuery(
              "SELECT COUNT(*) FROM audio_files WHERE user_subcategory='UcsUser'")) == "250",
              "user_subcategory values survive restart");
        SearchFilter userFilter;
        userFilter.ucsSubcategoryValue = "UCSUSER";
        Check(reopened.searchFiles(userFilter, 400, 0).size() == 250,
              "restarted database can filter all 250 user subcategory values");
        const int64_t restartedExpectedRows = ExpectedIndexRows(reopened);
        Check(Scalar(reopened.executeRawQuery(
              "SELECT COUNT(*) FROM subcategory_index")) == std::to_string(restartedExpectedRows) &&
              restartedExpectedRows == 750,
              "restarted index matches raw split count and keeps vendor+user values");
        reopened.close();
    }

    sqlite3* raw = nullptr;
    Check(sqlite3_open(dbPath.u8string().c_str(), &raw) == SQLITE_OK,
          "opens the isolated database for legacy-schema preparation");
    if (raw) {
        std::string error;
        const int collationResult = sqlite3_create_collation(raw, "AURA_NATURAL", SQLITE_UTF8, nullptr, BinaryCollation);
        Check(collationResult == SQLITE_OK, "registers the repository's schema collation for the isolated downgrade copy");
        const std::string downgrade =
            "DROP TRIGGER IF EXISTS trg_subcategory_index_ai;"
            "DROP TRIGGER IF EXISTS trg_subcategory_index_au;"
            "DROP TRIGGER IF EXISTS trg_subcategory_index_ad;"
            "DROP INDEX IF EXISTS idx_subcategory_lookup;"
            "DROP TABLE IF EXISTS subcategory_index;"
            "DELETE FROM app_meta WHERE key IN ('subcategory_index_version','subcategory_normalizer_version','subcategory_index_dirty');"
            "ALTER TABLE audio_files DROP COLUMN user_subcategory;"
            "CREATE TABLE subcategory_index(file_id INTEGER NOT NULL, normalized_value TEXT COLLATE BINARY NOT NULL, "
            "source TEXT NOT NULL CHECK(source IN ('vendor','user')), PRIMARY KEY(file_id,normalized_value,source));"
            "CREATE TRIGGER fail_ucs_rebuild BEFORE INSERT ON subcategory_index "
            "BEGIN SELECT RAISE(ABORT, 'test migration interruption'); END;";
        const bool downgradeOk = RawExec(raw, downgrade, error);
        Check(downgradeOk, "prepares a legacy-column database with a deterministic migration failure hook: " + error);
        sqlite3_close(raw);
    }

    Database interrupted;
    Check(!interrupted.open(dbPath.u8string(), true), "failed migration blocks opening the database before rescan can start");
    sqlite3* verify = nullptr;
    sqlite3_open(dbPath.u8string().c_str(), &verify);
    Check(verify && !HasColumn(verify, "audio_files", "user_subcategory"),
          "failed migration rolls back the new column atomically");
    Check(verify && !HasObject(verify, "index", "idx_subcategory_lookup"),
          "failed migration does not leave the lookup index half-created");
    if (verify) {
        std::string error;
        Check(RawExec(verify, "DROP TRIGGER IF EXISTS fail_ucs_rebuild", error),
              "removes the isolated failure hook before retry");
        sqlite3_close(verify);
    }

    Database migrated;
    Check(migrated.open(dbPath.u8string(), true, Database::UcsIndexOpenPolicy::DeferDirtyRepair),
          "retries and completes the legacy migration even with startup deferral requested");
    if (migrated.isOpen()) {
        Check(migrated.ucsIndexStartupState() == Database::UcsIndexStartupState::Ready,
              "an actual legacy schema migration remains synchronous");
        Check(migrated.executeRawQuery(
              "SELECT value FROM app_meta WHERE key='subcategory_index_version'").rows.size() == 1,
              "writes the migration version after a successful rebuild");
        Check(Scalar(migrated.executeRawQuery(
              "SELECT COUNT(*) FROM subcategory_index WHERE source='vendor'")) == "3",
              "legacy migration rebuilds vendor tokens from raw subcategory values");
        Check(migrated.executeRawQuery(
              "EXPLAIN QUERY PLAN SELECT file_id FROM subcategory_index INDEXED BY idx_subcategory_lookup "
              "WHERE normalized_value GLOB 'FOR*'").rows.front().back().find("idx_subcategory_lookup") != std::string::npos,
              "repaired legacy schema provides the indexed prefix path");
    }
    migrated.close();
    CheckDeferredUcsStartupRepair(root / "library");
    std::cout << "Disposable fixture retained at " << root.u8string() << '\n';
    std::cout << "UCS database checks: " << checks << ", failures: " << failures << '\n';
    return failures == 0 ? 0 : 1;
}
