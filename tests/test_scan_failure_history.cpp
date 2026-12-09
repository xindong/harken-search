// Scan failure reports kept on disk for the maintenance page.
//
// The contract under test is what the user feels after a restart: the report is
// still readable, the newest is first, and only reports past the retention
// window disappear.

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "ScanFailureHistory.h"

using namespace HarkenSearch;
namespace fs = std::filesystem;

static void Check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << "FAIL: " << message << "\n";
        std::exit(1);
    }
}

static constexpr std::int64_t kDayMs = 24LL * 60LL * 60LL * 1000LL;
static constexpr std::int64_t kNow = 1795000000000LL;  // fixed clock, no wall-time dependency

static std::string TempRoot() {
    const auto root = fs::temp_directory_path() / "harken-scan-failure-history-test";
    std::error_code code;
    fs::remove_all(root, code);
    fs::create_directories(root, code);
    return root.u8string();
}

static void WriteText(const std::string& path, const std::string& body) {
    std::ofstream stream(fs::u8path(path), std::ios::binary | std::ios::trunc);
    stream.write(body.data(), static_cast<std::streamsize>(body.size()));
}

static ScanFailureReport SampleReport(std::int64_t finishedAtMs) {
    ScanFailureReportInput input;
    input.folders = {"E:/sounds/sfx-one"};
    input.discovered = 40;
    input.succeeded = 37;
    input.skipped = 0;
    input.failed = 3;
    input.unreachable = 0;
    input.fatal = false;
    input.finishedAtMs = finishedAtMs;
    input.durationMs = 8200;
    input.categoryCounts = {2, 1, 0, 0, 0};
    input.messages = {"Failed to decode audio: E:/sounds/sfx-one/a.wav",
                      "Cannot read directory entry path under: //nas/缺中文",
                      "Database write failed"};
    input.counts = {1, 1, 1};
    return MakeScanFailureReport(input);
}

static void TestRetentionWindow() {
    Check(!IsScanFailureReportExpired(kNow - 29 * kDayMs, kNow), "29 days old is still readable");
    Check(!IsScanFailureReportExpired(kNow - 30 * kDayMs, kNow), "the 30-day boundary is kept");
    Check(IsScanFailureReportExpired(kNow - 30 * kDayMs - 1, kNow), "just past 30 days is expired");
    Check(IsScanFailureReportExpired(kNow - 2 * kDayMs, kNow, 1), "a shorter window expires sooner");
    Check(!IsScanFailureReportExpired(0, kNow), "a report without a time is never treated as expired");
}

static void TestIdentity() {
    const auto earlier = BuildScanFailureReportId(kNow - 1000, 0x1234);
    const auto later = BuildScanFailureReportId(kNow, 0x1234);
    Check(earlier < later, "identities sort by completion time");
    Check(earlier != BuildScanFailureReportId(kNow - 1000, 0x9999), "salt keeps same-millisecond reports apart");
    for (const char unit : earlier) {
        Check((unit >= '0' && unit <= '9') || (unit >= 'a' && unit <= 'z') || unit == '-',
              "identity only uses characters that are safe in a filename");
    }
    Check(FormatScanFailureReportTime(kNow).size() == 16, "the shown time is a fixed-width local label");
    Check(FormatScanFailureReportTime(0).empty(), "a missing time has no label");
}

static void TestRoundTrip() {
    const auto report = SampleReport(kNow);
    const auto document = SerializeScanFailureReport(report);
    Check(!document.empty(), "a report with a time serializes");
    ScanFailureReport parsed;
    std::string error;
    Check(ParseScanFailureReport(document, parsed, error), "its own output parses back");
    Check(parsed.finishedAtMs == report.finishedAtMs, "completion time survives");
    Check(parsed.failed == 3 && parsed.discovered == 40 && parsed.succeeded == 37, "counts survive");
    Check(parsed.folders.size() == 1 && parsed.folders[0] == "E:/sounds/sfx-one", "scanned folder survives");
    Check(parsed.entries.size() == 3, "every failure row survives");
    Check(parsed.entries[1].message.find("缺中文") != std::string::npos, "non-ASCII text survives");
    Check(parsed.categoryCounts[0] == 2 && parsed.categoryCounts[1] == 1, "category counts survive");
    Check(parsed.entries[2].category == ScanFailureCategory::Save,
          "a stored row keeps its category");

    ScanFailureReport empty;
    Check(SerializeScanFailureReport(empty).empty(), "a report without a time is not written");

    ScanFailureReport rejected;
    Check(!ParseScanFailureReport("not json", rejected, error), "garbage is rejected");
    Check(!ParseScanFailureReport("{\"schema\":9,\"finishedAtMs\":1}", rejected, error),
          "a foreign schema is rejected");
    Check(!ParseScanFailureReport("{\"schema\":1}", rejected, error),
          "a report without a completion time is rejected");
}

