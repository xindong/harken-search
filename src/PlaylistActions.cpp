// 播放列表的操作：打开列表、拖入文件/文件夹/封面、快捷栏的排序和显隐、复制和改名、按文件夹筛选。
// 函数体从 main.cpp 原样搬来；入口说明见 PlaylistActions.h。

#include "PlaylistActions.h"

#include "AppState.h"
#include "BrowserNavigation.h"
#include "BuildConfig.h"
#include "CoverModule.h"
#include "CoverWallRefreshStateAdapter.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "FolderAutoplayWait.h"
#include "PathUtils.h"
#include "PlaylistCollectionIndex.h"
#include "PlaylistFolderTree.h"
#include "PlaylistQuickBar.h"
#include "PlaylistQuickBarMotion.h"
#include "WindowsMain.h"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

void ClearPlaylistQuickDrag() {
    g_playlistQuickDrag.armed = false;
    g_playlistQuickDrag.active = false;
    g_playlistQuickDrag.fileIds.clear();
    g_playlistQuickDrag.label.clear();
}

#if AURA_BUILD_DIAGNOSTICS
namespace {
// Playlist open probe: request -> result applied -> first frame.
// Kept in the diagnostics build only so release builds pay nothing.
struct PlaylistOpenProbe {
    bool active = false;
    bool library = false;
    int64_t requestedMs = 0;
    int64_t appliedMs = 0;
};

PlaylistOpenProbe g_playlistOpenProbe;

int64_t PlaylistProbeNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

} // namespace

void BeginPlaylistOpenDiagnostics(bool library) {
    auto& probe = g_playlistOpenProbe;
    probe.active = true;
    probe.library = library;
    probe.requestedMs = PlaylistProbeNowMs();
    probe.appliedMs = 0;
    DiagnosticsLogger::instance().logPerformance(
        "Playlist", library ? "OpenLibraryRequest" : "OpenPlaylistRequest", 0.0);
}

void MarkPlaylistOpenApplied() {
    auto& probe = g_playlistOpenProbe;
    if (!probe.active || probe.appliedMs != 0) return;
    probe.appliedMs = PlaylistProbeNowMs();
    DiagnosticsLogger::instance().logPerformance(
        "Playlist", probe.library ? "OpenLibraryApply" : "OpenPlaylistApply",
        static_cast<double>(probe.appliedMs - probe.requestedMs));
}

void MarkPlaylistOpenFrame() {
    auto& probe = g_playlistOpenProbe;
    if (!probe.active) return;
    const auto now = PlaylistProbeNowMs();
    if (probe.appliedMs == 0) {
        // A cancelled or superseded request never reaches apply; record the
        // abandoned wait once instead of keeping the probe open forever.
        if (now - probe.requestedMs < 10000) return;
        DiagnosticsLogger::instance().logPerformance(
            "Playlist", probe.library ? "OpenLibraryAbandoned" : "OpenPlaylistAbandoned",
            static_cast<double>(now - probe.requestedMs));
        probe.active = false;
        return;
    }
    DiagnosticsLogger::instance().logPerformance(
        "Playlist", probe.library ? "OpenLibraryFirstFrame" : "OpenPlaylistFirstFrame",
        static_cast<double>(now - probe.appliedMs));
    DiagnosticsLogger::instance().logPerformance(
        "Playlist", probe.library ? "OpenLibraryTotal" : "OpenPlaylistTotal",
        static_cast<double>(now - probe.requestedMs));
    probe.active = false;
}
#endif

// Clear the database cover selection when navigating into playlist views.
static void ClearSpecificCoverKeyFilter(AppState& state) {
    if (!state.coverFilterActive) return;
    state.coverFilterActive = false;
    state.coverFilterPath.clear();
    state.coverFilterMatchSig = 0;
    state.coverFilterMatchPaths.clear();
    state.coverWall.pinnedCoverFilterItem = CoverModule::CoverItem{};
}

