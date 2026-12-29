// 从资源管理器直接打开一个音频文件时，数据库先不挂载：后台预热，等用户真正要搜索时再打开。
// 函数体从 main.cpp 原样搬来；入口说明见 FilePlayerDatabase.h。

#include "FilePlayerDatabase.h"

#include "AppSettingsStore.h"
#include "AppState.h"
#include "BackfillWorkerPool.h"
#include "CoverKeyCachePersistenceWorkflow.h"
#include "CoverModule.h"
#include "Database.h"
#include "DatabaseSwitch.h"
#include "DiagnosticsLogger.h"
#include "FilePlayerDatabaseOpenWorkflow.h"
#include "FilePlayerDeferredDbWarmupRuntime.h"
#include "Localization.h"
#include "MainPathText.h"
#include "MemoryBudget.h"
#include "Utils.h"
#include "WindowsMain.h"
#include "WorkerThreadPolicy.h"

#include "imgui.h"

#include <cstdio>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;

static aura::file_player::DeferredDatabaseWarmupRuntime
    g_filePlayerDeferredDbWarmupRuntime{
        aura::file_player::WarmFilePlayerDatabaseReadOnly};

static std::string ResolveFilePlayerDatabasePath(const AppState& state) {
    std::string dbPathUtf8 = ResolveCanonicalHarkenSearchDatabasePathUtf8(state.currentDbPathUtf8);
    if (!PathExistsUtf8(dbPathUtf8) && !state.currentDbPathUtf8.empty()) {
        dbPathUtf8 = GetDefaultDbPathUtf8();
    }
    return dbPathUtf8;
}

static void ConfigureDatabaseRuntimeForFilePlayerMount(AppState& state,
                                                       const std::string& dbPathUtf8) {
    state.currentDbPathUtf8 = dbPathUtf8;
    state.startupNeedsDatabaseSetup = false;
    state.startupDatabaseSetupReason =
        AppState::StartupDatabaseSetupReason::None;
    state.backfillQueue.onDbOpened(dbPathUtf8, ++state.backfillDbGeneration);
    PushRecentDbPath(state, dbPathUtf8);
    CoverModule::SetDatabase(&state.database);
    CoverModule::SetAppState(&state);
    aura::cover_cache::BindPersistence(state.database);
    state.database.setSettings(&state.settings);
    state.musicQueue.init(state.database.db());
    state.gaplessEngine.init(&state.audioEngine);

    try {
        fs::path dbPath = Utf8ToPathMain(dbPathUtf8);
        fs::path cacheDir = dbPath.parent_path() / "Cache";
        CoverModule::SetCoverCacheDir(PathToUtf8Main(cacheDir));
    } catch (...) {
        // Keep the existing cache directory if the path cannot be normalized.
    }

    state.backfillQueue.rebuildFromDatabase(&state.database, 4096);
    aura::GlobalBackfillWorkerPool().start(
        dbPathUtf8, state.backfillDbGeneration, &state.backfillQueue,
        aura::RecommendedBackfillWorkerThreads());

    if (!state.memoryBudget) {
        state.memoryBudget = MemoryBudget::CreateForDesktop().release();
    }
    CoverModule::SetMemoryBudget(state.memoryBudget);
}

void StartFilePlayerDeferredDbWarmup(AppState& state) {
    if (!state.filePlayerFastPathActive || state.database.isOpen()) return;

    const std::string dbPathUtf8 = ResolveFilePlayerDatabasePath(state);
    const auto result = g_filePlayerDeferredDbWarmupRuntime.Start(dbPathUtf8);
    if (result == aura::file_player::DeferredDatabaseWarmupStartResult::AlreadyStarted) {
        return;
    }
    if (result == aura::file_player::DeferredDatabaseWarmupStartResult::PathUnavailable) {
        DIAG_SYSTEM_FMT("FilePlayer",
                        "Deferred database warmup skipped: path unavailable path=%s",
                        dbPathUtf8.c_str());
        return;
    }

    DIAG_SYSTEM_FMT("FilePlayer",
                    "Deferred database warmup started: path=%s",
                    dbPathUtf8.c_str());
}

void PumpFilePlayerDeferredDbWarmupLog() {
    bool success = false;
    if (!g_filePlayerDeferredDbWarmupRuntime.PollFinished(success)) return;
    DIAG_SYSTEM_FMT("FilePlayer",
                    "Deferred database warmup finished: success=%d",
                    success ? 1 : 0);
}

bool MountFilePlayerDatabaseForInteractiveRefresh(AppState& state,
                                                         bool fullPreheat) {
    if (state.database.isOpen()) return true;
    if (!state.filePlayerFastPathActive) return false;

    std::string dbPathUtf8 = ResolveFilePlayerDatabasePath(state);
    if (dbPathUtf8.empty()) return false;

    DIAG_SYSTEM_FMT("FilePlayer",
                    "Interactive database mount started: fullPreheat=%d path=%s",
                    fullPreheat ? 1 : 0,
                    dbPathUtf8.c_str());

    const auto openResult = aura::file_player::OpenFilePlayerDatabaseWithFallback(
        state.database, dbPathUtf8, GetDefaultDbPathUtf8());
    dbPathUtf8 = openResult.activePathUtf8;
    if (!openResult.opened) {
        const std::string& lastErr = openResult.error;
        { char ob1[512]; std::snprintf(ob1, sizeof(ob1), L(DB_OpenFailedFmt), lastErr.c_str()); state.loadErrorToast = ob1; }
        state.loadErrorToastUntil = ImGui::GetTime() + 5.0;
        state.filterQueryState = FilterQueryState::Error;
        state.filterQueryError = lastErr;
        DIAG_SYSTEM_FMT("FilePlayer",
                        "Interactive database mount failed: path=%s error=%s",
                        dbPathUtf8.c_str(),
                        lastErr.c_str());
        return false;
    }

    ConfigureDatabaseRuntimeForFilePlayerMount(state, dbPathUtf8);
    SyncAdaptiveMiniWaveformFormatUpgradeStateOnOpen(state);
    if (fullPreheat) {
        state.database.preheat();
    }

    if (state.settings.autoReconcileOnStartup) {
        int n = state.database.enqueueStartupReconciliation();
        DIAG_SYSTEM_FMT("FilePlayer",
                        "Interactive mount AutoReconcile: queued %d watched roots",
                        n);
    }

    state.searchWorker.start(&state.database);
    state.waveformWorker.start(&state.database, aura::RecommendedWaveformWorkerThreads());
    state.clearFolderHierarchyState();
    state.playlists.clear();
    StartDeferredSidebarBootstrap(state, true, true);
    DIAG_SYSTEM_FMT("FilePlayer",
                    "Interactive database mount complete: path=%s",
                    dbPathUtf8.c_str());
    return true;
}
