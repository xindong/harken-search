#pragma once

// One scan's failure list written as a JSON a person can hand to an AI.
//
// The stored failure rows only carry strings ("what went wrong: path (detail)").
// This file turns them into named fields — file, folder, category, system
// detail — plus the machine facts that decide which paths can even be opened
// (app version, OS, system ANSI code page). Without those, "No mapping for the
// Unicode character exists in the target multi-byte code page" looks like a
// broken audio file instead of a code-page problem.
//
// Pure string/JSON work plus one PAL write, so a test target can link it alone.
// No Localization dependency: the caller passes the already-localized category
// labels it shows on screen.

#include "ScanFailureClassification.h"
#include "Version.h"
#include "platform/filesystem.h"
#include "platform/system_environment.inl"

#include <algorithm>
#include <string>
#include <vector>

namespace HarkenSearch {

inline constexpr const char* kScanFailureDiagnosticsSchema = "harken.scan-failure-diagnostics/1";

struct ScanFailureDiagnosticsContext {
    std::string generatedAtUtc;   // ISO-8601 Z, filled by the caller
    std::string appVersion;       // e.g. "1.0.47"
    std::string osVersion;        // e.g. "Windows 10.0.19045"
    std::string ansiCodePage;     // e.g. "936 (GBK)"; empty when unknown
    std::string systemLocale;     // e.g. "zh-CN"; empty when unknown
    std::vector<std::string> folders;
    int discovered = 0;
    int succeeded = 0;
    int skipped = 0;
    int failed = 0;
    std::vector<std::string> messages;  // grouped failure texts, as recorded
    std::vector<int> counts;            // aligned with messages; 1 when missing
};

inline const char* ScanFailureCategoryKey(ScanFailureCategory category) {
    switch (category) {
        case ScanFailureCategory::Path: return "path";
        case ScanFailureCategory::Read: return "read";
        case ScanFailureCategory::Empty: return "empty";
        case ScanFailureCategory::Save: return "save";
        case ScanFailureCategory::Other: break;
    }
    return "other";
}

inline std::string ScanFailureJsonEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (const unsigned char c : text) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                // Control characters never appear in a path; keep the bytes that do.
                if (c < 0x20) {
                    static const char* hex = "0123456789abcdef";
                    out += "\\u00";
                    out += hex[(c >> 4) & 0x0F];
                    out += hex[c & 0x0F];
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out;
}

inline std::string ScanFailureJsonArray(const std::vector<std::string>& values) {
    std::string out = "[";
    for (size_t i = 0; i < values.size(); ++i) {
        if (i > 0) out += ", ";
        out += "\"";
        out += ScanFailureJsonEscape(values[i]);
        out += "\"";
    }
    out += "]";
    return out;
}

// The diagnostic bundle: machine facts, what the scan saw, and one object per
// recorded failure with the file name broken out of the message.
inline std::string BuildScanFailureDiagnosticsJson(const ScanFailureDiagnosticsContext& context,
                                                   const std::vector<std::string>& categoryLabels) {
    std::string json;
    json.reserve(1024 + context.messages.size() * 256);
    json += "{\n";
    json += "  \"schema\": \"" + std::string(kScanFailureDiagnosticsSchema) + "\",\n";
    json += "  \"generatedAt\": \"" + ScanFailureJsonEscape(context.generatedAtUtc) + "\",\n";
    json += "  \"app\": {\n";
    json += "    \"version\": \"" + ScanFailureJsonEscape(context.appVersion) + "\",\n";
    json += "    \"os\": \"" + ScanFailureJsonEscape(context.osVersion) + "\",\n";
    json += "    \"ansiCodePage\": \"" + ScanFailureJsonEscape(context.ansiCodePage) + "\",\n";
    json += "    \"systemLocale\": \"" + ScanFailureJsonEscape(context.systemLocale) + "\"\n";
    json += "  },\n";
    json += "  \"scan\": {\n";
    json += "    \"folders\": " + ScanFailureJsonArray(context.folders) + ",\n";
    json += "    \"discovered\": " + std::to_string(context.discovered) + ",\n";
    json += "    \"ingested\": " + std::to_string(context.succeeded) + ",\n";
    json += "    \"skipped\": " + std::to_string(context.skipped) + ",\n";
    json += "    \"failed\": " + std::to_string(context.failed) + "\n";
    json += "  },\n";

    int listed = 0;
    // A diagnostic entry can represent zero files (a write failure recorded beside
    // the file errors), so the separator cannot ride on the accumulated count: the
    // first written object must never be preceded by a comma.
    bool wroteEntry = false;
    json += "  \"failures\": [\n";
    for (size_t i = 0; i < context.messages.size(); ++i) {
        const std::string& message = context.messages[i];
        if (message.empty()) continue;
        const auto category = ClassifyScanFailure(message);
        const auto labelIndex = static_cast<size_t>(category);
        const int represented = i < context.counts.size() ? context.counts[i] : 1;
        const std::string path = ScanFailurePathText(message);
        std::string file = ScanFailureSubject(message);
        std::string folder;
        if (!path.empty() && path.size() > file.size()) {
            folder = path.substr(0, path.size() - file.size());
            while (!folder.empty() && (folder.back() == '\\' || folder.back() == '/')) folder.pop_back();
        }
        if (wroteEntry) json += ",\n";
        wroteEntry = true;
        json += "    {\n";
        json += "      \"category\": \"" + std::string(ScanFailureCategoryKey(category)) + "\",\n";
        json += "      \"categoryLabel\": \"" +
                ScanFailureJsonEscape(labelIndex < categoryLabels.size() ? categoryLabels[labelIndex] : std::string()) +
                "\",\n";
        json += "      \"file\": \"" + ScanFailureJsonEscape(file) + "\",\n";
        json += "      \"folder\": \"" + ScanFailureJsonEscape(folder) + "\",\n";
        json += "      \"path\": \"" + ScanFailureJsonEscape(path) + "\",\n";
        json += "      \"representedFiles\": " + std::to_string(std::max(0, represented)) + ",\n";
        json += "      \"message\": \"" + ScanFailureJsonEscape(message) + "\"\n";
        json += "    }";
        listed += std::max(0, represented);
    }
    if (wroteEntry) json += "\n";
    json += "  ],\n";
    json += "  \"listedFailures\": " + std::to_string(listed) + ",\n";
    json += "  \"omittedFailures\": " + std::to_string(std::max(0, context.failed - listed)) + "\n";
    json += "}\n";
    return json;
}

// Returns false with a short reason when nothing was written.
inline bool WriteScanFailureDiagnosticsFile(const std::string& pathUtf8,
                                            const ScanFailureDiagnosticsContext& context,
                                            const std::vector<std::string>& categoryLabels,
                                            std::string* error) {
    if (pathUtf8.empty()) {
        if (error) *error = "empty target path";
        return false;
    }
    const std::string json = BuildScanFailureDiagnosticsJson(context, categoryLabels);
    if (!Platform::FileSystem::WriteFileText(pathUtf8, json)) {
        if (error) *error = "write failed: " + pathUtf8;
        return false;
    }
    return true;
}

// Fills the machine facts once, so the dialog button and the isolation QA seam
// cannot describe the same scan differently.
inline ScanFailureDiagnosticsContext MakeScanFailureDiagnosticsContext(
    const std::vector<std::string>& folders, int discovered, int succeeded, int skipped, int failed,
    const std::vector<std::string>& messages, const std::vector<int>& counts,
    const std::string& generatedAtUtc) {
    ScanFailureDiagnosticsContext context;
    context.generatedAtUtc = generatedAtUtc;
#ifdef SOUNDMANAGER_VERSION_STRING
    context.appVersion = SOUNDMANAGER_VERSION_STRING;
#endif
    const auto environment = Platform::SystemEnvironment::QuerySnapshot();
    context.osVersion = environment.osVersion;
    context.ansiCodePage = environment.ansiCodePage;
    context.systemLocale = environment.systemLocale;
    context.folders = folders;
    context.discovered = discovered;
    context.succeeded = succeeded;
    context.skipped = skipped;
    context.failed = failed;
    context.messages = messages;
    context.counts = counts;
    return context;
}

}  // namespace HarkenSearch
