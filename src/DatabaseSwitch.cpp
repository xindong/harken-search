// 切换资料库：主线程先释放旧库的界面状态和 GPU 资源，后台线程关旧库、开新库，打开后再恢复各工作线程。
// 函数体从 main.cpp 原样搬来；入口说明见 DatabaseSwitch.h，其余入口声明在 WindowsMain.h。

#include "DatabaseSwitch.h"

#include "AppSettingsStore.h"
#include "AppState.h"
#include "AudioEngine.h"
#include "BackfillWorkerPool.h"
#include "CoverKeyCachePersistenceWorkflow.h"
#include "CoverMetadataJobs.h"
#include "CoverModule.h"
#include "Database.h"
#include "DatabaseSessionMediaCacheReset.h"
#include "DatabaseSessionScanStateReset.h"
#include "DatabaseSessionViewStateReset.h"
#include "DatabaseSwitchBlockingOperation.h"
#include "DatabaseSwitchWorkerRuntime.h"
#include "DiagnosticsLogger.h"
#include "FileInfoPanel.h"
#include "HarkenSearchWidgets.h"
#include "LibraryTaskProgress.h"
#include "Localization.h"
#include "MemoryBudget.h"
#include "MiniWaveTextureCache.h"
#include "SameFolderScanRuntime.h"
#include "Utils.h"
#include "WaveformRebuildControl.h"
#include "WindowsMain.h"
#include "WorkerThreadPolicy.h"
#include "platform/filesystem.h"
#include "platform/harken_user_data_layout.h"

#include "imgui.h"

#include <atomic>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>

#ifdef __APPLE__
#include "sqlite3.h"
#include <OpenGL/gl.h>
#else
#ifdef _WIN32
#ifndef WINGDIAPI
#define WINGDIAPI __declspec(dllimport)
#define ARIS_DEFINED_WINGDIAPI
#endif
#ifndef APIENTRY
#define APIENTRY __stdcall
#define ARIS_DEFINED_APIENTRY
#endif
#endif
#include <GL/gl.h>
#ifdef _WIN32
#ifdef ARIS_DEFINED_APIENTRY
#undef APIENTRY
#undef ARIS_DEFINED_APIENTRY
#endif
#ifdef ARIS_DEFINED_WINGDIAPI
#undef WINGDIAPI
#undef ARIS_DEFINED_WINGDIAPI
#endif
#endif
#endif

static aura::same_folder::SameFolderScanRuntime g_sameFolderScanner;

void SyncAdaptiveMiniWaveformFormatUpgradeStateOnOpen(AppState& state) {
    const bool needsUpgrade =
        state.database.isOpen() &&
        state.database.needsAdaptiveMiniWaveformFormatUpgrade();
    state.adaptiveMiniWaveformFormatRebuildPending = needsUpgrade;
    state.adaptiveMiniWaveformFormatStampPending = false;
    if (needsUpgrade) {
        DIAG_SYSTEM_FMT("Waveform",
                        "Adaptive mini format upgrade pending for DB: %s",
                        state.currentDbPathUtf8.c_str());
    }
}

// 切库后完整状态清理（避免旧数据库状态残留到新库）
// 必须在 database.open(newPath) 成功后、RefreshSearchResults 之前调用。
// 覆盖范围：异步线程、搜索结果、波形缓存、封面缓存、列表/Tab 状态、
//           文件夹树、封面墙、随机播放池、搜索建议、筛选器状态等。

