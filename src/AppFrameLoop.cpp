// Shared per-frame business steps; see AppFrameLoop.h for the frame order.
//

#include "AppFrameLoop.h"

#include "AppState.h"
#include "BackfillWorkerPool.h"
#include "DevToolsModule.h"
#include "Localization.h"
#include "PathUtils.h"
#include "PlaybackHistoryStateAdapter.h"
#include "Utils.h"
#include "WindowsMain.h"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace harken::frame {

void PumpDeferredSearchAfterSwitch(AppState& state) {
    if (state.dbSwitchNeedsRefresh) {
        state.dbSwitchNeedsRefresh = false;
        RefreshSearchResults(state, true);
    }
}

void PumpLibraryWork(AppState& state, bool ingestMode) {
    // 异步切库：轮询后台 open 结果，避免大库 open 卡死主线程
    PumpFolderSubtreeRemoval(state);
    PumpDatabaseSwitchIfPending(state);
    PumpInitRandomSamplingPoolIfPending(state);
    const double watcherNow = ImGui::GetTime();
    // A library opened with its UCS index repair deferred (macOS startup)
    // is not watched until that repair finishes. Windows always opens the
    // index synchronously, so its state is always Ready here.
    if (!ingestMode && !state.dbSwitchInProgress && !state.isScanning.load() &&
        state.database.ucsIndexStartupState() == Database::UcsIndexStartupState::Ready &&
        watcherNow - state.lastWatcherRefreshTime >= 1.0) {
        state.lastWatcherRefreshTime = watcherNow;
        state.database.refreshFileSystemWatcher();
    }
}

