#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace harken::reaper_project {

#if defined(_WIN32) || defined(__APPLE__)
inline constexpr bool AppEnabled = true;
#else
inline constexpr bool AppEnabled = false;
#endif
inline constexpr char Extension[] = ".rpp";
inline constexpr char Format[] = "RPP";
// Product name shown as the project list tag; a brand, so it is not translated.
inline constexpr char HostName[] = "REAPER";
inline constexpr char Sidecar[] = ".harken-reaper";
inline constexpr char Incoming[] = ".harken-reaper-incoming";

template<class Char>
bool EqualsAscii(std::basic_string_view<Char> value, std::string_view match) noexcept {
    if (value.size() != match.size()) return false;
    for (size_t index = 0; index < value.size(); ++index) {
        auto ch = value[index];
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
        if (ch != static_cast<Char>(match[index])) return false;
    }
    return true;
}

template<class Char> bool IsProjectPath(std::basic_string_view<Char> path) noexcept {
    constexpr size_t length = sizeof(Extension) - 1;
    return path.size() >= length && EqualsAscii(path.substr(path.size() - length), Extension);
}
inline bool IsProjectPath(std::string_view path) noexcept { return IsProjectPath<char>(path); }

template<class Char> bool IsInternalPath(std::basic_string_view<Char> path) noexcept {
    size_t begin = 0;
    for (size_t index = 0; index <= path.size(); ++index) {
        if (index < path.size() && path[index] != '/' && path[index] != '\\') continue;
        const auto part = path.substr(begin, index - begin);
        if (EqualsAscii(part, Sidecar) || EqualsAscii(part, Incoming)) return true;
        begin = index + 1;
    }
    return false;
}
inline bool IsInternalPath(std::string_view path) noexcept { return IsInternalPath<char>(path); }

struct Item {
    std::string id;
    double projectStart = 0;
    double length = 0;
    double sourceOffset = 0;
    double start = 0;
    double duration = 0;
};

struct Track {
    std::string id;
    std::string name;
    std::filesystem::path stem;
    std::vector<Item> items;
};

struct Preview {
    std::filesystem::path mix;
    double renderStart = 0;
    double renderEnd = 0;
    uint32_t sampleRate = 0;
    uint64_t frames = 0;
    std::vector<Track> tracks;
    double Duration() const noexcept { return static_cast<double>(frames) / sampleRate; }
};

bool IsPublished(const std::filesystem::path& path) noexcept;
bool IsIndexable(const std::filesystem::path& path) noexcept;
std::filesystem::path NativeTransferPath(const std::filesystem::path& path) noexcept;
Preview ReadPreview(const std::filesystem::path& path);

}