void ResetDatabaseState(AppState& state) {
    ClearPendingOriginalAudioWrite(state);
// 1. 异步工作线程：stop → start，刷新底层 DB 连接
    // SearchWorker 持有独立只读连接，必须重建
    state.searchWorker.stop();
    state.searchWorker.start(&state.database);
    // WaveformWorker 持有 Database* 裸指针，close+open 后底层 sqlite3* 已更新
    // 但可能有活跃查询在 close 瞬间访问 nullptr → 安全起见 stop+start
    state.waveformWorker.stop();
    state.waveformWorker.start(&state.database, aura::RecommendedWaveformWorkerThreads());
    g_waveformRebuildRuntimeState.Reset(state, false);

// 2. 封面系统：指向新数据库
    // Workers have joined. Drop any last old-generation results before the
    // lazy cover workers reopen their connections against the selected DB.
    CoverModule::ClearAllCoverCaches();
    CoverModule::SetDatabase(&state.database);
    CoverModule::SetAppState(&state);  // 设置 AppState 指针，用于访问性能模式设置
    aura::cover_cache::BindPersistence(state.database);
    state.database.setSettings(&state.settings);  // 设置性能模式访问器

// 3. 搜索结果 & 分页
    state.audioEngine.stop();
    // DB-boundary audio ownership is already cleared by
    // discardLoadedFileForDatabaseBoundary() in SwitchDatabase(). Do not rely
    // on loadFileAsync("") here; empty paths are a no-op in AudioEngine.

    // Database-local filters must not leak across libraries. The quick DB switch
    // path used to reset only path/specific-cover state, leaving format/cover mode
    // and metadata filters active against the newly opened database.
    aura::database_session::ResetDatabaseSessionViewState(state);

// 4-5. 封面墙与波形缓存（旧库资源不再有效）
    aura::database_session::ResetDatabaseSessionMediaCaches(state);
    if (state.memoryBudget) state.memoryBudget->clearEntries(MemoryBudget::CacheType::Waveform);

    // Scan progress is database-local. Keeping the previous library's scan
    // summary after a DB switch makes QA and the status bar report stale work.
    aura::database_session::ResetDatabaseSessionScanState(state);

    // 5a. 主波形光谱 GPU 纹理：旧文件路径已失效，必须释放，否则
    //     重新进入光谱模式会短暂显示旧库残留纹理（且持续占用显存）。
    //     渲染路径用 spectrogramFilePath == fileInfo.filePath 判定纹理新鲜度，
    //     必须同步清空避免误判。GPU 调用安全：本函数在主循环主线程上下文。
    if (state.spectrogramTexture != 0) {
        glDeleteTextures(1, &state.spectrogramTexture);
        state.spectrogramTexture = 0;
    }
    state.spectrogramFilePath.clear();
    state.spectrogramTimelineFrames = 0;
    state.spectrogramSampleRate = 0;

    // 5b. 列表行 mini 波形 GPU 纹理：复用 ApplyDeferredProductModeChange
    //     (line ~4519-4523) 的模板，避免旧库路径占着显存与上传队列。
    for (auto& [path, tex] : g_miniWaveTextureCache) {
        if (tex.textureId != 0) {
            DeleteMiniWaveTexture(tex.textureId);
        }
    }
    g_miniWaveTextureCache.clear();
    g_pendingMiniWaveTextureScheduler.clear();

    StartDeferredSidebarBootstrap(state, true, true);
}

// 异步切库：open() 在后台线程执行，避免大库导致主线程卡死
static aura::database_switch::DatabaseSwitchWorkerRuntime
    g_databaseSwitchWorkerRuntime;

void WaitForDatabaseSwitchThread() {
    g_databaseSwitchWorkerRuntime.Wait();
}

