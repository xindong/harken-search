#pragma once

#include <cstdint>
#include <string>

#ifdef __APPLE__
#include <cerrno>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace HarkenSearch {

inline std::string ExternalAiBridgeEndpoint(const std::string& libraryId)
{
    // Keep the same FNV-1a name as the Windows connector.
    std::uint64_t value = 1469598103934665603ull;
    for (unsigned char unit : libraryId) {
        value ^= unit;
        value *= 1099511628211ull;
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string hash(16, '0');
    for (auto unit = hash.rbegin(); unit != hash.rend(); ++unit) {
        *unit = hex[value & 0x0F];
        value >>= 4;
    }
#ifdef __APPLE__
    // AF_UNIX paths are limited to 103 bytes on macOS. The per-user
    // temporary directory may itself exceed that limit.
    const auto directory = "/private/tmp/harken-external-ai-" + std::to_string(geteuid());
    if (mkdir(directory.c_str(), 0700) != 0 && errno != EEXIST) return {};
    struct stat status{};
    if (lstat(directory.c_str(), &status) != 0 || !S_ISDIR(status.st_mode) ||
        status.st_uid != geteuid() || (status.st_mode & 0077)) {
        return {};
    }
    return directory + "/" + hash;
#else
    return "\\\\.\\pipe\\harken-external-ai-" + hash;
#endif
}

}  // namespace HarkenSearch