static void TestStoreRoundTripAcrossRestart() {
    const auto root = TempRoot();
    const std::string directory = DefaultScanFailureHistoryDirectory(root);
    Check(!directory.empty(), "the default directory sits under app data");

    ScanFailureReport older = SampleReport(kNow - 3 * kDayMs);
    ScanFailureReport newer = SampleReport(kNow);
    {
        ScanFailureHistoryStore store(directory);
        Check(store.Enabled(), "an absolute directory enables the store");
        Check(store.Save(older), "the first report is written");
        Check(store.Save(newer), "the second report is written");
        Check(!older.id.empty() && older.id != newer.id, "each report gets its own identity");
    }
    {
        // A new process only sees files: this is the restart the card is about.
        ScanFailureHistoryStore store(directory);
        std::vector<ScanFailureReportSummary> summaries;
        Check(store.List(summaries), "the stored reports are listed");
        Check(summaries.size() == 2, "both reports are still there");
        Check(summaries[0].finishedAtMs == kNow, "the newest report is first");
        Check(summaries[0].failed == 3, "the row shows how many files failed");
        Check(summaries[0].folder == "E:/sounds/sfx-one", "the row shows the scanned folder");
        ScanFailureReport loaded;
        Check(store.Load(summaries[1].id, loaded), "an older report opens");
        Check(loaded.finishedAtMs == kNow - 3 * kDayMs, "opening it returns that report");
        Check(loaded.entries.size() == 3, "its failure rows are still readable");
        ScanFailureReport missing;
        Check(!store.Load("does-not-exist", missing), "an unknown report is a miss, not an empty report");
        Check(!store.Load("../escape", missing), "an identity that could escape the directory is refused");
    }
}

static void TestPruneOnlyRemovesExpiredReports() {
    const auto root = TempRoot();
    const std::string directory = DefaultScanFailureHistoryDirectory(root);
    ScanFailureHistoryStore store(directory);
    ScanFailureReport fresh = SampleReport(kNow);
    ScanFailureReport withinBoundary = SampleReport(kNow - 30 * kDayMs + 1);
    ScanFailureReport atBoundary = SampleReport(kNow - 30 * kDayMs);
    ScanFailureReport pastBoundary = SampleReport(kNow - 30 * kDayMs - 1);
    Check(store.Save(fresh), "a fresh report is written");
    Check(store.Save(withinBoundary), "a report just under 30 days old is written");
    Check(store.Save(atBoundary), "a report exactly 30 days old is written");
    Check(store.Save(pastBoundary), "a report just past 30 days is written");

    // A damaged leftover has no report time, so it ages by its write time.
    const auto damaged = fs::u8path(directory) / fs::u8path("damaged.json");
    WriteText(damaged.u8string(), "{ this is not a report");
    const auto damagedPending = fs::u8path(directory) / fs::u8path("pending.json.pending");
    WriteText(damagedPending.u8string(), "half a document");
    const auto recentDamaged = fs::u8path(directory) / fs::u8path("recent.json");
    WriteText(recentDamaged.u8string(), "{ still recent");
    const auto oldWrite = fs::file_time_type::clock::now() - std::chrono::hours(24 * 40);
    fs::last_write_time(damaged, oldWrite);
    fs::last_write_time(damagedPending, oldWrite);

    ScanFailureHistoryStore reopened(directory);
    Check(reopened.PruneExpired(kNow) == 3, "the report past 30 days and both aged leftovers are deleted");
    std::vector<ScanFailureReportSummary> summaries;
    Check(reopened.List(summaries), "the reopened store still lists what remains");
    Check(summaries.size() == 3, "fresh, under-30-day and exactly-30-day reports survive");
    Check(summaries[0].id == fresh.id && summaries[1].id == withinBoundary.id &&
              summaries[2].id == atBoundary.id,
          "the surviving reports appear newest first");
    ScanFailureReport loaded;
    Check(reopened.Load(atBoundary.id, loaded) && loaded.finishedAtMs == atBoundary.finishedAtMs,
          "the report exactly at the boundary still opens");
    Check(!reopened.Load(pastBoundary.id, loaded), "the report past the boundary no longer opens");
    Check(reopened.PruneExpired(kNow) == 0, "repeating cleanup at the same instant removes nothing else");
    Check(!fs::exists(damaged) && !fs::exists(damagedPending), "old leftovers cannot keep the directory alive");
    Check(fs::exists(recentDamaged), "a leftover written just now is left for inspection");
}