static void ResetPlaylistCoverWallScope(AppState& state) {
    state.currentCoverFacets.clear();
    state.currentPathFacets.clear();
    state.bumpFacetsGen();

    auto& cw = state.coverWall;
    cw.items.clear();
    cw.pendingFacetItems.clear();
    cw.filteredItems.clear();
    cw.fallbackItems.clear();
    cw.displaySnapshot.clear();
    cw.lastDisplaySnapshotCursor = 0;
    cw.lastFacetGenSnapshot = 0;
    cw.lastPreviewSearchGen = 0;
    cw.lastPreviewFacetGen = 0;
    cw.pendingFacetCursor = 0;
    cw.fallbackResultsGen = 0;
    cw.fallbackFacetsGen = 0;
    cw.filteredLastSelSize = 0;
    cw.filteredLastId0 = 0;
    aura::cover_wall::RequestDisplayRefresh(state);
}

void LoadPlaylistLibraryFiltered(AppState& state) {
    ClearSpecificCoverKeyFilter(state);
    ResetPlaylistCoverWallScope(state);
    state.folderFilterActive = false;
    state.selectedFolderPath.clear();
    state.selectedPlaylistId = -1;
    state.playlistAggregatedView = false;
    state.viewMode = ViewMode::PlaylistLibrary;
    DIAG_ACTION("Playlist", "ActivateLibraryView");
    BeginPlaylistOpenDiagnostics(true);
    RefreshSearchResults(state, true);
    state.syncToTab();
}

#if AURA_BUILD_DIAGNOSTICS
void LoadPlaylistLibraryFilteredForQa(AppState& state) {
    LoadPlaylistLibraryFiltered(state);
}
#endif

void LoadPlaylistFiltered(AppState& state,
                                 int64_t playlistId,
                                 bool resetFolderFilter) {
    // Playlist view should not inherit a cover-key click filter from the database view,
    // otherwise client-side fallback filtering can hide valid playlist items.
    ClearSpecificCoverKeyFilter(state);
    ResetPlaylistCoverWallScope(state);
    if (resetFolderFilter) {
        state.folderFilterActive = false;
        state.selectedFolderPath.clear();
    }
    state.selectedPlaylistId = playlistId;
    state.viewMode = ViewMode::Playlist;
    BeginPlaylistOpenDiagnostics(false);
    RefreshSearchResults(state, true);
}

void ActivatePlaylistView(AppState& state,
                                 int64_t playlistId,
                                 bool aggregatedView,
                                 bool resetFolderFilter,
                                 int64_t expandedFolderId) {
    DIAG_ACTION_FMT(
        "Playlist",
        "ActivateView playlist=%lld aggregated=%d resetFolder=%d expandedFolder=%lld prevPlaylist=%lld prevFolderFilter=%d prevFolder=%s",
        (long long)playlistId,
        aggregatedView ? 1 : 0,
        resetFolderFilter ? 1 : 0,
        (long long)expandedFolderId,
        (long long)state.selectedPlaylistId,
        state.folderFilterActive ? 1 : 0,
        state.selectedFolderPath.empty() ? "<none>" : state.selectedFolderPath.c_str());
    state.selectedPlaylistId = playlistId;
    state.playlistAggregatedView = aggregatedView;
    state.viewMode = ViewMode::Playlist;
    state.syncToTab();
    LoadPlaylistFiltered(state, playlistId, resetFolderFilter);
    if (expandedFolderId > 0) {
        state.expandedPlaylistFolderTreePlaylistId = expandedFolderId;
    }
    if (aggregatedView) {
        // Folder-type playlist: a click on the "folder" playlist shows the union
        // of its sub-playlists; audition the first row of that union in display
        // order, gated by the same independent setting.
        if (state.settings.autoplayFolderOnClick) {
            RequestFolderAutoplay(state, aura::folder_autoplay::View::Playlist,
                                  "playlist:" + std::to_string(playlistId));
        } else {
            state.folderAutoplayPending.Clear();
        }
    } else {
        // A regular playlist switch supersedes any pending folder audition.
        state.folderAutoplayPending.Clear();
    }
    state.syncToTab();
}

