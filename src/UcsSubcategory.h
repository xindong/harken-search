#pragma once

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace UcsSubcategory {

inline bool IsAsciiWhitespace(unsigned char value) {
    return value == ' ' || value == '\t' || value == '\r' || value == '\n' ||
           value == '\f' || value == '\v';
}

// Canonical comparison form used by query input, ingestion, and derived-index rebuilds.
inline std::string NormalizeValue(std::string_view value) {
    size_t first = 0;
    size_t last = value.size();
    while (first < last && IsAsciiWhitespace(static_cast<unsigned char>(value[first]))) ++first;
    while (last > first && IsAsciiWhitespace(static_cast<unsigned char>(value[last - 1]))) --last;

    std::string normalized(value.substr(first, last - first));
    for (char& character : normalized) {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte >= 'a' && byte <= 'z') character = static_cast<char>(byte - 'a' + 'A');
    }
    return normalized;
}

// Splits comma-separated values, trims outer ASCII whitespace, preserves the first spelling,
// and deduplicates case-insensitively for source-aware display.
inline std::vector<std::string> SplitRawValues(std::string_view rawValue) {
    std::vector<std::string> values;
    std::unordered_set<std::string> seen;
    size_t start = 0;
    while (start <= rawValue.size()) {
        const size_t comma = rawValue.find(',', start);
        const size_t end = comma == std::string_view::npos ? rawValue.size() : comma;
        size_t first = start;
        size_t last = end;
        while (first < last && IsAsciiWhitespace(static_cast<unsigned char>(rawValue[first]))) ++first;
        while (last > first && IsAsciiWhitespace(static_cast<unsigned char>(rawValue[last - 1]))) --last;
        const std::string rawToken(rawValue.substr(first, last - first));
        const std::string normalized = NormalizeValue(rawToken);
        if (!normalized.empty() && seen.insert(normalized).second) values.push_back(rawToken);
        if (comma == std::string_view::npos) break;
        start = comma + 1;
    }
    return values;
}

// Splits comma-separated raw values, normalizes them, drops empty values, and deduplicates.
inline std::vector<std::string> SplitValues(std::string_view rawValue) {
    std::vector<std::string> values;
    for (const auto& rawToken : SplitRawValues(rawValue))
        values.push_back(NormalizeValue(rawToken));
    return values;
}

// Produces a SQLite GLOB prefix pattern while treating user wildcard characters literally.
inline std::string BuildPrefixGlobPattern(std::string_view prefix) {
    const std::string normalized = NormalizeValue(prefix);
    std::string pattern;
    pattern.reserve(normalized.size() * 4 + 1);
    for (char character : normalized) {
        switch (character) {
            case '*': pattern += "[*]"; break;
            case '?': pattern += "[?]"; break;
            case '[': pattern += "[[]"; break;
            case ']': pattern += "[]]"; break;
            default: pattern.push_back(character); break;
        }
    }
    pattern.push_back('*');
    return pattern;
}

} // namespace UcsSubcategory
