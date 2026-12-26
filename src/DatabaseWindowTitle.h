#pragma once

#include "Localization.h"
#include "Utils.h"

#include <cstdint>
#include <cstdio>
#include <string>

inline std::string BuildDatabaseWindowTitleUtf8(const std::string& path, std::int64_t fileCount) {
    const auto name = GetDatabaseDisplayNameUtf8(path);
    const auto count = static_cast<long long>(fileCount);
    const char* format = L(WinTitle_DatabaseFmt);
    const int length = std::snprintf(nullptr, 0, format, name.c_str(), count);
    if (length < 0) return name;
    std::string title(static_cast<size_t>(length), '\0');
    std::snprintf(title.data(), title.size() + 1, format, name.c_str(), count);
    return title;
}