void ArmPlaylistQuickDragForRecord(const AppState& state, int rowIndex, const AudioRecord& record) {
    if (record.id <= 0) return;

    g_playlistQuickDrag.armed = true;
    g_playlistQuickDrag.active = false;
    g_playlistQuickDrag.startMousePos = ImGui::GetMousePos();
    g_playlistQuickDrag.fileIds.clear();

    if (state.selectedIndicesSet.size() > 1 && state.selectedIndicesSet.count(rowIndex) > 0) {
        for (int idx : state.selectedIndicesSet) {
            if (idx >= 0 && idx < (int)state.searchResults.size() && state.searchResults[idx].id > 0) {
                g_playlistQuickDrag.fileIds.push_back(state.searchResults[idx].id);
            }
        }
    } else {
        g_playlistQuickDrag.fileIds.push_back(record.id);
    }

    g_playlistQuickDrag.label = record.fileName.empty() ? record.filePath : record.fileName;
    if (g_playlistQuickDrag.fileIds.size() > 1) {
        g_playlistQuickDrag.label = std::to_string(g_playlistQuickDrag.fileIds.size()) + " files";
    }
}

void AddPlaylistQuickDragToPlaylist(AppState& state, int64_t playlistId) {
    if (playlistId <= 0 || g_playlistQuickDrag.fileIds.empty()) return;

    const auto bulk = state.database.addManyToPlaylist(playlistId, g_playlistQuickDrag.fileIds);
    const int addedCount = bulk.addedFiles;

    if (addedCount > 0) {
        for (auto& pl : state.playlists) {
            if (pl.id != playlistId) continue;
            pl.fileCount += addedCount;
            int64_t parentId = pl.parent_id;
            while (parentId > 0) {
                auto parentIt = std::find_if(
                    state.playlists.begin(),
                    state.playlists.end(),
                    [&](const Playlist& candidate) { return candidate.id == parentId; });
                if (parentIt == state.playlists.end()) break;
                parentIt->fileCount += addedCount;
                parentId = parentIt->parent_id;
            }
            break;
        }
    }
    DIAG_ACTION_FMT("Playlist", "QuickBar right-drag added=%d target=%lld", addedCount, (long long)playlistId);
}

void RefreshPlaylistTargetAfterDrop(AppState& state, int64_t playlistId, int addedCount) {
    if (playlistId <= 0 || addedCount <= 0) return;

    for (auto& pl : state.playlists) {
        if (pl.id != playlistId) continue;
        pl.fileCount += addedCount;
        int64_t parentId = pl.parent_id;
        while (parentId > 0) {
            auto parentIt = std::find_if(
                state.playlists.begin(),
                state.playlists.end(),
                [&](const Playlist& candidate) { return candidate.id == parentId; });
            if (parentIt == state.playlists.end()) break;
            parentIt->fileCount += addedCount;
            parentId = parentIt->parent_id;
        }
        break;
    }
}

bool AddFileIdsToPlaylist(AppState& state,
                                 int64_t playlistId,
                                 const int64_t* ids,
                                 int count,
                                 const char* diagLabel) {
    if (playlistId <= 0 || ids == nullptr || count <= 0) return false;

    std::vector<int64_t> fileIds;
    fileIds.reserve((size_t)count);
    for (int n = 0; n < count; ++n) {
        if (ids[n] > 0) fileIds.push_back(ids[n]);
    }
    const auto bulk = state.database.addManyToPlaylist(playlistId, fileIds);
    const int addedCount = bulk.addedFiles;

    if (addedCount <= 0) return false;

    DIAG_ACTION_FMT("Playlist",
                    "Added %d files via %s target=%lld",
                    addedCount,
                    diagLabel ? diagLabel : "drag",
                    (long long)playlistId);
    RefreshPlaylistTargetAfterDrop(state, playlistId, addedCount);
    return true;
}

