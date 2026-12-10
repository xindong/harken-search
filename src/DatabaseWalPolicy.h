#pragma once

#include "sqlite3.h"
#include <string>

namespace HarkenSearch {

inline constexpr sqlite3_int64 kWalRecycleLimitBytes = 128LL * 1024 * 1024;

inline int SetWalRecycleLimit(sqlite3* database, const char* schema,
                              sqlite3_int64 limit = kWalRecycleLimitBytes) {
    const std::string sql = std::string("PRAGMA ") + schema + ".journal_size_limit=" + std::to_string(limit);
    return sqlite3_exec(database, sql.c_str(), nullptr, nullptr, nullptr);
}

struct WalCheckpointResult {
    int status = SQLITE_OK;
    int logFrames = -1;
    int checkpointedFrames = -1;

    bool complete() const {
        return status == SQLITE_OK &&
            ((logFrames == 0 && checkpointedFrames == 0) ||
             (logFrames == -1 && checkpointedFrames == -1));
    }
};

inline WalCheckpointResult TryTruncateWal(sqlite3* database, const char* schema) {
    WalCheckpointResult result;
    if (sqlite3_get_autocommit(database) == 0) {
        result.status = SQLITE_BUSY;
        return result;
    }
    sqlite3_stmt* timeout = nullptr;
    result.status = sqlite3_prepare_v2(database, "PRAGMA busy_timeout", -1, &timeout, nullptr);
    if (result.status != SQLITE_OK) return result;
    result.status = sqlite3_step(timeout);
    const int previous = result.status == SQLITE_ROW ? sqlite3_column_int(timeout, 0) : 0;
    sqlite3_finalize(timeout);
    if (result.status != SQLITE_ROW) return result;
    sqlite3_busy_timeout(database, 0);
    result.status = sqlite3_wal_checkpoint_v2(database, schema, SQLITE_CHECKPOINT_TRUNCATE,
                                               &result.logFrames, &result.checkpointedFrames);
    sqlite3_busy_timeout(database, previous);
    return result;
}

}