void PumpDatabaseSwitchIfPending(AppState& state) {
    if (!state.dbSwitchInProgress) return;
    bool success = false;
    if (!g_databaseSwitchWorkerRuntime.PollFinished(success)) return;
    const std::string pendingPath = state.pendingDbPath;
    const std::string oldPath = state.dbSwitchRecoveryPath.empty()
        ? state.pendingDbOldPath : state.dbSwitchRecoveryPath;

    state.dbSwitchInProgress = false;
    state.pendingDbPath.clear();
    state.pendingDbOldPath.clear();

    if (success) {
        state.currentDbPathUtf8 = pendingPath;
        state.startupNeedsDatabaseSetup = false;
        state.startupDatabaseSetupReason =
            AppState::StartupDatabaseSetupReason::None;
        state.backfillQueue.onDbOpened(pendingPath, ++state.backfillDbGeneration);
        PushRecentDbPath(state, pendingPath);
        ResetDatabaseState(state);
#ifdef __APPLE__
        const bool writable = sqlite3_db_readonly(state.database.db(), "main") == 0;
#else
        constexpr bool writable = true;
#endif
        const bool ucsStartupRepairPending =
            state.database.ucsIndexStartupState() == Database::UcsIndexStartupState::Pending;
        if (writable && !ucsStartupRepairPending) {
            state.backfillQueue.rebuildFromDatabase(&state.database, 4096);
            aura::GlobalBackfillWorkerPool().start(
                pendingPath, state.backfillDbGeneration, &state.backfillQueue,
                aura::RecommendedBackfillWorkerThreads());
        }
        // Restart async workers against the new DB handle. The teardown lambda
        // stopped them so they wouldn't hold stmts during sqlite3_close().
        state.searchWorker.start(&state.database);
        if (writable) {
            state.waveformWorker.start(&state.database, aura::RecommendedWaveformWorkerThreads());
            SyncAdaptiveMiniWaveformFormatUpgradeStateOnOpen(state);
        }
        // Defer RefreshSearchResults to next frame — avoids synchronous SQL
        // query (50-200ms on large DBs) stacking onto the same frame as
        // ResetDatabaseState, keeping each frame under 16ms.
        state.dbSwitchNeedsRefresh = true;
        state.dbSwitchSettleFramesRemaining = 120;
        SaveAppSettings(state);
        state.syncFromTab();
        state.dbSwitchJustCompleted = true;
        DIAG_SYSTEM_FMT("Database", "SwitchDatabaseComplete: success=1 path=%s", pendingPath.c_str());
    } else {
        std::string switchError = state.dbSwitchError.empty()
            ? state.database.getLastError() : state.dbSwitchError;
        if (switchError.empty()) switchError = L(Db_CreateNotStarted);
        state.dbSwitchError = switchError;
        [[maybe_unused]] bool restored = false;
        if (!oldPath.empty()) {
            const auto dataLayout = Platform::HarkenUserData::EnsureLayout();
            if (dataLayout.readOnly)
                restored = state.database.openReadOnly(oldPath);
            else
                restored = state.database.open(oldPath, true);
        }
#ifdef __APPLE__
        // Schema initialization can fail after SQLite has already assigned a handle.
        // Close it before restarting workers or deciding whether setup is required.
        if (!restored) {
            state.database.close();
            RequireStartupDatabaseSetup(state);
        }
#endif
        if (!oldPath.empty() && state.database.isOpen()) {
            state.currentDbPathUtf8 = oldPath;
            PushRecentDbPath(state, oldPath);
            SaveAppSettings(state);
            state.backfillQueue.onDbOpened(oldPath, ++state.backfillDbGeneration);
            // Failure recovery should reopen the previous DB into a fully
            // consistent runtime state instead of leaving the UI half-reset.
            ResetDatabaseState(state);
            state.backfillQueue.rebuildFromDatabase(&state.database, 4096);
            aura::GlobalBackfillWorkerPool().start(
                oldPath, state.backfillDbGeneration, &state.backfillQueue,
                aura::RecommendedBackfillWorkerThreads());
            state.dbSwitchNeedsRefresh = true;
            state.dbSwitchSettleFramesRemaining = 120;
            state.syncFromTab();
            SyncAdaptiveMiniWaveformFormatUpgradeStateOnOpen(state);
        }
        state.searchWorker.start(&state.database);
        state.waveformWorker.start(&state.database, aura::RecommendedWaveformWorkerThreads());
        if (!switchError.empty()) {
            { char ob2[512]; std::snprintf(ob2, sizeof(ob2), L(DB_OpenFailedFmt), switchError.c_str()); state.loadErrorToast = ob2; }
            state.loadErrorToastUntil = ImGui::GetTime() + 5.0;
        }
        state.dbSwitchNotice = state.loadErrorToast;
        state.dbSwitchNoticeUntil = ImGui::GetTime() + 8.0;
        DIAG_SYSTEM_FMT("Database", "SwitchDatabaseComplete: success=0 path=%s", pendingPath.c_str());
    }
}