bool AddFolderPathToPlaylist(AppState& state,
                                    int64_t playlistId,
                                    const char* folderPath,
                                    const char* diagLabel) {
    if (playlistId <= 0 || folderPath == nullptr || folderPath[0] == '\0') return false;

    const auto bulk = state.database.addFolderToPlaylist(playlistId, folderPath);
    const int addedCount = bulk.addedFiles;

    if (!bulk.error.empty()) {
        DIAG_ACTION_FMT("Playlist", "Folder drop failed via %s target=%lld error=%s",
                        diagLabel ? diagLabel : "drag", (long long)playlistId, bulk.error.c_str());
        return false;
    }
    if (addedCount <= 0) return false;

    DIAG_ACTION_FMT("Playlist",
                    "Added folder %s via %s target=%lld added=%d",
                    folderPath,
                    diagLabel ? diagLabel : "drag",
                    (long long)playlistId,
                    addedCount);
    RefreshPlaylistTargetAfterDrop(state, playlistId, addedCount);
    return true;
}

bool AddCoverTileMembershipToPlaylist(AppState& state,
                                             int64_t playlistId,
                                             const std::string& playlistName,
                                             const std::string& tileIdentityKey,
                                             const char* diagLabel) {
    if (playlistId <= 0 || tileIdentityKey.empty()) return false;

    auto fileIds = state.database.getFileIdsForCoverTileMembership(tileIdentityKey);
    if (fileIds.empty()) return false;

    if ((int)fileIds.size() > 500) {
        state.pendingBulkAddPrompt = true;
        state.pendingBulkAddTargetId = playlistId;
        state.pendingBulkAddTargetName = playlistName;
        state.pendingBulkAddFileIds = std::move(fileIds);
        DIAG_ACTION_FMT("Playlist",
                        "Queued bulk cover drag via %s target=%lld count=%d",
                        diagLabel ? diagLabel : "drag",
                        (long long)playlistId,
                        (int)state.pendingBulkAddFileIds.size());
        return true;
    }

    return AddFileIdsToPlaylist(state,
                                playlistId,
                                fileIds.data(),
                                (int)fileIds.size(),
                                diagLabel);
}

static double g_playlistContextPopupSuppressUntil = 0.0;

bool IsPlaylistContentDragActive() {
    if (g_playlistQuickDrag.armed || g_playlistQuickDrag.active) {
        return true;
    }

    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
    if (!payload) return false;

    return payload->IsDataType("AUDIO_FILES") ||
           payload->IsDataType("FOLDER_PATH") ||
           payload->IsDataType("ARTWORK_WALL_ITEM");
}

static void ExtendPlaylistContextPopupSuppression(double seconds = 0.25) {
    g_playlistContextPopupSuppressUntil =
        std::max(g_playlistContextPopupSuppressUntil, ImGui::GetTime() + seconds);
}

bool ShouldSuppressPlaylistContextPopup() {
    if (IsPlaylistContentDragActive()) {
        ExtendPlaylistContextPopupSuppression();
        return true;
    }

    return ImGui::GetTime() < g_playlistContextPopupSuppressUntil;
}

