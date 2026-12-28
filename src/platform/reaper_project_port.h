#pragma once

#include <CoreFoundation/CoreFoundation.h>
#include <sys/stat.h>
#include <string>
#include <string_view>
#include <filesystem>

namespace Platform::ReaperMac {
// Carry the selected profile through the shared bridge client. Never guess
// another REAPER instance if the configured resource directory is missing.
inline constexpr std::wstring_view MediaPrefix = L"harken-reaper-profile:";
inline std::wstring MediaChannel(const std::string& resource) {
    return std::wstring(MediaPrefix) + std::filesystem::u8path(resource).wstring();
}

// Separate portable/test REAPER profiles from the logged-in user's active host.
// Match the directory identity even when macOS returns a decomposed path.
inline CFStringRef CreatePortName(const char* resourcePath) {
    struct stat info{};
    if (!resourcePath || stat(resourcePath, &info) != 0 || !S_ISDIR(info.st_mode)) return nullptr;
    return CFStringCreateWithFormat(nullptr, nullptr, CFSTR("com.harken.reaper.project.v1.%u.%llu"),
                                    static_cast<unsigned>(info.st_dev), static_cast<unsigned long long>(info.st_ino));
}
} // namespace Platform::ReaperMac
