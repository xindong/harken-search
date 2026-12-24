#pragma once

#ifdef __APPLE__
#include <CoreFoundation/CFString.h>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits.h>
#include <memory>
#include <string>
#include <string_view>
#include <unistd.h>

namespace Platform::FileSystem {

// Fold for candidate lookup only. APFS itself decides whether two spellings
// refer to the same path.
inline std::string FoldMacPathCase(std::string_view path) {
    std::string folded(path);
    if (std::all_of(path.begin(), path.end(), [](unsigned char byte) { return byte < 128; })) {
        for (char& byte : folded) {
            if (byte >= 'A' && byte <= 'Z') byte += 'a' - 'A';
        }
        return folded;
    }

    const auto release = [](CFTypeRef value) { CFRelease(value); };
    const auto* bytes = reinterpret_cast<const UInt8*>(path.data());
    std::unique_ptr<const __CFString, decltype(release)> source(
        CFStringCreateWithBytes(nullptr, bytes, path.size(), kCFStringEncodingUTF8, false), release);
    if (!source) return folded;

    std::unique_ptr<__CFString, decltype(release)> normalized(
        CFStringCreateMutableCopy(nullptr, 0, source.get()), release);
    if (!normalized) return folded;
    CFStringFold(normalized.get(), kCFCompareCaseInsensitive, nullptr);
    CFStringNormalize(normalized.get(), kCFStringNormalizationFormC);
    const auto length = CFStringGetLength(normalized.get());
    const auto capacity = CFStringGetMaximumSizeForEncoding(length, kCFStringEncodingUTF8);
    if (capacity < 0) return folded;
    std::string result(static_cast<size_t>(capacity), '\0');
    CFIndex used = 0;
    const auto converted = CFStringGetBytes(normalized.get(), CFRangeMake(0, length),
        kCFStringEncodingUTF8, 0, false, reinterpret_cast<UInt8*>(result.data()), capacity, &used);
    if (converted != length) return folded;
    result.resize(static_cast<size_t>(used));
    return result;
}

inline bool IsMacCaseInsensitivePath(const std::string& path) {
    return !path.empty() && path.front() == '/' && pathconf(path.c_str(), _PC_CASE_SENSITIVE) == 0;
}

inline bool SameMacPathSpelling(const std::string& first, const std::string& second) {
    if (first == second) return true;
    if (!IsMacCaseInsensitivePath(first)) return false;
    char firstPath[PATH_MAX];
    char secondPath[PATH_MAX];
    return realpath(first.c_str(), firstPath) && realpath(second.c_str(), secondPath) &&
           std::strcmp(firstPath, secondPath) == 0;
}

} // namespace Platform::FileSystem
#endif