static void TestUnavailableStoreStaysQuiet() {
    ScanFailureHistoryStore relative("scan-failure-reports");
    Check(!relative.Enabled(), "a relative directory never becomes a write target");
    ScanFailureReport report = SampleReport(kNow);
    std::vector<ScanFailureReportSummary> summaries;
    Check(!relative.Save(report), "saving into an unavailable store fails instead of guessing a path");
    Check(!relative.List(summaries), "listing an unavailable store reports the failure");
    Check(relative.PruneExpired(kNow) == 0, "pruning an unavailable store touches nothing");

    ScanFailureHistoryStore none("");
    Check(!none.Enabled(), "an empty directory is not enabled");
    Check(DefaultScanFailureHistoryDirectory("").empty(), "an unknown app data directory yields no store");
}

static void TestReportShape() {
    ScanFailureReportInput input;
    input.finishedAtMs = kNow;
    input.failed = 70;
    input.folders = {"a", "b", "c", "d", "e", "f", "g", "h", "i"};
    for (int i = 0; i < 70; ++i) {
        input.messages.push_back("Failed to read audio: file" + std::to_string(i));
        input.counts.push_back(1);
    }
    const auto report = MakeScanFailureReport(input);
    Check(report.entries.size() == 64, "stored rows are capped so one scan cannot grow the file without limit");
    Check(report.failed == 70, "the real failure count is kept even when rows are capped");
    Check(report.folders.size() == 8, "only the first scanned folders are stored");
    Check(report.entries[0].category == ScanFailureCategory::Read,
          "stored rows carry the same category the dialog shows");

    ScanFailureReportInput minimal;
    minimal.finishedAtMs = kNow;
    const auto empty = MakeScanFailureReport(minimal);
    Check(empty.entries.empty() && empty.failed == 0, "a scan with no failures stores no rows");
}

static void TestOnlyFailuresAreStored() {
    const auto root = TempRoot();
    const std::string directory = DefaultScanFailureHistoryDirectory(root);
    ScanFailureReportInput clean;
    clean.finishedAtMs = kNow;
    clean.discovered = 12;
    clean.succeeded = 12;
    Check(StoreScanFailureReport(clean, directory, kNow).empty(),
          "a scan with nothing wrong leaves no report behind");

    ScanFailureReportInput failed = clean;
    failed.succeeded = 10;
    failed.failed = 2;
    failed.messages = {"Failed to decode audio: E:/sounds/broken.wav"};
    failed.counts = {2};
    const auto storedId = StoreScanFailureReport(failed, directory, kNow);
    Check(!storedId.empty(), "a scan with failures stores one report");
    ScanFailureHistoryStore store(directory);
    std::vector<ScanFailureReportSummary> summaries;
    Check(store.List(summaries) && summaries.size() == 1, "exactly that report is listed");
    Check(summaries[0].id == storedId, "the returned identity is the stored report");
    Check(summaries[0].listedEntries == 1, "the row knows how many failure rows it holds");

    ScanFailureReportInput fatal = clean;
    fatal.fatal = true;
    Check(!StoreScanFailureReport(fatal, directory, kNow).empty(),
          "a fatal stop is stored even when no file counted as failed");
    Check(StoreScanFailureReport(failed, "", kNow).empty(),
          "without a usable directory nothing is written and nothing throws");
}

