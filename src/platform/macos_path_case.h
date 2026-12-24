#pragma once

#ifdef __APPLE__
#include <algorithm>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <locale.h>
#include <string>
#include <string_view>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <xlocale.h>

namespace Platform::FileSystem {

// Fold for candidate lookup only. APFS itself decides whether two spellings
// refer to the same path.
inline std::string FoldMacPathCase(std::string_view path) {
    const std::string_view original = path;
    std::string folded(path);
    if (std::all_of(path.begin(), path.end(), [](unsigned char byte) { return byte < 128; })) {
        for (char& byte : folded) {
            if (byte >= 'A' && byte <= 'Z') byte += 'a' - 'A';
        }
        return folded;
    }

    static const locale_t utf8 = newlocale(LC_CTYPE_MASK, "en_US.UTF-8", nullptr);
    if (!utf8) return folded;
    folded.clear();
    folded.reserve(path.size());
    mbstate_t reader{};
    mbstate_t writer{};
    while (!path.empty()) {
        wchar_t c = 0;
        const size_t consumed = mbrtowc_l(&c, path.data(), path.size(), &reader, utf8);
        if (consumed == 0 || consumed >= static_cast<size_t>(-2)) return std::string(original);
        char bytes[MB_LEN_MAX];
        const size_t written = wcrtomb_l(bytes, towlower_l(c, utf8), &writer, utf8);
        if (written == static_cast<size_t>(-1)) return std::string(original);
        folded.append(bytes, written);
        path.remove_prefix(consumed);
    }
    return folded;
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
