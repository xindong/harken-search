#include "ScanFailureHistory.h"

#include "nlohmann_json.hpp"
#include "platform/filesystem.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <random>

namespace HarkenSearch {
namespace {

namespace fs = std::filesystem;

std::string JoinReportPath(const std::string& directory, const std::string& name) {
    if (directory.empty()) return name;
    const char last = directory.back();
    if (last == '/' || last == '\\') return directory + name;
    return directory + "/" + name;
}

std::string ReportFileName(const std::string& path) {
    const auto slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool ReadReportBytes(const std::string& path, std::string& body) {
    return Platform::FileSystem::ReadFileBinaryText(path, body);
}

bool WriteReportBytes(const std::string& path, const std::string& body) {
    Platform::FileSystem::StreamWriter writer;
    if (!writer.Open(path, false, true) || !writer.Write(body)) {
        writer.Close();
        return false;
    }
    return writer.CloseChecked();
}

constexpr int kScanFailureHistorySchema = 1;
constexpr const char* kReportSuffix = ".json";
constexpr const char* kPendingSuffix = ".json.pending";
constexpr std::size_t kMaxReportsListed = 200;
constexpr std::size_t kMaxEntriesPerReport = 64;
constexpr std::size_t kMaxStoredMessageLength = 4000;
constexpr std::size_t kMaxStoredFolders = 8;

bool EndsWith(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() &&
        value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string TrimForStore(const std::string& value) {
    return value.size() <= kMaxStoredMessageLength
        ? value
        : value.substr(0, kMaxStoredMessageLength);
}

// A stored id must be able to name exactly one file on this system; anything
// else is treated as a lookup miss rather than an unexpected path.
bool ValidReportId(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    return std::all_of(id.begin(), id.end(), [](char unit) {
        return (unit >= '0' && unit <= '9') || (unit >= 'a' && unit <= 'z') || unit == '-';
    });
}

std::string DumpJson(const nlohmann::json& document) {
    return document.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

// One CSV field: quote only when the value would otherwise break the row.
std::string CsvField(const std::string& value) {
    if (value.find_first_of(",\"\r\n") == std::string::npos) return value;
    std::string quoted = "\"";
    for (const char unit : value) {
        if (unit == '"') quoted += '"';
        quoted += unit;
    }
    quoted += '"';
    return quoted;
}

}  // namespace

bool IsScanFailureReportExpired(std::int64_t finishedAtMs, std::int64_t nowMs, int retentionDays) {
    if (finishedAtMs <= 0) return false;
    const std::int64_t windowMs =
        static_cast<std::int64_t>(std::max(1, retentionDays)) * 24LL * 60LL * 60LL * 1000LL;
    return nowMs - finishedAtMs > windowMs;
}

std::string BuildScanFailureReportId(std::int64_t finishedAtMs, std::uint32_t salt) {
    const std::time_t seconds = static_cast<std::time_t>(finishedAtMs / 1000);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &seconds);
#else
    gmtime_r(&seconds, &utc);
#endif
    char stamp[32] = {};
    std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d", utc.tm_year + 1900,
                  utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);
    char id[64] = {};
    std::snprintf(id, sizeof(id), "%s-%03d-%04x", stamp,
                  static_cast<int>(finishedAtMs % 1000), static_cast<unsigned>(salt & 0xffffu));
    return id;
}

std::string FormatScanFailureReportTime(std::int64_t finishedAtMs) {
    if (finishedAtMs <= 0) return {};
    const std::time_t seconds = static_cast<std::time_t>(finishedAtMs / 1000);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &seconds);
#else
    localtime_r(&seconds, &local);
#endif
    char label[32] = {};
    std::strftime(label, sizeof(label), "%Y-%m-%d %H:%M", &local);
    return label;
}

std::string SerializeScanFailureReportCsv(const ScanFailureReport& report,
                                         const ScanFailureCsvColumns& columns,
                                         const std::vector<std::string>& categoryLabels) {
    if (report.finishedAtMs <= 0) return {};
    if (categoryLabels.size() < 5) return {};
    std::string folders;
    for (const auto& folder : report.folders) {
        if (!folders.empty()) folders += " | ";
        folders += folder;
    }
    const std::string scannedAt = FormatScanFailureReportTime(report.finishedAtMs);
    std::string csv;
    const auto appendRow = [&csv](const std::string& a, const std::string& b, const std::string& c,
                                 const std::string& d, const std::string& e, const std::string& f,
                                 const std::string& g) {
        csv += CsvField(a) + "," + CsvField(b) + "," + CsvField(c) + "," + CsvField(d) + "," +
            CsvField(e) + "," + CsvField(f) + "," + CsvField(g) + "\r\n";
    };
    appendRow(columns.scannedAt, columns.folders, columns.file, columns.path, columns.category,
              columns.reason, columns.represented);
    for (const auto& entry : report.entries) {
        // One row per recorded failure. A grouped reason stores no file name, so
        // those two cells stay empty instead of carrying an invented path.
        const auto labelIndex = static_cast<std::size_t>(entry.category);
        appendRow(scannedAt, folders, ScanFailureSubject(entry.message), ScanFailurePathText(entry.message),
                  categoryLabels[labelIndex < categoryLabels.size() ? labelIndex : 4], entry.message,
                  std::to_string(entry.count));
    }
    return csv;
}

bool WriteScanFailureReportCsvFile(const std::string& pathUtf8, const ScanFailureReport& report,
                                  const ScanFailureCsvColumns& columns,
                                  const std::vector<std::string>& categoryLabels, std::string* error) {
    const std::string csv = SerializeScanFailureReportCsv(report, columns, categoryLabels);
    if (csv.empty()) {
        if (error) *error = "no report to export";
        return false;
    }
    std::string bytes;
#if defined(_WIN32) || defined(__APPLE__)
    // Excel reads UTF-8 CSV without asking about the encoding only with a BOM.
    bytes = "\xEF\xBB\xBF";
#endif
    bytes += csv;
    if (!WriteReportBytes(pathUtf8, bytes)) {
        if (error) *error = "cannot write " + pathUtf8;
        return false;
    }
    return true;
}

ScanFailureReport MakeScanFailureReport(const ScanFailureReportInput& input) {
    ScanFailureReport report;
    report.finishedAtMs = input.finishedAtMs;
    report.durationMs = input.durationMs;
    report.folders = input.folders;
    if (report.folders.size() > kMaxStoredFolders) report.folders.resize(kMaxStoredFolders);
    report.discovered = std::max(0, input.discovered);
    report.succeeded = std::max(0, input.succeeded);
    report.skipped = std::max(0, input.skipped);
    report.failed = std::max(0, input.failed);
    report.unreachable = std::max(0, input.unreachable);
    report.fatal = input.fatal;
    report.categoryCounts = input.categoryCounts;
    for (std::size_t i = 0; i < input.messages.size() && report.entries.size() < kMaxEntriesPerReport; ++i) {
        if (input.messages[i].empty()) continue;
        ScanFailureHistoryEntry entry;
        entry.message = TrimForStore(input.messages[i]);
        entry.count = i < input.counts.size() ? std::max(1, input.counts[i]) : 1;
        entry.category = ClassifyScanFailure(entry.message);
        report.entries.push_back(std::move(entry));
    }
    return report;
}

std::string SerializeScanFailureReport(const ScanFailureReport& report) {
    if (report.finishedAtMs <= 0) return {};
    nlohmann::json document;
    document["schema"] = kScanFailureHistorySchema;
    document["finishedAtMs"] = report.finishedAtMs;
    document["durationMs"] = report.durationMs;
    document["folders"] = report.folders;
    document["discovered"] = report.discovered;
    document["succeeded"] = report.succeeded;
    document["skipped"] = report.skipped;
    document["failed"] = report.failed;
    document["unreachable"] = report.unreachable;
    document["fatal"] = report.fatal;
    document["categoryCounts"] = report.categoryCounts;
    nlohmann::json entries = nlohmann::json::array();
    for (const auto& entry : report.entries) {
        nlohmann::json row;
        row["message"] = entry.message;
        row["count"] = entry.count;
        row["category"] = static_cast<int>(entry.category);
        entries.push_back(std::move(row));
    }
    document["entries"] = std::move(entries);
    try {
        return DumpJson(document);
    } catch (...) {
        return {};
    }
}

bool ParseScanFailureReport(const std::string& json, ScanFailureReport& out, std::string& error) {
    nlohmann::json document = nlohmann::json::parse(json, nullptr, false);
    if (document.is_discarded() || !document.is_object()) {
        error = "report document is not readable JSON";
        return false;
    }
    const auto schema = document.find("schema");
    if (schema == document.end() || !schema->is_number_integer() ||
        schema->get<int>() != kScanFailureHistorySchema) {
        error = "report document uses an unsupported schema";
        return false;
    }
    ScanFailureReport report;
    const auto number = [&document](const char* key, std::int64_t fallback) -> std::int64_t {
        const auto found = document.find(key);
        if (found == document.end() || !found->is_number_integer()) return fallback;
        return found->get<std::int64_t>();
    };
    report.finishedAtMs = number("finishedAtMs", 0);
    if (report.finishedAtMs <= 0) {
        error = "report document has no completion time";
        return false;
    }
    report.durationMs = number("durationMs", -1);
    report.discovered = static_cast<int>(std::max<std::int64_t>(0, number("discovered", 0)));
    report.succeeded = static_cast<int>(std::max<std::int64_t>(0, number("succeeded", 0)));
    report.skipped = static_cast<int>(std::max<std::int64_t>(0, number("skipped", 0)));
    report.failed = static_cast<int>(std::max<std::int64_t>(0, number("failed", 0)));
    report.unreachable = static_cast<int>(std::max<std::int64_t>(0, number("unreachable", 0)));
    const auto fatal = document.find("fatal");
    report.fatal = fatal != document.end() && fatal->is_boolean() && fatal->get<bool>();
    const auto folders = document.find("folders");
    if (folders != document.end() && folders->is_array()) {
        for (const auto& folder : *folders) {
            if (!folder.is_string() || report.folders.size() >= kMaxStoredFolders) break;
            report.folders.push_back(folder.get<std::string>());
        }
    }
    const auto counts = document.find("categoryCounts");
    if (counts != document.end() && counts->is_array()) {
        for (std::size_t i = 0; i < report.categoryCounts.size() && i < counts->size(); ++i) {
            const auto& value = (*counts)[i];
            if (value.is_number_integer()) {
                report.categoryCounts[i] = static_cast<int>(std::max<std::int64_t>(0, value.get<std::int64_t>()));
            }
        }
    }
    const auto entries = document.find("entries");
    if (entries != document.end() && entries->is_array()) {
        for (const auto& row : *entries) {
            if (report.entries.size() >= kMaxEntriesPerReport) break;
            if (!row.is_object()) continue;
            ScanFailureHistoryEntry entry;
            const auto message = row.find("message");
            if (message == row.end() || !message->is_string()) continue;
            entry.message = TrimForStore(message->get<std::string>());
            if (entry.message.empty()) continue;
            const auto count = row.find("count");
            entry.count = count != row.end() && count->is_number_integer()
                ? static_cast<int>(std::max<std::int64_t>(1, count->get<std::int64_t>()))
                : 1;
            const auto category = row.find("category");
            if (category != row.end() && category->is_number_integer()) {
                const auto stored = category->get<std::int64_t>();
                const auto known = static_cast<std::int64_t>(report.categoryCounts.size()) - 1;
                entry.category = static_cast<ScanFailureCategory>(
                    std::clamp<std::int64_t>(stored, 0, known));
            }
            report.entries.push_back(std::move(entry));
        }
    }
    out = std::move(report);
    return true;
}

std::int64_t NowUnixMilliseconds() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string DefaultScanFailureHistoryDirectory(const std::string& appDataDirUtf8) {
    if (appDataDirUtf8.empty()) return {};
    auto directory = fs::u8path(appDataDirUtf8);
    if (!directory.is_absolute()) return {};
    directory /= fs::u8path("scan-failure-reports");
    return directory.u8string();
}

std::string StoreScanFailureReport(const ScanFailureReportInput& input, const std::string& directory,
                                  std::int64_t nowMs, std::string* error) {
    const auto refuse = [error](const std::string& reason) {
        if (error) *error = reason;
        return std::string{};
    };
    if (input.failed <= 0 && !input.fatal) return refuse("scan had no failures");
    ScanFailureHistoryStore store(directory);
    if (!store.Enabled()) return refuse(store.Error());
    ScanFailureReport report = MakeScanFailureReport(input);
    report.id = input.id;
    if (!store.Save(report)) return refuse(store.Error());
    store.PruneExpired(nowMs);
    if (error) error->clear();
    return report.id;
}

ScanFailureHistoryStore::ScanFailureHistoryStore(std::string directory)
    : directory_(std::move(directory)) {
    if (directory_.empty()) {
        error_ = "report directory is not set";
        return;
    }
    const auto candidate = fs::u8path(directory_);
    if (!candidate.is_absolute()) {
        error_ = "report directory must be an absolute path";
        return;
    }
    enabled_ = true;
}

bool ScanFailureHistoryStore::Fail(const std::string& message) {
    error_ = message;
    return false;
}

bool ScanFailureHistoryStore::Save(ScanFailureReport& report) {
    if (!enabled_) return Fail(error_.empty() ? "report store is unavailable" : error_);
    if (report.id.empty()) {
        std::random_device device;
        report.id = BuildScanFailureReportId(report.finishedAtMs, device());
    }
    if (!ValidReportId(report.id)) return Fail("report identity cannot name a file");
    const std::string document = SerializeScanFailureReport(report);
    if (document.empty()) return Fail("report could not be serialized");
    if (!Platform::FileSystem::EnsureDirectoryExists(directory_)) return Fail("report directory could not be created");
    const std::string target = JoinReportPath(directory_, report.id + kReportSuffix);
    const std::string pending = JoinReportPath(directory_, report.id + kPendingSuffix);
    if (!WriteReportBytes(pending, document)) {
        Platform::FileSystem::RemoveFile(pending);
        return Fail("report could not be written");
    }
    if (!Platform::FileSystem::Rename(pending, target)) {
        Platform::FileSystem::RemoveFile(target);
        if (!Platform::FileSystem::Rename(pending, target)) {
            Platform::FileSystem::RemoveFile(pending);
            return Fail("report could not be stored");
        }
    }
    error_.clear();
    return true;
}

bool ScanFailureHistoryStore::List(std::vector<ScanFailureReportSummary>& out) {
    out.clear();
    if (!enabled_) return Fail(error_.empty() ? "report store is unavailable" : error_);
    if (!Platform::FileSystem::IsDirectory(directory_)) {
        error_.clear();
        return true;
    }
    std::vector<ScanFailureReportSummary> summaries;
    Platform::FileSystem::DirectoryIterator iterator;
    if (!iterator.Open(directory_, false, true)) return Fail("report directory could not be read");
    for (;;) {
        Platform::FileSystem::DirectoryEntry entry;
        const auto status = iterator.Next(entry);
        if (status == Platform::FileSystem::DirectoryReadStatus::End) break;
        if (status != Platform::FileSystem::DirectoryReadStatus::Entry) break;
        if (!entry.isRegularFile) continue;
        const std::string name = ReportFileName(entry.pathUtf8);
        if (!EndsWith(name, kReportSuffix)) continue;
        const std::string id = name.substr(0, name.size() - std::string(kReportSuffix).size());
        std::string body;
        if (!ReadReportBytes(entry.pathUtf8, body)) continue;
        ScanFailureReport report;
        std::string parseError;
        if (!ParseScanFailureReport(body, report, parseError)) continue;
        ScanFailureReportSummary summary;
        summary.id = id;
        summary.finishedAtMs = report.finishedAtMs;
        summary.failed = report.failed;
        summary.listedEntries = static_cast<int>(report.entries.size());
        summary.fatal = report.fatal;
        if (!report.folders.empty()) summary.folder = report.folders.front();
        summaries.push_back(std::move(summary));
    }
    std::sort(summaries.begin(), summaries.end(),
              [](const ScanFailureReportSummary& left, const ScanFailureReportSummary& right) {
                  if (left.finishedAtMs != right.finishedAtMs) return left.finishedAtMs > right.finishedAtMs;
                  return left.id > right.id;
              });
    if (summaries.size() > kMaxReportsListed) summaries.resize(kMaxReportsListed);
    out = std::move(summaries);
    error_.clear();
    return true;
}

bool ScanFailureHistoryStore::Load(const std::string& id, ScanFailureReport& out) {
    if (!enabled_) return Fail(error_.empty() ? "report store is unavailable" : error_);
    if (!ValidReportId(id)) return Fail("report identity is not valid");
    const std::string target = JoinReportPath(directory_, id + kReportSuffix);
    std::string body;
    if (!ReadReportBytes(target, body)) return Fail("report no longer exists");
    std::string parseError;
    ScanFailureReport report;
    if (!ParseScanFailureReport(body, report, parseError)) return Fail(parseError);
    if (report.id.empty()) report.id = id;
    out = std::move(report);
    error_.clear();
    return true;
}

int ScanFailureHistoryStore::PruneExpired(std::int64_t nowMs, int retentionDays) {
    if (!enabled_) return 0;
    if (!Platform::FileSystem::IsDirectory(directory_)) return 0;
    int removed = 0;
    Platform::FileSystem::DirectoryIterator iterator;
    if (!iterator.Open(directory_, false, true)) return 0;
    for (;;) {
        Platform::FileSystem::DirectoryEntry entry;
        const auto status = iterator.Next(entry);
        if (status == Platform::FileSystem::DirectoryReadStatus::End) break;
        if (status != Platform::FileSystem::DirectoryReadStatus::Entry) break;
        if (!entry.isRegularFile) continue;
        const std::string name = ReportFileName(entry.pathUtf8);
        const bool reportFile = EndsWith(name, kReportSuffix);
        const bool pendingFile = EndsWith(name, kPendingSuffix);
        if (!reportFile && !pendingFile) continue;
        std::int64_t stampMs = 0;
        if (reportFile) {
            std::string body;
            ScanFailureReport report;
            std::string parseError;
            if (ReadReportBytes(entry.pathUtf8, body) && ParseScanFailureReport(body, report, parseError)) {
                stampMs = report.finishedAtMs;
            }
        }
        bool expired = false;
        if (stampMs > 0) {
            expired = IsScanFailureReportExpired(stampMs, nowMs, retentionDays);
        } else {
            const auto written = Platform::FileSystem::LastWriteTimeUnixSeconds(entry.pathUtf8);
            if (written <= 0) continue;
            const auto nowSeconds = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            const auto window = static_cast<std::int64_t>(std::max(1, retentionDays)) * 24LL * 60LL * 60LL;
            expired = (nowSeconds - written) > window;
        }
        if (!expired) continue;
        if (Platform::FileSystem::RemoveFile(entry.pathUtf8)) ++removed;
    }
    error_.clear();
    return removed;
}

}  // namespace HarkenSearch