void ApplyPlaylistQuickBarOrder(AppState& state) {
    if (state.playlists.empty() || state.settings.playlistQuickBarOrder.empty()) return;

    const uint64_t signature = aura::playlist::PlaylistQuickBarOrderSignature(
        state.playlists, state.settings.playlistQuickBarOrder);
    if (signature == state.playlistQuickBarAppliedOrderSignature) return;

    std::unordered_map<int64_t, size_t> indexById;
    indexById.reserve(state.playlists.size());
    for (size_t i = 0; i < state.playlists.size(); ++i) {
        indexById[state.playlists[i].id] = i;
    }

    std::vector<Playlist> ordered;
    ordered.reserve(state.playlists.size());
    std::unordered_set<int64_t> usedIds;
    usedIds.reserve(state.playlists.size());

    for (int64_t id : state.settings.playlistQuickBarOrder) {
        auto it = indexById.find(id);
        if (it == indexById.end() || !usedIds.insert(id).second) continue;
        ordered.push_back(state.playlists[it->second]);
    }
    for (const Playlist& playlist : state.playlists) {
        if (usedIds.insert(playlist.id).second) ordered.push_back(playlist);
    }

    if (ordered.size() == state.playlists.size()) {
        state.playlists = std::move(ordered);
        // Cache the signature of the order we just applied, otherwise the next
        // frame sees a different signature and rebuilds the whole list again.
        state.playlistQuickBarAppliedOrderSignature =
            aura::playlist::PlaylistQuickBarOrderSignature(
                state.playlists, state.settings.playlistQuickBarOrder);
    }
}

void PersistPlaylistQuickBarOrderFromCurrent(AppState& state) {
    state.settings.playlistQuickBarOrder.clear();
    state.settings.playlistQuickBarOrder.reserve(state.playlists.size());
    for (const Playlist& pl : state.playlists) {
        if (pl.id > 0) state.settings.playlistQuickBarOrder.push_back(pl.id);
    }
}

void DrawPlaylistQuickDragPreview() {
    if (!g_playlistQuickDrag.active) return;

    ImDrawList* fg = ImGui::GetForegroundDrawList();
    const ImVec2 mouse = ImGui::GetMousePos();
    const char* label = g_playlistQuickDrag.label.empty() ? "Add to playlist" : g_playlistQuickDrag.label.c_str();
    const ImVec2 textSize = ImGui::CalcTextSize(label);
    const ImVec2 p0(mouse.x + 14.0f, mouse.y + 14.0f);
    const ImVec2 p1(p0.x + textSize.x + 26.0f, p0.y + 26.0f);
    fg->AddRectFilled(p0, p1, IM_COL32(20, 30, 42, 230), 6.0f);
    fg->AddRect(p0, p1, IM_COL32(120, 170, 230, 180), 6.0f, 0, 1.0f);
    fg->AddText(ImVec2(p0.x + 10.0f, p0.y + 5.0f), IM_COL32(220, 235, 255, 245), label);
}

void DrawPlaylistDropTargetHighlight(ImDrawList* dl,
                                            const ImVec2& p0,
                                            const ImVec2& p1,
                                            const ImVec4& accent,
                                            float rounding,
                                            bool expandCue) {
    if (!dl) return;

    const float pulse = 0.5f + 0.5f * std::sin((float)ImGui::GetTime() * 8.5f);
    auto accentWithAlpha = [&](float alpha) -> ImU32 {
        ImVec4 c = accent;
        c.w = std::clamp(alpha, 0.0f, 1.0f);
        return ImGui::GetColorU32(c);
    };

    dl->AddRectFilled(ImVec2(p0.x - 1.0f, p0.y - 1.0f),
                      ImVec2(p1.x + 1.0f, p1.y + 1.0f),
                      accentWithAlpha(0.07f + pulse * 0.04f),
                      rounding + 1.0f);
    dl->AddRect(ImVec2(p0.x - 1.0f, p0.y - 1.0f),
                ImVec2(p1.x + 1.0f, p1.y + 1.0f),
                accentWithAlpha(0.34f + pulse * 0.16f),
                rounding + 1.0f,
                0,
                2.0f);
    dl->AddRect(ImVec2(p0.x + 2.0f, p0.y + 2.0f),
                ImVec2(p1.x - 2.0f, p1.y - 2.0f),
                accentWithAlpha(0.18f + pulse * 0.10f),
                std::max(0.0f, rounding - 1.0f),
                0,
                1.4f);

    if (!expandCue) return;

    dl->AddRectFilled(ImVec2(p0.x + 3.0f, p0.y + 3.0f),
                      ImVec2(p0.x + 7.0f, p1.y - 3.0f),
                      accentWithAlpha(0.22f + pulse * 0.10f),
                      2.0f);

    const float midX = p1.x - 14.0f;
    const float midY = (p0.y + p1.y) * 0.5f;
    dl->AddLine(ImVec2(midX - 4.0f, midY - 5.0f),
                ImVec2(midX, midY - 1.0f),
                accentWithAlpha(0.60f + pulse * 0.18f),
                1.9f);
    dl->AddLine(ImVec2(midX, midY - 1.0f),
                ImVec2(midX + 4.0f, midY - 5.0f),
                accentWithAlpha(0.60f + pulse * 0.18f),
                1.9f);
    dl->AddLine(ImVec2(midX - 4.0f, midY + 1.0f),
                ImVec2(midX, midY + 5.0f),
                accentWithAlpha(0.60f + pulse * 0.18f),
                1.9f);
    dl->AddLine(ImVec2(midX, midY + 5.0f),
                ImVec2(midX + 4.0f, midY + 1.0f),
                accentWithAlpha(0.60f + pulse * 0.18f),
                1.9f);
}

