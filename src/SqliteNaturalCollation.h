#pragma once

#include "Utils.h"
#include "sqlite3.h"

namespace HarkenSearch {

inline int RegisterSqliteNaturalCollation(sqlite3* database) {
    return sqlite3_create_collation(database, "AURA_NATURAL", SQLITE_UTF8, nullptr,
        [](void*, int lhsSize, const void* lhsData, int rhsSize, const void* rhsData) {
            const std::string_view lhs(lhsData ? static_cast<const char*>(lhsData) : "",
                lhsData && lhsSize > 0 ? static_cast<size_t>(lhsSize) : 0);
            const std::string_view rhs(rhsData ? static_cast<const char*>(rhsData) : "",
                rhsData && rhsSize > 0 ? static_cast<size_t>(rhsSize) : 0);
            return CompareNaturalUtf8(lhs, rhs);
        });
}

} // namespace HarkenSearch
