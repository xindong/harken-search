#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "src/PlaylistFolderTree.h"

#include <cstdio>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

static int g_failures = 0;

static void check(bool cond, const char* desc) {
    if (cond) {
        std::printf("PASS: %s\n", desc);
    } else {
        std::printf("FAIL: %s\n", desc);
        ++g_failures;
    }
}

static AudioRecord record(int64_t id, const std::string& filePath, const std::string& folderPath = "") {
    AudioRecord r;
    r.id = id;
    r.filePath = filePath;
    r.folderPath = folderPath;
    return r;
}

static const FolderInfo* childNamed(const FolderInfo& node, const std::string& name) {
    for (const FolderInfo& child : node.subfolders) {
        if (child.name == name) return &child;
    }
    return nullptr;
}

static int countOccurrences(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return 0;
    int count = 0;
    size_t pos = 0;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

static const FolderInfo* descend(const FolderInfo& node, const std::vector<const char*>& names) {
    const FolderInfo* current = &node;
    for (const char* name : names) {
        if (!current) return nullptr;
        current = childNamed(*current, name);
    }
    return current;
}

static bool sameTree(const FolderInfo& a, const FolderInfo& b) {
    if (a.name != b.name || a.displayName != b.displayName ||
        a.fileCount != b.fileCount || a.subfolders.size() != b.subfolders.size()) {
        return false;
    }
    for (size_t i = 0; i < a.subfolders.size(); ++i) {
        if (!sameTree(a.subfolders[i], b.subfolders[i])) return false;
    }
    return true;
}

namespace fs = std::filesystem;

fs::path Utf8ToPath(const std::string& str);
std::string PathToUtf8(const fs::path& p);

static std::string readTextFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static std::string sliceAround(const std::string& haystack, const std::string& needle, size_t before, size_t after) {
    const size_t pos = haystack.find(needle);
    if (pos == std::string::npos) return {};
    const size_t start = (pos > before) ? (pos - before) : 0;
    size_t end = pos + needle.size() + after;
    if (end > haystack.size()) end = haystack.size();
    return haystack.substr(start, end - start);
}

int main() {
#ifdef _WIN32
    const std::string fixtureRoot = "H:/";
    const char* rootName = "h:";
#else
    const std::string fixtureRoot = "/Volumes/";
    const char* rootName = "Volumes";
#endif
    const auto folderKey = [&](const std::string& relativePath) {
        return HarkenSearch::CanonicalFolderPath(fixtureRoot + relativePath);
    };
    const std::string fireKey = folderKey("Sound effect/FX/Fire");
    const std::string whooshKey = folderKey("Sound effect/FX/Whoosh");
    const std::vector<AudioRecord> records = {
        record(1, fixtureRoot + "Sound effect/FX/Fire/Scrape_01.wav", fireKey),
        record(2, fixtureRoot + "Sound effect/FX/Fire/Scrape_02.wav", fireKey),
        record(3, fixtureRoot + "Sound effect/FX/Whoosh/Whoosh_01.wav", whooshKey),
        record(4, fixtureRoot + "Sound effect/Impacts/Hit_01.wav"),
    };

    const FolderInfo tree = BuildPlaylistFolderTreeFromRecords(records);
    check(tree.fileCount == 4, "playlist folder tree root count reflects playlist size");

    const FolderInfo* pathRoot = childNamed(tree, rootName);
    check(pathRoot != nullptr, "playlist folder tree creates the first path node");
    const auto keyName = [&](const char* name) {
        const std::string key = folderKey(name);
        return key.substr(key.find_last_of("/\\") + 1);
    };
    const std::string soundName = keyName("Sound effect");
    const std::string fxName = keyName("FX");
    const std::string fireName = keyName("Fire");
    const std::string whooshName = keyName("Whoosh");
    const FolderInfo* sound = pathRoot ? childNamed(*pathRoot, soundName) : nullptr;
    check(sound != nullptr && sound->displayName == "Sound effect",
          "playlist folder tree preserves raw display case from file paths");
    const FolderInfo* fx = sound ? childNamed(*sound, fxName) : nullptr;
    const FolderInfo* fire = fx ? childNamed(*fx, fireName) : nullptr;
    const FolderInfo* whoosh = fx ? childNamed(*fx, whooshName) : nullptr;
    check(fire != nullptr && fire->fileCount == 2,
          "playlist folder tree counts direct files in a playlist folder");
    check(whoosh != nullptr && whoosh->fileCount == 1,
          "playlist folder tree keeps sibling folders scoped to the playlist");

    const std::vector<AudioRecord> loadedPage = {records[0], records[1]};
    const std::vector<AudioRecord> fullMembers = records;
    const FolderInfo pageTree = BuildPlaylistFolderTreeFromRecords(loadedPage);
    const FolderInfo fullTree = BuildPlaylistFolderTreeFromCompleteMembers(fullMembers, loadedPage);
    const std::vector<const char*> fxNodes = {rootName, soundName.c_str(), fxName.c_str()};
    const FolderInfo* pageFx = descend(pageTree, fxNodes);
    const FolderInfo* fullFx = descend(fullTree, fxNodes);
    check(pageFx && childNamed(*pageFx, whooshName) == nullptr,
          "a loaded page alone omits folders that only exist on later pages");
    const FolderInfo* fullWhoosh = fullFx ? childNamed(*fullFx, whooshName) : nullptr;
    check(fullWhoosh && fullWhoosh->fileCount == 1 &&
              fullTree.fileCount == 4,
          "playlist folder tree uses the complete member set, not the loaded page");

    const std::vector<PlaylistFolderCount> folderCounts = {
        {fireKey, fixtureRoot + "Sound effect/FX/Fire", 2},
        {whooshKey, fixtureRoot + "Sound effect/FX/Whoosh", 1},
        {folderKey("Sound effect/Impacts"), fixtureRoot + "Sound effect/Impacts", 1},
    };
    const FolderInfo countTree = BuildPlaylistFolderTreeFromFolderCounts(folderCounts, 4);
    check(countTree.fileCount == 4,
          "folder-count tree keeps the complete playlist member total");
    check(sameTree(countTree, fullTree),
          "folder-count tree matches the record-built tree exactly");
    const std::vector<PlaylistFolderCount> prefixSiblingCounts = {
        {"h:/foo", "H:/foo", 1},
        {"h:/foo-bar", "H:/foo-bar", 2},
        {"h:/foo/child", "H:/foo/child", 3},
    };
    const std::vector<AudioRecord> prefixSiblingRecords = {
        record(10, "H:/foo/a.wav", "h:/foo"),
        record(11, "H:/foo-bar/b1.wav", "h:/foo-bar"),
        record(12, "H:/foo-bar/b2.wav", "h:/foo-bar"),
        record(13, "H:/foo/child/c1.wav", "h:/foo/child"),
        record(14, "H:/foo/child/c2.wav", "h:/foo/child"),
        record(15, "H:/foo/child/c3.wav", "h:/foo/child"),
    };
    const FolderInfo prefixSiblingTree = BuildPlaylistFolderTreeFromFolderCounts(prefixSiblingCounts, 6);
    const FolderInfo prefixSiblingRecordTree = BuildPlaylistFolderTreeFromRecords(prefixSiblingRecords);
    check(sameTree(prefixSiblingTree, prefixSiblingRecordTree),
          "folder-count tree keeps one h:/foo node when a sibling name shares its prefix");
    const FolderInfo* prefixFoo = descend(prefixSiblingTree, {"h:", "foo"});
    check(prefixFoo != nullptr && prefixFoo->fileCount == 1 && prefixFoo->subfolders.size() == 1 &&
              childNamed(*prefixFoo, "child") != nullptr,
          "prefix-shared sibling keeps direct count and child folders under one node");


    const FolderInfo* countFx = descend(countTree, fxNodes);
    const FolderInfo* countFire = countFx ? childNamed(*countFx, fireName) : nullptr;
    check(countFire != nullptr && countFire->fileCount == 2 && countFire->displayName == "Fire",
          "folder-count tree keeps per-folder counts and display casing");
    check(fire && fire->path == fireKey,
          "record-built node preserves the canonical path used for selection");
    check(countFire && countFire->path == fireKey,
          "folder-count node preserves the canonical path used for selection");
    check(countFx && FilterPlaylistRecordsByFolder(records, true, countFx->path).size() == 3,
          "selecting a folder-count parent node filters to its descendant files");

    {
        std::vector<AudioRecord> manyRecords;
        std::vector<PlaylistFolderCount> manyCounts;
        manyRecords.reserve(20000);
        manyCounts.reserve(200);
        for (int folder = 0; folder < 200; ++folder) {
            char folderPath[128];
            char displayPath[128];
            std::snprintf(folderPath, sizeof(folderPath), "h:/library/bank%03d", folder);
            std::snprintf(displayPath, sizeof(displayPath), "H:/Library/Bank%03d", folder);
            for (int file = 0; file < 100; ++file) {
                char filePath[256];
                std::snprintf(filePath, sizeof(filePath), "%s/Clip_%03d.wav", displayPath, file);
                manyRecords.push_back(record(1000 + folder * 100 + file, filePath, folderPath));
            }
            manyCounts.push_back({folderPath, displayPath, 100});
        }

        const auto recordsStart = std::chrono::steady_clock::now();
        const FolderInfo recordsTree = BuildPlaylistFolderTreeFromRecords(manyRecords);
        const auto recordsEnd = std::chrono::steady_clock::now();
        const auto countsStart = std::chrono::steady_clock::now();
        const FolderInfo countsTree =
            BuildPlaylistFolderTreeFromFolderCounts(manyCounts, static_cast<int64_t>(manyRecords.size()));
        const auto countsEnd = std::chrono::steady_clock::now();
        const auto recordsMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(recordsEnd - recordsStart).count();
        const auto countsMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(countsEnd - countsStart).count();
        std::printf("INFO: tree build 20000 files: records=%lldms folder-counts=%lldms\n",
                    (long long)recordsMs, (long long)countsMs);
        check(sameTree(recordsTree, countsTree),
              "folder-count tree stays identical for a 20000-file playlist");
        check(countsMs <= recordsMs,
              "folder-count tree build is not slower than the record-based build");
    }

    auto fxFiltered = FilterPlaylistRecordsByFolder(records, true, fixtureRoot + "Sound effect/FX");
    check(fxFiltered.size() == 3, "playlist sidebar folder filter includes descendants");
    auto fireFiltered = FilterPlaylistRecordsByFolder(records, true, fixtureRoot + "Sound effect/FX/Fire");
    check(fireFiltered.size() == 2, "playlist sidebar folder filter matches selected leaf folder");
    auto inactiveFiltered = FilterPlaylistRecordsByFolder(records, false, fixtureRoot + "Sound effect/FX/Fire");
    check(inactiveFiltered.size() == records.size(), "inactive playlist folder filter keeps all playlist files");

#ifdef _WIN32
    const std::vector<AudioRecord> longPrefixFolderOnly = {
        record(5, "", "\\\\?\\H:\\Sound effect\\Pseudo"),
    };
    const FolderInfo longPrefixTree = BuildPlaylistFolderTreeFromRecords(longPrefixFolderOnly);
    const FolderInfo* longPrefixDrive = childNamed(longPrefixTree, "h:");
    const FolderInfo* longPrefixSound = longPrefixDrive
        ? childNamed(*longPrefixDrive, "sound effect") : nullptr;
    const FolderInfo* longPrefixPseudo = longPrefixSound
        ? childNamed(*longPrefixSound, "pseudo") : nullptr;
    check(longPrefixPseudo != nullptr && longPrefixPseudo->displayName == "Pseudo",
          "folder-only long-path records do not expose the \\\\?\\ prefix in tree labels");
#else
    const FolderInfo folderOnlyTree = BuildPlaylistFolderTreeFromRecords({
        record(5, "", "/Volumes/QA 素材/Pseudo"),
    });
    const FolderInfo* folderOnly = descend(folderOnlyTree, {"Volumes", "QA 素材", "Pseudo"});
    check(folderOnly && folderOnly->path == "/Volumes/QA 素材/Pseudo",
          "folder-only nodes preserve absolute Unicode paths");
#endif

    // Evidence class: conversion stub in tests/playlist_folder_tree_path_conversion_stub.cpp.
    // Not the product Utils.cpp converter.
    const std::string unicodeUtf8 = "D:/é³æåº/å°é¢å¢/æå»_01.wav";
    const fs::path unicodePath = Utf8ToPath(unicodeUtf8);
    const std::string unicodeBack = PathToUtf8(unicodePath);
    check(unicodeBack.find("é³æåº") != std::string::npos &&
          unicodeBack.find("å°é¢å¢") != std::string::npos &&
          unicodeBack.find("æå»_01.wav") != std::string::npos,
          "path conversion stub round-trips Unicode path segments (stub evidence, not product converter)");
    const std::string asciiUtf8 = "H:/Sound effect/FX/Fire/Scrape_01.wav";
    check(PathToUtf8(Utf8ToPath(asciiUtf8)).find("Scrape_01.wav") != std::string::npos,
          "path conversion stub round-trips ASCII path filename (stub evidence, not product converter)");


    check(!ShouldRenderPlaylistFolderTreeForRow(7, 7, -1, false),
          "playlist folder tree never expands from the playlist row itself");
    check(!ShouldRenderPlaylistFolderTreeForRow(7, -1, 7, true),
          "playlist folder tree stays hidden in the active playlist view");
    check(!ShouldRenderPlaylistFolderTreeForRow(7, -1, 7, false),
          "stale selected playlist id alone does not expand while another view is active");
    check(ShouldUsePlaylistScopedFolderTree(7, true),
          "left folder tree switches to playlist scope in playlist view");
    check(!ShouldUsePlaylistScopedFolderTree(7, false),
          "folder tree module keeps database scope outside playlist view");
    check(ResolvePlaylistScopedFolderTreePlaylistId(-1, 7, -1, true, true) == 7,
          "left folder tree can recover playlist id from the active tab");
    check(ResolvePlaylistScopedFolderTreePlaylistId(9, 7, -1, true, true) == 9,
          "live playlist id wins for the left folder tree");
    check(ResolvePlaylistScopedFolderTreePlaylistId(9, -1, 9, false, false) == 9,
          "left folder tree keeps playlist scope from the explicit expanded playlist id");
    check(ResolvePlaylistScopedFolderTreePlaylistId(-1, 7, -1, false, false) == -1,
          "tab playlist id is ignored when the active tab is not playlist view");

    const auto sourceRoot = std::filesystem::path(__FILE__).parent_path().parent_path();
    const std::string mainSource = readTextFile(sourceRoot / "src" / "main.cpp");
    // Playlist loading and the quick drag live in PlaylistActions.cpp, split out of main.cpp.
    const std::string playlistActions = readTextFile(sourceRoot / "src" / "PlaylistActions.cpp");
    const std::string quickBarSource = readTextFile(sourceRoot / "src" / "PlaylistQuickBar.cpp");
    check(!mainSource.empty(), "main.cpp source is readable for playlist sidebar interaction contract");
    check(!playlistActions.empty(), "PlaylistActions.cpp source is readable for playlist sidebar interaction contract");
    check(!quickBarSource.empty(), "PlaylistQuickBar.cpp source is readable for playlist sidebar interaction contract");
    check((mainSource + playlistActions).find("bool preserveExpandedPlaylistFolder = false") == std::string::npos,
          "playlist reload helper no longer exposes an auto-collapse option");
    check((mainSource + playlistActions).find("if (!preserveExpandedPlaylistFolder)") == std::string::npos,
          "playlist reload never collapses the sidebar folder");
    check((mainSource + playlistActions).find("LoadPlaylistFiltered(state, playlistId, resetFolderFilter);\n    state.expandedPlaylistFolderTreePlaylistId = expandedFolderId;") == std::string::npos,
          "playlist navigation does not collapse by writing the default -1 expanded id");
    check(playlistActions.find("if (expandedFolderId > 0) {") != std::string::npos &&
          playlistActions.find("state.expandedPlaylistFolderTreePlaylistId = expandedFolderId;") != std::string::npos,
          "playlist navigation can still explicitly open the relevant parent folder");
    const std::string clearNeedle = "state.expandedPlaylistFolderTreePlaylistId = -1;";
    check(countOccurrences(mainSource + playlistActions, clearNeedle) == 1,
          "main.cpp clears playlist folder expansion at exactly one site");
    const std::string mainClearSlice = sliceAround(mainSource, clearNeedle, 500, 220);
    check(mainClearSlice.find("if (triClicked)") != std::string::npos &&
          mainClearSlice.find("if (state.expandedPlaylistFolderTreePlaylistId == pl.id)") != std::string::npos,
          "main.cpp expansion clear is in the triClicked already-expanded branch");
    check(countOccurrences(quickBarSource, clearNeedle) == 1,
          "PlaylistQuickBar.cpp clears playlist folder expansion at exactly one site");
    const std::string quickBarClearSlice = sliceAround(quickBarSource, clearNeedle, 900, 260);
    check(quickBarClearSlice.find("PLQ_Del2ndConfirmBtn") != std::string::npos &&
          quickBarClearSlice.find("if (state.selectedPlaylistId == fid)") != std::string::npos,
          "QuickBar expansion clear is on delete second-confirm when the deleted list is current");
    check(mainSource.find("LoadPlaylistFiltered(state, pl.id, false);") != std::string::npos,
          "drag-drop add refresh keeps the expanded playlist folder");
    const std::string bulkNeedle = "LoadPlaylistFiltered(state, state.pendingBulkAddTargetId, false);";
    check(countOccurrences(quickBarSource, bulkNeedle) == 1,
          "QuickBar has exactly one bulk-add refresh that keeps the expanded playlist folder");
    const std::string bulkSlice = sliceAround(quickBarSource, bulkNeedle, 900, 220);
    check(bulkSlice.find("PLQ_BulkConfirmBtn") != std::string::npos &&
          bulkSlice.find("state.viewMode == ViewMode::Playlist") != std::string::npos &&
          bulkSlice.find("state.selectedPlaylistId == state.pendingBulkAddTargetId") != std::string::npos,
          "QuickBar bulk-add refresh runs after confirm when the target is the current Playlist");
    const auto playlistContextAdapterPath =
        std::filesystem::path(__FILE__).parent_path().parent_path() /
        "src" / "AsyncSearchPlaylistContextStateAdapter.cpp";
    std::ifstream playlistContextAdapterInput(playlistContextAdapterPath);
    std::ostringstream playlistContextAdapterBuffer;
    playlistContextAdapterBuffer << playlistContextAdapterInput.rdbuf();
    const std::string playlistContextAdapterSource =
        playlistContextAdapterBuffer.str();
    const auto applicationAdapterPath =
        std::filesystem::path(__FILE__).parent_path().parent_path() /
        "src" / "AsyncSearchResultApplicationAdapter.cpp";
    std::ifstream applicationAdapterInput(applicationAdapterPath);
    std::ostringstream applicationAdapterBuffer;
    applicationAdapterBuffer << applicationAdapterInput.rdbuf();
    const std::string applicationAdapterSource =
        applicationAdapterBuffer.str();
    check(playlistContextAdapterSource.find("HandleAsyncSearchPlaylistContext(") != std::string::npos &&
          playlistContextAdapterSource.find("void applyPlaylistContext(") != std::string::npos &&
          applicationAdapterSource.find("playlistContextAdapter.apply();") != std::string::npos,
          "async playlist results restore playlist quick-bar view context before apply");
    check(mainSource.find("static bool IsPlaylistSystemView(ViewMode mode)") != std::string::npos &&
          mainSource.find("return mode == ViewMode::Playlist || mode == ViewMode::PlaylistLibrary;") != std::string::npos,
          "playlist library and concrete playlist views share one playlist-system predicate");
    check(mainSource.find("navItems[i].mode == ViewMode::PlaylistLibrary && IsPlaylistSystemView(state.viewMode)") != std::string::npos,
          "top navigation highlights Playlists for both sidebar and quick-bar playlist selection");
    check(mainSource.find("ImGui::MenuItem(L(View_Playlists), nullptr, IsPlaylistSystemView(state.viewMode))") != std::string::npos &&
          mainSource.find("ImGui::Selectable((std::string(\"  \") + L(View_Playlists)).c_str(), IsPlaylistSystemView(state.viewMode))") != std::string::npos,
          "menu and sidebar navigation mark the playlist system active in concrete playlist view");
    check(countOccurrences(mainSource, "KeepPlaylistSearchScopeOrEnterDatabase(state);") >= 2,
          "global search commit and realtime search keep playlist scope instead of jumping to database");
    check(mainSource.find("else if (state.viewMode == ViewMode::Database || IsPlaylistSystemView(state.viewMode))") != std::string::npos,
          "clearing realtime search refreshes the selected playlist rather than leaving stale results");
    check(countOccurrences(mainSource, "else if (IsPlaylistSystemView(state.viewMode))") >= 2,
          "refresh shortcuts include concrete playlist views, not only the playlist library");
    const std::string treeNode = readTextFile(sourceRoot / "src" / "FolderTreeNode.h") +
        readTextFile(sourceRoot / "src" / "FolderTreeNode.cpp");
    check(treeNode.find("enum class FolderTreeSelectionMode") != std::string::npos,
          "folder tree renderer exposes one explicit database-vs-playlist activation mode");
    check((mainSource + treeNode).find("static void RenderPlaylistFolderTreeNode(") == std::string::npos,
          "playlist folder tree no longer diverges behind a dedicated renderer");
    const std::string sidebarRenderer = sliceAround(
        mainSource, "RenderFolderTreeNode(state, folder, folderSearch,", 0, 480);
    check(sidebarRenderer.find("playlistScopedFolderTree ? FolderTreeSelectionMode::PlaylistFilter") != std::string::npos,
          "playlist-scoped folder tree reuses the database folder tree renderer");
    check(sidebarRenderer.find(": FolderTreeSelectionMode::DatabaseFilter,") != std::string::npos,
          "database folder tree keeps using the same canonical folder renderer");

    const std::string asyncWorkerHeader = readTextFile(sourceRoot / "src" / "AsyncWorker.h");
    check(asyncWorkerHeader.find("int viewMode = 0;") != std::string::npos &&
          asyncWorkerHeader.find("int64_t playlistId = -1;") != std::string::npos &&
          asyncWorkerHeader.find("bool playlistAggregatedView = false;") != std::string::npos &&
          asyncWorkerHeader.find("bool folderFilterActive = false;") != std::string::npos &&
          asyncWorkerHeader.find("std::string selectedFolderPath;") != std::string::npos,
          "async search results carry playlist quick-bar context fields");

    const std::string asyncWorkerSource = readTextFile(sourceRoot / "src" / "AsyncWorker.cpp");
    check(asyncWorkerSource.find("result.viewMode = req.viewMode;") != std::string::npos &&
          asyncWorkerSource.find("result.playlistId = req.playlistId;") != std::string::npos &&
          asyncWorkerSource.find("result.playlistAggregatedView = req.playlistAggregatedView;") != std::string::npos &&
          asyncWorkerSource.find("result.folderFilterActive = req.folderFilterActive;") != std::string::npos &&
          asyncWorkerSource.find("result.selectedFolderPath = req.selectedFolderPath;") != std::string::npos,
          "async refresh result copies playlist quick-bar context from the request");
    check(asyncWorkerSource.find("followup.viewMode = req.viewMode;") != std::string::npos &&
          asyncWorkerSource.find("followup.playlistId = req.playlistId;") != std::string::npos &&
          asyncWorkerSource.find("followup.playlistAggregatedView = req.playlistAggregatedView;") != std::string::npos &&
          asyncWorkerSource.find("followup.folderFilterActive = req.folderFilterActive;") != std::string::npos &&
          asyncWorkerSource.find("followup.selectedFolderPath = req.selectedFolderPath;") != std::string::npos,
          "count follow-up preserves playlist quick-bar context for the same request");

    std::printf("\n=== Playlist Folder Tree: %d failure(s) ===\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