void DrawPlaylistQuickBarEyeIcon(
    ImDrawList* dl,
    ImVec2 center,
    bool visible,
    ImU32 strokeCol,
    ImU32 accentCol) {
    if (!dl) return;
    dl->AddCircle(center, 6.2f, strokeCol, 20, visible ? 1.45f : 1.25f);
    if (visible) {
        dl->AddCircle(center, 4.0f, accentCol, 18, 0.75f);
        dl->AddCircleFilled(center, 2.35f, accentCol, 14);
        dl->AddCircleFilled(ImVec2(center.x + 4.9f, center.y - 4.7f), 1.05f, accentCol, 8);
    } else {
        dl->AddLine(ImVec2(center.x - 6.0f, center.y + 6.0f),
                    ImVec2(center.x + 6.0f, center.y - 6.0f),
                    strokeCol,
                    1.45f);
    }
}

void SetPlaylistQuickBarVisible(AppState& state, bool visible) {
    state.settings.showPlaylistQuickBar = visible;
    if (!visible) {
        ClearPlaylistQuickDrag();
        g_playlistQuickBarReorderAnim.draggedPlaylistId = 0;
        g_playlistQuickBarReorderAnim.dragGrabOffsetX = 0.0f;
        g_playlistQuickBarReorderAnim.orderDirty = false;
    }
    SaveAppSettings(state);
}

bool IsPlaylistShownInQuickBar(const AppState& state, int64_t playlistId) {
    return PlaylistQuickBarIsPlaylistVisible(state.settings.playlistQuickBarHiddenIds, playlistId);
}

bool SetPlaylistShownInQuickBar(AppState& state, int64_t playlistId, bool visible) {
    if (!PlaylistQuickBarSetPlaylistVisible(state.settings.playlistQuickBarHiddenIds, playlistId, visible)) {
        return false;
    }
    if (!visible && g_playlistQuickBarReorderAnim.draggedPlaylistId == playlistId) {
        g_playlistQuickBarReorderAnim.draggedPlaylistId = 0;
        g_playlistQuickBarReorderAnim.dragGrabOffsetX = 0.0f;
        g_playlistQuickBarReorderAnim.orderDirty = false;
    }
    SaveAppSettings(state);
    DIAG_ACTION_FMT(
        "Playlist",
        "QuickBar playlist visibility id=%lld visible=%d",
        (long long)playlistId,
        visible ? 1 : 0);
    return true;
}