// 快速切换数据库 (用于最近数据库列表 / 新建数据库，无需重启)
// 主线程仅做必须主线程的事（GPU 资源 + 轻量 state 清理 + 设置 in-progress 标志），
// 全部可能阻塞的 teardown（scanner/searchWorker/waveformWorker/database.close）和
// database.open 一起放到后台线程，避免大库切换时主线程被 join 卡数十秒。

void StopCleanMissingCountProbe(AppState& state);

bool SwitchDatabase(AppState& state,
                           const std::string& newDbPathUtf8,
                           bool allowCreate,
                           std::string* outImmediateError,
                           int initialWaveformCacheMode,
                           bool overwriteExisting,
                           std::function<void(bool, const std::string&)> afterDeferredStart,
                           bool deferUcsStartupRepair) {
    StopCleanMissingCountProbe(state);   // 统计线程必须在连接切换前结束
    if (RequestInfoMetadataLeave(state,[&state,newDbPathUtf8,allowCreate,initialWaveformCacheMode,overwriteExisting,deferUcsStartupRepair,afterDeferredStart=std::move(afterDeferredStart)] {
        std::string error;
        const bool started=SwitchDatabase(state,newDbPathUtf8,allowCreate,&error,initialWaveformCacheMode,overwriteExisting,{},deferUcsStartupRepair);
        if(afterDeferredStart) afterDeferredStart(started,error);
    })) return false;
    const std::string effectiveDbPathUtf8 = newDbPathUtf8.empty()
        ? std::string()
        : ResolveCanonicalHarkenSearchDatabasePathUtf8(newDbPathUtf8);
    auto failNow = [&](const std::string& msg) {
        if (outImmediateError) *outImmediateError = msg;
        state.loadErrorToast = msg;
        state.loadErrorToastUntil = ImGui::GetTime() + 8.0;
        state.dbSwitchNotice = msg;
        state.dbSwitchNoticeUntil = state.loadErrorToastUntil;
        DIAG_SYSTEM_FMT("Database", "SwitchDatabaseSkipped: reason=%s path=%s",
            msg.c_str(), effectiveDbPathUtf8.c_str());
        return false;
    };
    if (outImmediateError) outImmediateError->clear();
    if (effectiveDbPathUtf8.empty()) return failNow("database path is empty");
    if (!Platform::HarkenUserData::PreviewIsolationAllowsDataPathUtf8(effectiveDbPathUtf8)) {
        return failNow(L(Db_PreviewPathRejected));
    }
    if (Platform::FileSystem::IsNetworkPath(effectiveDbPathUtf8) ||
        Platform::FileSystem::IsNetworkPath(GetDatabasePackageRootUtf8(effectiveDbPathUtf8))) {
        return failNow(L(Db_RejectNetworkPath));
    }
    if (state.isScanning.load()) return failNow(L(Db_SwitchBusyScan));
    if (state.dbSwitchInProgress) return failNow(L(Db_SwitchBusy));
    if (state.folderRemoval.Active()) return failNow(L(Task_RemoveBusy));
    // 批量改元数据在后台写库：切库会关掉同一个连接，必须先等它结束。
    if (state.metadataBatch.Active()) return failNow(L(Task_MetadataBusy));
    const auto libraryState = ClassifyDatabaseLibraryPath(effectiveDbPathUtf8);
    if (!allowCreate && !IsDatabaseLibrarySelectable(libraryState)) {
        return failNow(std::string("database path is not available: ") +
                       DatabaseLibraryStateNameUtf8(libraryState));
    }
    if (allowCreate && !overwriteExisting &&
        PathExistsUtf8(GetDatabasePackageRootUtf8(effectiveDbPathUtf8)))
        return failNow(L(Db_CreateAlreadyExists));
    const bool replacingCurrent = allowCreate &&
        Platform::FileSystem::Equivalent(effectiveDbPathUtf8, state.currentDbPathUtf8);
    ClearPendingOriginalAudioWrite(state);
    state.dbSwitchError.clear();
    state.dbSwitchRecoveryPath.clear();
    state.dbSwitchNotice.clear();
    // The folder-rename preview belongs to the library it was built from. A
    // modeless window can stay open across a library switch, so close it at
    // this boundary; otherwise Execute would rename old folders while updating
    // the newly opened library.
    if (state.folderAutoRenameWindow.open || !state.folderRenamePreview.empty()) {
        state.folderRenamePreview.clear();
        state.folderRenameLog.clear();
        aura::ui::CloseStandaloneWindow(&state.folderAutoRenameWindow);
    }
    DIAG_SYSTEM_FMT("Database", "SwitchDatabaseStart: from=%s to=%s",
        state.currentDbPathUtf8.c_str(), effectiveDbPathUtf8.c_str());
    state.batchFeatureCancelRequested.store(true);
    state.pendingPostScanSimilarityIndex.store(false, std::memory_order_release);
    state.batchFeatureCompletionNotice.store(false);
    state.showPostScanSimilarityIndexNotice = false;
    state.scanSimilarityOwned = false;
    state.showScanSimilarityDialog = false;
    state.manualSimilarityTask = false;
    state.manualSimilarityProgressVisibleFrame = -2;
    state.manualSimilarityResultVisibleFrame = -2;
    state.folderRemovalPhase = HarkenSearch::LibraryTaskPhase::Idle;
    state.folderRemovalDetails = false;
    state.backfillQueue.onDbClosing(state.backfillDbGeneration);
#ifdef __APPLE__
    // IDs may be reused in the next library. Discard late analysis results.
    ++state.bpmGeneration;
    ++state.musicKeyRevision;
    state.musicAnalyzer.cancelAll();
    state.pendingBpm = {};
#endif

// 主线程必须做的事：GPU 资源释放 + UI 数据结构清理（一帧内完成）
    state.sameFolderScanActive = false;
    state.sameFolderScanDone = false;
    state.sameFolderScanPath.clear();
    state.sameFolderRecycleBuffer.clear();
    state.audioEngine.discardLoadedFileForDatabaseBoundary();
    g_waveformRebuildRuntimeState.Reset(state, true);
    state.clearPendingWaveforms();
    // T-299: clear the main waveform / spectrogram / mini-wave caches on the
    // SAME FRAME the user clicks "New DB" or "Switch DB". ResetDatabaseState
    // already does this, but it only runs after the background DB-open thread
    // completes (PumpDatabaseSwitchIfPending). Between switch and that pump,
    // the detail panel keeps rendering stale waveform / spectrogram from the
    // old library. GPU calls below are safe because we're on the main thread.
    state.waveformCache.clear();
    if (state.memoryBudget) state.memoryBudget->clearEntries(MemoryBudget::CacheType::Waveform);
    state.waveformFailed.clear();
    state.visibleFilePaths.clear();
    if (state.spectrogramTexture != 0) {
        glDeleteTextures(1, &state.spectrogramTexture);
        state.spectrogramTexture = 0;
    }
    state.spectrogramFilePath.clear();
    state.spectrogramTimelineFrames = 0;
    state.spectrogramSampleRate = 0;
    for (auto& [path, tex] : g_miniWaveTextureCache) {
        if (tex.textureId != 0) {
            DeleteMiniWaveTexture(tex.textureId);
        }
    }
    g_miniWaveTextureCache.clear();
    g_pendingMiniWaveTextureScheduler.clear();
    state.selectedResultIndex = -1;
    state.currentFileId = -1;
    CoverModule::CancelPendingCoverWork();
    CoverModule::ClearAllCoverCaches();   // DeleteTextureIfAny 是 GPU 调用，必须主线程
    state.listTabs.clear();
    state.activeTabIndex = 0;

    state.pendingDbPath = effectiveDbPathUtf8;
    state.pendingDbOldPath = state.currentDbPathUtf8;
    state.dbSwitchInProgress = true;
    state.dbSwitchAwaitingResults = true;
    if (state.featureIndexStatistics) state.featureIndexStatistics->SetDatabase("", -1);
    if (state.idleAssetStatistics) state.idleAssetStatistics->SetDatabase("", -1);
    if (state.titleStatistics) state.titleStatistics->SetDatabase("", -1);
    state.databaseWindowTitle = {};
    state.idleAssetStatisticsPending = false;

    WaitForDatabaseSwitchThread();

// 后台线程做所有可能阻塞的 teardown + open
    g_databaseSwitchWorkerRuntime.Start(
        [&state, initialWaveformCacheMode, allowCreate, overwriteExisting, replacingCurrent, deferUcsStartupRepair,
         featureStatistics = state.featureIndexStatistics,
         titleStatistics = state.titleStatistics,
         idleStatistics = state.idleAssetStatistics]() {
        aura::cover_cache::StopPersistence();
        // Cancel on the UI immediately, but drain connections only here. Windows
        // package replacement must not race a statistics reader's file handle.
        if (featureStatistics) featureStatistics->CancelAndWait();
        if (idleStatistics) idleStatistics->CancelAndWait();
        if (titleStatistics) titleStatistics->CancelAndWait();
        return aura::database_switch::RunBlockingDatabaseSwitchOperation(
            state.batchFeatureThread,
            g_sameFolderScanner,
            state.searchWorker,
            state.waveformWorker,
            aura::GlobalBackfillWorkerPool(),
            state.database,
            aura::database_switch::BlockingDatabaseSwitchRequest{
                state.pendingDbOldPath,
                state.pendingDbPath,
                initialWaveformCacheMode,
                state.settings.autoReconcileOnStartup,
                allowCreate, overwriteExisting, replacingCurrent,
                &state.dbSwitchError, &state.dbSwitchRecoveryPath, deferUcsStartupRepair});
    });
    return true;
}