static void TestCsvExport() {
    ScanFailureCsvColumns columns;
    columns.scannedAt = "Scanned";
    columns.folders = "Folders";
    columns.file = "File";
    columns.path = "Path";
    columns.category = "Category";
    columns.reason = "Reason";
    columns.represented = "Files";
    const std::vector<std::string> labels = {"Path unavailable", "Unreadable", "No usable audio",
                                            "Save failed", "Other errors"};

    ScanFailureReportInput input;
    input.finishedAtMs = 1800000000000LL;
    input.folders = {"E:/sounds, take 2"};
    input.failed = 3;
    input.succeeded = 1;
    input.discovered = 4;
    input.messages = {"Audio file too small to decode (56 bytes, minimum 128): E:/sounds/broken-0.wav",
                      "Database write failed during scan: forced failure"};
    input.counts = {1, 2};
    ScanFailureReport report = MakeScanFailureReport(input);

    const std::string csv = SerializeScanFailureReportCsv(report, columns, labels);
    Check(!csv.empty(), "a stored report exports a CSV");
    Check(csv.rfind("Scanned,Folders,File,Path,Category,Reason,Files\r\n", 0) == 0,
          "the header carries the caller's column titles in order");
    Check(csv.find("\"E:/sounds, take 2\"") != std::string::npos,
          "a folder with a comma stays inside one quoted field");
    Check(csv.find("broken-0.wav,E:/sounds/broken-0.wav,No usable audio,") != std::string::npos,
          "one row per failure carries the file name, path and category");
    Check(csv.find("Other errors") == std::string::npos, "the save failure is not filed as other");
    Check(csv.find(",Save failed,") != std::string::npos &&
          csv.find("forced failure,2\r\n") != std::string::npos,
          "a grouped reason keeps the number of files it stands for");
    Check(std::count(csv.begin(), csv.end(), '\n') == 3, "header plus two failure rows, nothing invented");

    ScanFailureReport quoted = report;
    quoted.entries[0].message = "Failed to decode: E:/sounds/\"air\" door.wav";
    const std::string quotedCsv = SerializeScanFailureReportCsv(quoted, columns, labels);
    Check(quotedCsv.find("\"\"air\"\" door.wav") != std::string::npos,
          "quotes inside a field are doubled, not dropped");

    ScanFailureReport timeless = report;
    timeless.finishedAtMs = 0;
    Check(SerializeScanFailureReportCsv(timeless, columns, labels).empty(),
          "a report without a completion time exports nothing");
    Check(SerializeScanFailureReportCsv(report, columns, {}).empty(),
          "missing category labels refuse rather than guess");

    const fs::path target = fs::temp_directory_path() / "harken-scan-failure-csv.csv";
    fs::remove(target);
    std::string error;
    Check(WriteScanFailureReportCsvFile(target.string(), report, columns, labels, &error),
          "the CSV writes to the chosen path");
    std::ifstream in(target, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
#ifdef _WIN32
    Check(bytes.rfind("\xEF\xBB\xBF", 0) == 0, "Excel gets a UTF-8 BOM on Windows");
    Check(bytes.find("Scanned,Folders,File") != std::string::npos, "the header follows the BOM");
#endif
    Check(bytes.find("Scanned,Folders,File") != std::string::npos, "the header is in the file");
    fs::remove(target);
}

int main() {
    TestRetentionWindow();
    TestIdentity();
    TestRoundTrip();
    TestStoreRoundTripAcrossRestart();
    TestPruneOnlyRemovesExpiredReports();
    TestUnavailableStoreStaysQuiet();
    TestReportShape();
    TestOnlyFailuresAreStored();
    TestCsvExport();
    std::cout << "scan failure history: all checks passed\n";
    return 0;
}