static std::string BuildCopiedPlaylistName(const std::vector<Playlist>& playlists, const std::string& sourceName) {
    const std::string baseName = sourceName.empty() ? std::string("Playlist") : sourceName;
    auto exists = [&](const std::string& candidate) {
        return std::any_of(playlists.begin(), playlists.end(),
            [&](const Playlist& pl) { return pl.name == candidate; });
    };

    std::string candidate = baseName + " Copy";
    if (!exists(candidate)) return candidate;

    for (int i = 2; i < 10000; ++i) {
        candidate = baseName + " Copy " + std::to_string(i);
        if (!exists(candidate)) return candidate;
    }
    return baseName + " Copy " + std::to_string((int)playlists.size() + 1);
}

int64_t CopyPlaylistFromUi(AppState& state, const Playlist& playlist) {
    if (playlist.id <= 0 || playlist.is_folder) return -1;
    const std::string copyName = BuildCopiedPlaylistName(state.playlists, playlist.name);
    const int64_t newId = state.database.copyPlaylist(playlist.id, copyName);
    if (newId <= 0) return -1;

    state.playlists = state.database.getAllPlaylists();
    if (std::find(state.settings.playlistQuickBarOrder.begin(),
                  state.settings.playlistQuickBarOrder.end(),
                  newId) == state.settings.playlistQuickBarOrder.end()) {
        state.settings.playlistQuickBarOrder.push_back(newId);
        SaveAppSettings(state);
    }
    ApplyPlaylistQuickBarOrder(state);
    ActivatePlaylistView(state, newId, false, true);
    return newId;
}

bool OpenPlaylistRenameDialog(AppState& state, const Playlist& playlist) {
    if (!PlaylistRenamePrepareBuffer(
            playlist.id,
            playlist.name,
            state.playlistNameBuffer,
            sizeof(state.playlistNameBuffer))) {
        return false;
    }

    state.showPlaylistRenameDialog = true;
    state.editingPlaylistId = playlist.id;
    return true;
}

void SelectPlaylistFolderFilter(AppState& state, const std::string& folderPath) {
    if (state.selectedPlaylistId <= 0 || folderPath.empty()) return;

    const std::string canonical = HarkenSearch::CanonicalFolderPath(folderPath);
    if (state.folderFilterActive && state.selectedFolderPath == canonical) return;

    state.pushViewState();
    state.selectedFolderPath = canonical;
    state.folderFilterActive = true;
    state.clearPendingWaveforms();
    LoadPlaylistFiltered(state, state.selectedPlaylistId, false);
    if (state.settings.autoplayFolderOnClick) {
        RequestFolderAutoplay(state, aura::folder_autoplay::View::Playlist, canonical);
    } else {
        state.folderAutoplayPending.Clear();
    }
    state.syncToTab();
}

void ClearPlaylistFolderFilter(AppState& state) {
    if (state.selectedPlaylistId <= 0) return;
    if (!state.folderFilterActive && state.selectedFolderPath.empty()) return;

    state.pushViewState();
    state.folderFilterActive = false;
    state.selectedFolderPath.clear();
    state.clearPendingWaveforms();
    LoadPlaylistFiltered(state, state.selectedPlaylistId, false);
    state.syncToTab();
}

bool RefreshPlaylistFolderHierarchy(AppState& state, int64_t playlistId) {
    if (playlistId <= 0) return false;

    const uint64_t dataRevision = state.database.dataRevision();
    if (state.playlistFolderHierarchyPlaylistId == playlistId &&
        state.playlistFolderHierarchyDataRevision == dataRevision) {
        return false;
    }

    const bool folderPlaylist = state.database.isFolder(playlistId);
    const int64_t totalMembers = folderPlaylist
        ? state.database.getAggregatedPlaylistFileCount(playlistId)
        : state.database.getPlaylistFileCount(playlistId);
    std::vector<PlaylistFolderCount> folderCounts = folderPlaylist
        ? state.database.getAggregatedPlaylistFolderCounts(playlistId)
        : state.database.getPlaylistFolderCounts(playlistId);

    state.setPlaylistFolderHierarchy(
        BuildPlaylistFolderTreeFromFolderCounts(std::move(folderCounts), totalMembers),
        playlistId,
        dataRevision);
    return true;
}
