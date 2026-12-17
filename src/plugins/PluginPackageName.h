#pragma once

#include <string_view>

namespace harken::plugins {

inline constexpr std::string_view kPackageExtension = ".harkenplugin";

inline bool IsPackageName(std::string_view path) {
    if (path.size() <= kPackageExtension.size()) return false;
    const auto end = path.substr(path.size() - kPackageExtension.size());
    for (std::size_t index = 0; index < end.size(); ++index) {
        const char c = end[index];
        if ((c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) != kPackageExtension[index]) return false;
    }
    return true;
}

}