bool BeginSwitchDatabase(AppState& state, const std::string& newDbPathUtf8) {
    return SwitchDatabase(state, newDbPathUtf8);
}

void RequireStartupDatabaseSetup(AppState& state) {
    state.startupNeedsDatabaseSetup = true;
    state.startupDatabaseSetupReason =
        state.currentDbPathUtf8.empty() && state.recentDbPathsUtf8.empty()
            ? AppState::StartupDatabaseSetupReason::FirstRunNoDatabase
            : AppState::StartupDatabaseSetupReason::MissingConfiguredDatabase;
    state.currentDbPathUtf8.clear();
}

bool ResolveStartupDatabaseSelectionForMount(AppState& state, std::string& outDbPathUtf8) {
    state.startupNeedsDatabaseSetup = false;
    state.startupDatabaseSetupReason = AppState::StartupDatabaseSetupReason::None;
    auto selectLibrary = [&](const std::string& path) {
        const auto canonical = ResolveCanonicalHarkenSearchDatabasePathUtf8(path);
        if (!IsDatabaseLibrarySelectable(ClassifyDatabaseLibraryPath(canonical))) return false;
        outDbPathUtf8 = canonical;
        return true;
    };
    if (selectLibrary(state.currentDbPathUtf8)) return true;
    for (const auto& recent : state.recentDbPathsUtf8) {
        if (selectLibrary(recent)) return true;
    }
    outDbPathUtf8.clear();
    RequireStartupDatabaseSetup(state);
    return false;
}

#ifdef __APPLE__
bool BeginStartupDatabaseSwitch(AppState& state, const std::string& pathUtf8) {
    return SwitchDatabase(state, pathUtf8, false, nullptr, -1, false, {}, true);
}
#endif
