#pragma once

#include <array>
#include <cstdint>
#include <string>

namespace HarkenSearch {

// A file below this size cannot hold a decodable audio payload, so the scanner
// skips it before probing. The skip message and the explanation the user sees
// both state this number, so it lives in one place.
inline constexpr std::uint64_t kScanMinimumAudioBytes = 128;

enum class ScanFailureCategory { Path, Read, Empty, Save, Other };
using ScanFailureCategoryCounts = std::array<int, 5>;

inline ScanFailureCategory ClassifyScanFailure(const std::string& error) {
    const auto starts = [&](const char* prefix) { return error.rfind(prefix, 0) == 0; };
    if (starts("Scan_NetworkLibraryUnreachable") || starts("Cannot read directory") ||
        starts("Cannot read file entry") ||
        starts("Failed to scan directory") || starts("Path not found") || starts("File not found"))
        return ScanFailureCategory::Path;
    if (starts("Scan folder is unavailable")) return ScanFailureCategory::Path;
    if (starts("No audio samples") || starts("No usable audio") || starts("Empty audio") || starts("Audio file too small to decode"))
        return ScanFailureCategory::Empty;
    if (starts("Failed to decode") || starts("Failed to read audio") || starts("Cannot decode") ||
        starts("Cannot read audio") || starts("Failed to open audio"))
        return ScanFailureCategory::Read;
    if (starts("Database write failed") || starts("Scan aborted after database write failure") ||
        starts("Failed to save") || starts("Failed to seed") ||
        starts("Failed to snapshot rollback") || starts("Scan cancelled but rollback failed"))
        return ScanFailureCategory::Save;
    return ScanFailureCategory::Other;
}

// The failure row for a file the disk could not deliver. "Cannot read audio"
// puts it in the Read category; the trailing note says what happened.
inline constexpr const char* kDiskReadErrorNote = " (disk read error)";
inline constexpr const char* kDiskStalledNote = " (the disk stopped responding)";
inline std::string UnreadableAudioMessage(const std::string& path, bool stalled) {
    return "Cannot read audio: " + path + (stalled ? kDiskStalledNote : kDiskReadErrorNote);
}
inline bool IsDiskFailure(const std::string& error, const char* note) {
    const std::string ending = note;
    return error.rfind("Cannot read audio: ", 0) == 0 && error.size() > ending.size() &&
        error.compare(error.size() - ending.size(), ending.size(), ending) == 0;
}

// Full path a failure message names; empty when the message carries no absolute
// path. The one place that reads the "prefix: <absolute path>" shape, so the
// list row, the detail text and the CSV export cannot drift apart.
inline std::string ScanFailurePathText(const std::string& error) {
    const auto marker = error.find(": ");
    if (marker == std::string::npos) return {};
    auto path = error.substr(marker + 2);
    const bool absolute = (!path.empty() && (path[0] == '/' || path[0] == '\\')) ||
        (path.size() > 2 && path[1] == ':' && (path[2] == '/' || path[2] == '\\'));
    if (!absolute) return {};
    const bool posixPath = path.front() == '/';
    const auto detail = path.rfind(" (");
    if (detail != std::string::npos && path.back() == ')') path.resize(detail);
    while (!path.empty() && (path.back() == '/' || (!posixPath && path.back() == '\\'))) path.pop_back();
    return path;
}

// A scan hit one directory entry it could not read, so only that file (or that
// subdirectory) is missing from the library. Recorded one entry at a time with
// the entry's own path, unlike the folder-level "Cannot read directory" rows.
inline bool IsScanFailureEntryRead(const std::string& error) {
    return error.rfind("Cannot read file entry", 0) == 0;
}

inline std::string ScanFailureSubject(const std::string& error) {
    const auto path = ScanFailurePathText(error);
    if (path.empty()) return {};
    const auto slash = path.find_last_of(path.front() == '/' ? "/" : "/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

} // namespace HarkenSearch
