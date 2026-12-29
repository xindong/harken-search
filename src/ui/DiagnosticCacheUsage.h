#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace harken::diagnostic_overlay {

inline void FormatCacheUsage(char* out, std::size_t length, std::uint64_t used, std::uint64_t limit) {
    constexpr double kKiB = 1024.0;
    constexpr double kMiB = kKiB * kKiB;
    if (used > 0 && used < kKiB) {
        std::snprintf(out, length, "%llu B / %.0f MB", static_cast<unsigned long long>(used), limit / kMiB);
    } else if (used > 0 && used < kMiB * 0.05) {
        std::snprintf(out, length, "%.1f KiB / %.0f MB", used / kKiB, limit / kMiB);
    } else {
        std::snprintf(out, length, "%.1f / %.0f MB", used / kMiB, limit / kMiB);
    }
}

}