bool PumpAudioLoad(AppState& state) {
    // Complete pending audio loads before dependent UI updates.
    if (!state.audioEngine.pumpLoadFileIfPending()) return false;
    state.lastSelectionOrLoadTime = ImGui::GetTime();  // 切歌完成，封面墙预算短时降级
    // 新文件加载成功，清除旧的错误提示
    state.loadErrorToast.clear();
    state.loadErrorToastUntil = 0.0;
    ScheduleDeferredWaveformDetail(state, state.audioEngine.getLoadedFilePath(), AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
    // 如果有之前在 Mini 波形上预设的跳转点，现在执行它！
    OnAudioLoadPumped(state);
    // Start playback AFTER silence-skip so the sound begins at the
    // correct position — avoids a visible waveform cursor jump.
    state.audioEngine.playIfLoadReady();
    static aura::playback::PlayStatsGate s_playStatsGate;
    static std::uint64_t s_playStatsLoadToken = 0;
    const auto playedFileId = state.currentFileId;
    aura::playback::MarkStartedPlaybackPlayed(
        state, state.audioEngine.isPlaying(), state.audioEngine.getLoadedFilePath(), playedFileId);
    if (aura::playback::RecordSuccessfulPlayStats(
        state.database,
        s_playStatsGate,
        aura::playback::PlayStatsEvent{
            true,
            state.audioEngine.isPlaying(),
            playedFileId,
            ++s_playStatsLoadToken})) {
        const auto updateCachedCount = [playedFileId](std::vector<AudioRecord>& rows) {
            for (auto& record : rows) {
                if (record.id == playedFileId && record.playCount < (std::numeric_limits<int>::max)()) {
                    ++record.playCount;
                }
            }
        };
        updateCachedCount(state.searchResults);
        updateCachedCount(state.albumGrid.expandedTracks);
        for (auto& tab : state.listTabs) {
            if (tab.searchResultsSnapshotValid) updateCachedCount(tab.searchResults);
        }
    }
    return true;
}

void PumpAfterAudioLoad(AppState& state) {
    // Pump detail requests outside RenderUI so WebUI mode follows the same path.
    PumpDeferredWaveformDetail(state);
    // 跳过开头无声：加载完成时波形常未就绪，每帧尝试直至主波形或 mini 缓存有数据再 seek
    MaybeSkipLeadingSilence(state);
}

void PumpScanResults(AppState& state) {
    const bool scanPopupOpen = ImGui::IsPopupOpen(L(Dlg_ScanFolder));

    // Check if database needs refresh during scan (渐进式更新)
    DevTools_BeginFramePhase("PreRender.ScanRefresh");
    if (state.scanDataCommitted.load()) {
        state.scanDataCommitted = false;

        // During scan, refresh list incrementally to show newly committed data.
        if (state.viewMode == ViewMode::Database && state.isScanning.load() && !scanPopupOpen) {
            // 如果有活跃的搜索/筛选条件，不覆盖 totalFileCount
            // 避免扫描期间覆盖用户的搜索结果总数（由 RefreshSearchResults 正确计算）
            // 性能：getFileCount() 大库时耗时可观，节流为每 2 秒最多一次（规范 §11）
            bool hasActiveFilters = (state.searchBuffer[0] != '\0') ||
                state.folderFilterActive || state.coverFilterActive;
            if (!hasActiveFilters) {
                static double s_lastScanGetFileCountTime = 0.0;
                double nowSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                if (s_lastScanGetFileCountTime == 0.0 || nowSeconds - s_lastScanGetFileCountTime >= 2.0) {
                    state.totalFileCount = state.database.getFileCount();
                    s_lastScanGetFileCountTime = nowSeconds;
                }
            }

            // 节流阀 (Throttling) - 防止刷新过快导致闪烁
            // Heavy list refresh is throttled.
            const double REFRESH_THROTTLE_INTERVAL = 1.0;
            auto now = std::chrono::steady_clock::now();
            auto nowSeconds = std::chrono::duration<double>(now.time_since_epoch()).count();
            double timeSinceLastRefresh = (state.lastIncrementalRefreshTime == 0.0) ?
                REFRESH_THROTTLE_INTERVAL : (nowSeconds - state.lastIncrementalRefreshTime);

            // 如果当前在第一页（显示前PAGE_SIZE个结果），刷新以显示新添加的文件
            // 这样用户可以看到列表在不断填充，体验更好
            if ((state.loadedCount <= AppState::PAGE_SIZE || state.loadedCount == 0) &&
                timeSinceLastRefresh >= REFRESH_THROTTLE_INTERVAL) {
                // Refresh the first page so the data source includes the new file; ImGui updates visible rows itself.
                RefreshSearchResults(state, false); // keep pagination state, refresh data source
                state.lastIncrementalRefreshTime = nowSeconds;
            }
            // 如果用户不在第一页，只更新总数，不刷新列表（避免丢失滚动位置）
            // 用户可以通过滚动到顶部或等待扫描完成来查看新数据

            // 同步到当前标签页
            if (!state.listTabs.empty()) {
                state.currentTab().searchResults = state.searchResults;
                state.currentTab().totalFileCount = state.totalFileCount;
                state.currentTab().loadedCount = state.loadedCount;
                state.currentTab().hasMoreResults = state.hasMoreResults;
            }
        }
    }
    DevTools_EndFramePhase();

    // Refresh database-backed rows after scanning completes.
    DevTools_BeginFramePhase("PreRender.DatabaseRefresh");
    if (!scanPopupOpen && !state.dbSwitchInProgress && !state.isScanning.load() &&
        state.needsDatabaseRefresh.exchange(false)) {
        state.invalidateCoverWallAfterDatabaseContentChange();
        if (state.scanThread.joinable()) {
            state.scanThread.detach();
        }

        // scanDirectoryEx commits before returning, so no second commit is needed here.
        // Rebuild folder_index (write op), then use a fresh read-only
        // connection via deferred bootstrap to avoid stale WAL snapshot
        // missing library roots written by the scan thread.
        state.database.rebuildFolderIndex();
        StartDeferredSidebarBootstrap(state, true, false);

        // Auto-filter to scanned path and load first page.
        if (state.autoFilterToScannedPath && !state.lastScannedPath.empty()) {
            state.autoFilterToScannedPath = false;
            // Scan auto-filter paths are canonical in both fallback branches.
            try {
                fs::path p = Utf8ToPath(state.lastScannedPath);
                state.selectedFolderPath = HarkenSearch::CanonicalFolderPath(PathToUtf8(p));
            } catch (...) {
                state.selectedFolderPath = HarkenSearch::CanonicalFolderPath(state.lastScannedPath);
            }
            state.folderFilterActive = true;
        }

        // QA/UI scan completion is a database-content transition. Normalize
        // back to Database before refreshing so a scan started from another
        // view cannot leave the DB populated while the visible list reports
        // zero rows.
        state.viewMode = ViewMode::Database;

        // Reset pagination and query the database; repaint alone would retain stale rows.
        state.searchResults.clear();
        state.bumpSearchResultsGen();
        state.loadedCount = 0;
        RefreshSearchResults(state, true); // true = 重置分页并重新查询数据库
        if (state.scanTotal.load() > 0 &&
            !state.isScanning.load(std::memory_order_acquire)) {
            state.dbSwitchSettleFramesRemaining =
                (std::max)(state.dbSwitchSettleFramesRemaining, 120);
        }

        // 同步到当前标签页
        if (!state.listTabs.empty()) {
            state.currentTab().searchResults = state.searchResults;
            state.currentTab().totalFileCount = state.totalFileCount;
            state.currentTab().loadedCount = state.loadedCount;
            state.currentTab().hasMoreResults = state.hasMoreResults;
            state.currentTab().selectedFolderPath = state.selectedFolderPath;
            state.currentTab().folderFilterActive = state.folderFilterActive;
        }
    }
    DevTools_EndFramePhase();
}

CoverRefreshSignals ConsumeCoverRefreshSignals(AppState& state) {
    // After post-process maintenance (syncCoverRegistry + backfillCoverPhash + backfillNormalizedKey)
    // finishes, reload the cover wall so clustering works with correct phash values.
    CoverRefreshSignals signals;
    signals.postProcessCoverRefresh =
        state.database.consumePostProcessCoverRefresh();
    signals.backfillCoverRefresh =
        aura::ConsumeCoverBackfillUiRefresh(state.backfillDbGeneration);
    if (signals.postProcessCoverRefresh) {
        state.invalidateCoverWallAfterDatabaseContentChange();
    }
    if (signals.backfillCoverRefresh && !state.dbSwitchInProgress) {
        if (state.scanCoverResultsRefresh.scanGeneration == 0) {
            state.requestCoverWallBackfillDisplayRefresh();
        }
    }
    return signals;
}

void FinishCoverRefresh(AppState& state, const CoverRefreshSignals& signals) {
    PumpScanCoverResultsRefresh(state, signals.backfillCoverRefresh);
}

void BeginUiFrame(AppState& state) {
    state.visibleFilePaths.clear();

    // 启动暖机：前 3 帧轻量绘制，避免首帧 6s+ 卡顿（列表/封面墙分帧加载）
    static int s_framesSinceMainUi = 0;
    s_framesSinceMainUi++;
    state.warmupFramesRemaining = (s_framesSinceMainUi <= 3) ? (4 - s_framesSinceMainUi) : 0;
    if (state.dbSwitchSettleFramesRemaining > 0) {
        --state.dbSwitchSettleFramesRemaining;
    }
}

}  // namespace harken::frame
