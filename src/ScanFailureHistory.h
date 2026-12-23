#pragma once

// Scan failure reports kept on this computer.
//
// The live scan dialog only knows about the scan that is running now. Once the
// result popup is closed, the failure list is gone: the user has to rescan to
// find out why files failed. This store keeps the same failure details on disk
// so the maintenance page can show them again after a restart, and deletes
// them by age (30 days) without touching audio files or library rows.

#include "ScanFailureClassification.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace HarkenSearch {

// Reports older than this are deleted when the store is pruned.
inline constexpr int ScanFailureRetentionDays = 30;

struct ScanFailureHistoryEntry {
    std::string message;  // failure text exactly as recorded during the scan
    int count = 1;        // how many files this row stands for
    ScanFailureCategory category = ScanFailureCategory::Other;
};

struct ScanFailureReport {
    std::string id;  // file stem inside the store directory
    std::int64_t finishedAtMs = 0;  // UTC epoch milliseconds
    std::int64_t durationMs = -1;   // -1 when the duration was not measured
    std::vector<std::string> folders;
    int discovered = 0;
    int succeeded = 0;
    int skipped = 0;
    int failed = 0;
    int unreachable = 0;
    bool fatal = false;
    ScanFailureCategoryCounts categoryCounts{};
    std::vector<ScanFailureHistoryEntry> entries;
};

// What the maintenance page needs to draw one row before the user opens it.
struct ScanFailureReportSummary {
    std::string id;
    std::int64_t finishedAtMs = 0;
    int failed = 0;
    int listedEntries = 0;
    std::string folder;  // first scanned folder; empty when none was recorded
    bool fatal = false;
};

// Plain inputs for one report, so both scan entry points build it the same way.
struct ScanFailureReportInput {
    std::string id;  // set to rewrite a report already stored for this scan
    std::vector<std::string> folders;
    int discovered = 0;
    int succeeded = 0;
    int skipped = 0;
    int failed = 0;
    int unreachable = 0;
    bool fatal = false;
    std::int64_t finishedAtMs = 0;
    std::int64_t durationMs = -1;
    ScanFailureCategoryCounts categoryCounts{};
    std::vector<std::string> messages;  // grouped failure texts
    std::vector<int> counts;            // aligned with messages
};

// True when a report with this completion time is past the retention window.
// A report exactly at the boundary is kept; only strictly older is expired.
bool IsScanFailureReportExpired(std::int64_t finishedAtMs, std::int64_t nowMs,
                                int retentionDays = ScanFailureRetentionDays);

// Sortable, collision-free file stem, e.g. "20261125-143012-437-a1b2".
std::string BuildScanFailureReportId(std::int64_t finishedAtMs, std::uint32_t salt);

// Local "2026-11-25 14:30" label for one report time; empty for a missing time.
std::string FormatScanFailureReportTime(std::int64_t finishedAtMs);

// One CSV export's column titles. The caller supplies them in the current UI
// language; the store itself keeps no user-facing copy.
struct ScanFailureCsvColumns {
    std::string scannedAt;
    std::string folders;
    std::string file;
    std::string path;
    std::string category;
    std::string reason;
    std::string represented;
};

// One row per recorded failure, header first, CRLF line ends. Empty when the
// report has no completion time or the category labels are missing: a file with
// guessed columns or invented text is worse than a failed export.
std::string SerializeScanFailureReportCsv(const ScanFailureReport& report,
                                          const ScanFailureCsvColumns& columns,
                                          const std::vector<std::string>& categoryLabels);

// The same CSV with a UTF-8 BOM on Windows, so Excel shows Chinese correctly.
// error (optional) explains a failed write for the page that reports it.
bool WriteScanFailureReportCsvFile(const std::string& pathUtf8, const ScanFailureReport& report,
                                  const ScanFailureCsvColumns& columns,
                                  const std::vector<std::string>& categoryLabels,
                                  std::string* error = nullptr);

// Wall-clock milliseconds; the report time is a real timestamp, not a duration.
std::int64_t NowUnixMilliseconds();

ScanFailureReport MakeScanFailureReport(const ScanFailureReportInput& input);

std::string SerializeScanFailureReport(const ScanFailureReport& report);
// Refuses documents from another schema and reports why instead of guessing.
bool ParseScanFailureReport(const std::string& json, ScanFailureReport& out, std::string& error);

std::string DefaultScanFailureHistoryDirectory(const std::string& appDataDirUtf8);

// Writes one completed scan's failures and prunes expired reports in the same
// pass. Returns the stored identity, or an empty string when nothing was
// written (no failures, or no usable directory). A scan with no failures is
// never stored: there is nothing for the user to look up later.
// error (optional) explains why nothing was written, for the scan diagnostics.
std::string StoreScanFailureReport(const ScanFailureReportInput& input, const std::string& directory,
                                  std::int64_t nowMs, std::string* error = nullptr);

// One directory of report files. An empty or relative directory makes the store
// unavailable instead of writing somewhere unexpected.
class ScanFailureHistoryStore {
public:
    explicit ScanFailureHistoryStore(std::string directory);

    bool Enabled() const { return enabled_; }
    const std::string& Directory() const { return directory_; }
    const std::string& Error() const { return error_; }

    // Fills report.id when empty, then writes <id>.json atomically.
    bool Save(ScanFailureReport& report);
    // Newest first. Unreadable or foreign files are skipped, never invented.
    bool List(std::vector<ScanFailureReportSummary>& out);
    bool Load(const std::string& id, ScanFailureReport& out);
    // Deletes only expired report files; returns how many were removed.
    int PruneExpired(std::int64_t nowMs, int retentionDays = ScanFailureRetentionDays);

private:
    bool Fail(const std::string& message);

    std::string directory_;
    std::string error_;
    bool enabled_ = false;
};

}  // namespace HarkenSearch
