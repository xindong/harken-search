#pragma once

#include <cstddef>
#include <string_view>

// Identity of the clip package format. Kept free of I/O headers so
// scan, filter and playback code can recognize a package without pulling in
// the archive reader.
namespace harken::clippackage {

inline constexpr bool AppEnabled = false;
inline constexpr char Extension[] = ".clippackage";
// Format label stored in the library and shown in the format column/filter.
// Upper-case extension, like the labels of the other formats.
inline constexpr char Format[] = "CLIPPACKAGE";

template <class Char> bool IsPackagePath(std::basic_string_view<Char> path) noexcept {
    constexpr std::size_t size = sizeof(Extension) - 1;
    if (path.size() < size)
        return false;
    path.remove_prefix(path.size() - size);
    for (std::size_t i = 0; i < size; ++i) {
        auto c = path[i];
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if (c != static_cast<Char>(Extension[i]))
            return false;
    }
    return true;
}
inline bool IsPackagePath(std::string_view path) noexcept { return IsPackagePath<char>(path); }

inline bool IsOfflinePath(std::string_view path) noexcept {
    return !AppEnabled && IsPackagePath(path);
}

} // namespace harken::clippackage
