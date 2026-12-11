// The scan failure diagnostics bundle: one JSON an AI can read without the
// machine that produced it. The grouping/capping of the live dialog means the
// bundle has to carry both the listed rows and the machine facts, so this test
// locks the field names, the per-file breakdown and the escaping.

#include "ScanFailureDiagnostics.h"

#include <iostream>
#include <string>

namespace {

int g_failures = 0;

void Expect(bool condition, const char* message) {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    ++g_failures;
}

void ExpectContains(const std::string& haystack, const std::string& needle, const char* message) {
    if (haystack.find(needle) != std::string::npos) return;
    std::cerr << "FAIL: " << message << "\n  missing: " << needle << '\n';
    ++g_failures;
}

void ExpectNotContains(const std::string& haystack, const std::string& needle, const char* message) {
    if (haystack.find(needle) == std::string::npos) return;
    std::cerr << "FAIL: " << message << "\n  unexpected: " << needle << '\n';
    ++g_failures;
}

}  // namespace

int main() {
    using namespace HarkenSearch;

    // A name outside the system code page: the whole point of the bundle is that
    // an AI can see this file name instead of only its parent folder.
    const std::string unicodeName = "BOM_Explosion_\xF0\x9F\x92\xA5_v02.wav";  // 💥
    const std::string unicodePath = "D:/sfx/pack/" + unicodeName;

    {
        ScanFailureDiagnosticsContext context;
        context.generatedAtUtc = "2026-12-10T04:30:00Z";
        context.appVersion = "1.0.47";
        context.osVersion = "Windows 10.0.19045";
        context.ansiCodePage = "936 (GBK)";
        context.systemLocale = "zh-CN";
        context.folders = {"D:/sfx/pack"};
        context.discovered = 120;
        context.succeeded = 117;
        context.skipped = 1;
        context.failed = 3;
        context.messages = {
            "Cannot read file entry: " + unicodePath +
                " (No mapping for the Unicode character exists in the target multi-byte code page.)",
            "Audio file too small to decode (12 bytes, minimum 128): D:/sfx/pack/empty.wav",
            "Failed to decode audio: D:/sfx/pack/broken.wav (bad header)",
        };
        context.counts = {1, 1, 1};

        const std::vector<std::string> labels = {"path", "read", "empty", "save", "other"};
        const std::string json = BuildScanFailureDiagnosticsJson(context, labels);

        ExpectContains(json, "\"schema\": \"" + std::string(kScanFailureDiagnosticsSchema) + "\"", "schema id");
        ExpectContains(json, "\"ansiCodePage\": \"936 (GBK)\"", "code page is recorded");
        ExpectContains(json, "\"os\": \"Windows 10.0.19045\"", "os version is recorded");
        ExpectContains(json, "\"version\": \"1.0.47\"", "app version is recorded");
        ExpectContains(json, "\"discovered\": 120", "discovered count");
        ExpectContains(json, "\"ingested\": 117", "ingested count");
        ExpectContains(json, "\"failed\": 3", "failed count");
        ExpectContains(json, "\"folders\": [\"D:/sfx/pack\"]", "scanned folders");

        // The entry-level row names its own file and keeps the parent folder apart.
        ExpectContains(json, "\"file\": \"" + unicodeName + "\"", "file name survives the message");
        ExpectContains(json, "\"folder\": \"D:/sfx/pack\"", "parent folder split out");
        ExpectContains(json, "\"category\": \"path\"", "entry read failure counts as a path failure");
        ExpectContains(json, "\"categoryLabel\": \"path\"", "localized caption is passed through");
        ExpectContains(json, "\"representedFiles\": 1", "per-row represented count");

        ExpectContains(json, "\"category\": \"empty\"", "too-small rows keep the empty category");
        ExpectContains(json, "\"category\": \"read\"", "decode failures keep the read category");

        // Nothing is dropped silently: 3 recorded == 3 listed.
        ExpectContains(json, "\"listedFailures\": 3", "listed total");
        ExpectContains(json, "\"omittedFailures\": 0", "omitted total");
    }

    {
        // The scan error log is capped, so the gap has to be visible instead of
        // pretending the listed rows are the whole story.
        ScanFailureDiagnosticsContext context;
        context.failed = 243;
        context.messages = {"Cannot read file entry: D:/a.wav (no mapping)"};
        context.counts = {11};
        const std::string json = BuildScanFailureDiagnosticsJson(context, {});
        ExpectContains(json, "\"listedFailures\": 11", "grouped rows count every covered file");
        ExpectContains(json, "\"omittedFailures\": 232", "unlisted failures stay visible");
    }

    {
        // A diagnostic entry carries zero files (a write failure recorded beside the
        // file errors). Separators must follow "an object was written", not the
        // accumulated file count, or the first real entry loses its comma.
        ScanFailureDiagnosticsContext context;
        context.failed = 2;
        context.messages = {
            "Database write failed during scan: forced failure",
            "Cannot read file entry: D:/a.wav (no mapping)",
        };
        context.counts = {0, 2};
        const std::string json = BuildScanFailureDiagnosticsJson(context, {});
        ExpectContains(json, "},\n    {\n", "a zero-file entry still separates the next object");
        Expect(json.find("}\n    {\n") == std::string::npos, "objects are never adjacent without a comma");
        ExpectContains(json, "\"representedFiles\": 0", "the diagnostic entry keeps its zero count");
        ExpectContains(json, "\"listedFailures\": 2", "zero-file entries do not inflate the listed total");
    }

    {
        // Quotes, backslashes and control characters must not break the JSON.
        ScanFailureDiagnosticsContext context;
        context.failed = 1;
        context.messages = {"Cannot read file entry: C:\\a \"b\"\\c.wav (line\nbreak)"};
        const std::string json = BuildScanFailureDiagnosticsJson(context, {});
        ExpectContains(json, "\\\"b\\\"", "quotes are escaped");
        ExpectContains(json, "\\\\c.wav", "backslashes are escaped");
        ExpectNotContains(json, "line\nbreak", "raw newlines never reach the file");
    }

    {
        ScanFailureDiagnosticsContext context;
        const std::string json = BuildScanFailureDiagnosticsJson(context, {});
        ExpectContains(json, "\"failures\": [", "an empty scan still writes the field");
        ExpectContains(json, "\"listedFailures\": 0", "empty listed total");
    }

    if (g_failures != 0) {
        std::cerr << g_failures << " failure(s)\n";
        return 1;
    }
    std::cout << "ScanFailureDiagnostics OK\n";
    return 0;
}
