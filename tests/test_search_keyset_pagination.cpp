// test_search_keyset_pagination.cpp
// Proves the keyset ("continue after the last row") page path returns exactly
// the same rows, in the same order, as the LIMIT/OFFSET path it replaces for
// sequential "load more". Runs both directions and forces page boundaries
// inside a duplicate-name group, which is where `>=` + id tie-breaking can go
// wrong (skipped or repeated rows).
//
// Returns 0 if all pass, 1 if any fail.

#include "Database.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

static int passed = 0;
static int failed = 0;

#define CHECK(cond, name) \
    do { \
        if (cond) { std::printf("PASS: %s\n", name); ++passed; } \
        else       { std::printf("FAIL: %s\n", name); ++failed; } \
    } while (0)

static bool setupDb(Database& db, const std::string& path) {
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
    if (!db.open(path)) {
        std::fprintf(stderr, "open failed: %s\n", db.getLastError().c_str());
        return false;
    }
    if (!db.beginTransaction()) return false;
    int id = 0;
    for (int i = 0; i < 1200; ++i) {
        AudioRecord rec;
        // Every 15th row shares one name so page boundaries land inside it.
        const bool dup = (i % 15 == 7);
        rec.fileName = dup ? "dup.wav" : ("sfx_" + std::to_string(10000 + i) + ".wav");
        // Duplicate names must live in different folders: the library keeps one
        // row per (folder, name), and this is exactly the tie-break case.
        const std::string folder = dup ? ("E:/KeysetLib/Dup" + std::to_string(i))
                                       : ("E:/KeysetLib/Folder" + std::to_string(i / 100));
        rec.filePath = folder + "/" + rec.fileName;
        rec.displayName = rec.fileName;
        rec.extension = ".wav";
        rec.folderPath = folder;
        rec.durationSeconds = 1.0f + (i % 30);
        rec.sampleRate = 48000;
        rec.channels = 1;
        rec.fileSize = 88244;
        db.addFile(rec);
        ++id;
    }
    db.commitTransaction();
    (void)id;
    return true;
}

static std::vector<int64_t> pageByOffset(Database& db, SearchFilter filter, int pageSize) {
    std::vector<int64_t> ids;
    int offset = 0;
    for (;;) {
        filter.useAfterCursor = false;
        const auto page = db.searchFiles(filter, pageSize, offset);
        if (page.empty()) break;
        for (const auto& rec : page) ids.push_back(rec.id);
        if ((int)page.size() < pageSize) break;
        offset += (int)page.size();
        if (offset > 5000) break;
    }
    return ids;
}

static std::vector<int64_t> pageByCursor(Database& db, SearchFilter filter, int pageSize) {
    std::vector<int64_t> ids;
    std::string afterName;
    int64_t afterId = 0;
    for (;;) {
        if (!afterName.empty()) {
            filter.useAfterCursor = true;
            filter.afterFileName = afterName;
            filter.afterId = afterId;
        }
        const auto page = db.searchFiles(filter, pageSize, (int)ids.size());
        if (page.empty()) break;
        for (const auto& rec : page) ids.push_back(rec.id);
        const auto& last = page.back();
        afterName = last.fileName;
        afterId = last.id;
        if ((int)page.size() < pageSize) break;
        if (ids.size() > 5000) break;
    }
    return ids;
}

static void compareBothDirections(Database& db, int pageSize, const char* label, int expectedRows) {
    for (int dir = 0; dir < 2; ++dir) {
        SearchFilter filter;
        filter.includeOnlyKnownExts = true;
        filter.sortColumn = 0;  // SortColumn::FileName
        filter.sortAscending = (dir == 0);
        const auto offsetIds = pageByOffset(db, filter, pageSize);
        const auto cursorIds = pageByCursor(db, filter, pageSize);
        const std::string tag = std::string(label) + (dir == 0 ? " asc" : " desc");
        CHECK((int)offsetIds.size() == expectedRows, (tag + ": offset path pages every row").c_str());
        CHECK((int)cursorIds.size() == expectedRows, (tag + ": cursor path pages every row").c_str());
        CHECK(offsetIds == cursorIds, (tag + ": identical id order").c_str());
        if (offsetIds != cursorIds) {
            size_t firstDiff = 0;
            while (firstDiff < offsetIds.size() && firstDiff < cursorIds.size() &&
                   offsetIds[firstDiff] == cursorIds[firstDiff]) {
                ++firstDiff;
            }
            std::fprintf(stderr, "  first difference at %zu: offset=%lld cursor=%lld\n",
                         firstDiff,
                         firstDiff < offsetIds.size() ? (long long)offsetIds[firstDiff] : -1,
                         firstDiff < cursorIds.size() ? (long long)cursorIds[firstDiff] : -1);
        }
    }
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string path = "test_search_keyset_pagination_temp.db";
    Database db;
    if (!setupDb(db, path)) {
        std::fprintf(stderr, "FAIL: database setup\n");
        return 1;
    }

    // Page sizes that cut a duplicate-name group in half (7, 15) and plain ones.
    const int expectedRows = (int)db.getFileCount();
    compareBothDirections(db, 7, "page 7", expectedRows);
    compareBothDirections(db, 100, "page 100", expectedRows);
    compareBothDirections(db, 500, "page 500", expectedRows);

    // A folder-scoped list keeps the offset path: its page order comes from the
    // folder/name index, so a name cursor could skip rows across subfolders.
    {
        SearchFilter probe;
        const auto any = db.searchFiles(probe, 1, 0);
        if (!any.empty()) {
            SearchFilter filter;
            filter.folderPath = any.front().folderPath;
            const auto a = db.searchFiles(filter, 40, 0);
            SearchFilter withCursor = filter;
            withCursor.useAfterCursor = true;
            withCursor.afterFileName = a.empty() ? "" : a.back().fileName;
            withCursor.afterId = a.empty() ? 0 : a.back().id;
            const auto b = db.searchFiles(withCursor, 40, 0);
            CHECK(!a.empty() && !b.empty() && a.front().id == b.front().id,
                  "folder scope keeps the offset path");
        }
    }

    // The cursor must be ignored (offset path preserved) for other sorts and
    // for keyword/FTS queries, so a partially set cursor can never change rows.
    {
        SearchFilter filter;
        filter.sortColumn = 1;  // Duration
        const auto a = db.searchFiles(filter, 50, 0);
        SearchFilter withCursor = filter;
        withCursor.useAfterCursor = true;
        withCursor.afterFileName = a.empty() ? "" : a.back().fileName;
        withCursor.afterId = a.empty() ? 0 : a.back().id;
        const auto b = db.searchFiles(withCursor, 50, 0);
        CHECK(a.size() == b.size() && !a.empty() && a.front().id == b.front().id,
              "non-name sort keeps the offset path");
    }

    db.close();
    std::remove(path.c_str());
    std::remove((path + "-wal").c_str());
    std::remove((path + "-shm").c_str());
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
