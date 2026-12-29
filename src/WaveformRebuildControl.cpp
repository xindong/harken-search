// 补波形的控制逻辑：开始全量或增量重建、空闲时自动补素材、小波形格式升级。
// 函数体从 main.cpp 原样搬来；入口说明见 WaveformRebuildControl.h。

#include "WaveformRebuildControl.h"

#include "AdaptiveMiniWaveformFormatFinalization.h"
#include "AdaptiveMiniWaveformFormatPreparation.h"
#include "AdaptiveMiniWaveformRebuildActivation.h"
#include "AppState.h"
#include "BackfillQueue.h"
#include "BackfillWorkerPool.h"
#include "BackgroundIoPolicy.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "LibraryStatisticsWorker.h"
#include "Localization.h"

#include "imgui.h"
#include "sqlite3.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

static void RestartWaveformWorkerForForegroundRebuild(AppState& state) {
    state.waveformWorker.stop();
    if (state.database.isOpen()) {
        state.waveformWorker.start(&state.database, 1);
    }
}

static bool StartWaveformRebuild(AppState& state,
                                 bool fullRebuild,
                                 int64_t totalOverride = -1,
                                 int64_t miniTotalOverride = -1,
                                 int64_t detailTotalOverride = -1) {
    if (state.waveformRebuildActive) return false;
    if (state.dbSwitchInProgress) return false;
    g_selectedWaveformRebuildWorkflow.clear();
    const int rebuildThreads = 1;
    const int64_t rebuildTotal = totalOverride >= 0
        ? totalOverride
        : (fullRebuild
            ? state.database.countAllFilesForWaveformRebuild()
            : state.database.countFilesNeedingAnyWaveformCache());
    const int64_t miniTotal = miniTotalOverride >= 0
        ? miniTotalOverride
        : (fullRebuild
            ? rebuildTotal
            : state.database.countFilesNeedingWaveformCache());
    const int64_t detailTotal = detailTotalOverride >= 0
        ? detailTotalOverride
        : (fullRebuild
            ? state.database.countFilesEligibleForPersistentDetailCache()
            : state.database.countFilesNeedingDetailCache());
    const bool libraryMiniOnly =
        state.database.getWaveformCacheMode() == WaveformCachePolicy::Mode::MiniOnly;
    if (!fullRebuild && rebuildTotal <= 0) {
        return false;
    }
    g_waveformRebuildRuntimeState.Reset(state, false);
    RestartWaveformWorkerForForegroundRebuild(state);
    state.waveformWorker.ensureThreadCount(rebuildThreads);
    state.waveformRebuildFullMode = fullRebuild;
    state.waveformRebuildMiniOnlyMode = false;
    state.waveformRebuildTotal = rebuildTotal;
    state.waveformRebuildMiniTotal = miniTotal;
    state.waveformRebuildDetailTotal = detailTotal;
    state.waveformRebuildActive   = true;
    state.waveformRebuildStartedAt = std::chrono::steady_clock::now();
    state.waveformRebuildPaceLoggedAt = state.waveformRebuildStartedAt;
    DIAG_SYSTEM_FMT("Database",
        "Waveform rebuild state initialized: mode=%s policy=%s total=%lld mini=%lld detail=%lld db=%s",
        fullRebuild ? "full" : "incremental",
        libraryMiniOnly ? "mini_only" : "mini_and_main",
        (long long)state.waveformRebuildTotal,
        (long long)state.waveformRebuildMiniTotal,
        (long long)state.waveformRebuildDetailTotal,
        state.currentDbPathUtf8.c_str());
    return true;
}

void StartIncrementalWaveformRebuild(AppState& state, int64_t knownMiniCount) {
    if (state.waveformRebuildActive) return;
    if (state.dbSwitchInProgress) {
        DIAG_SYSTEM_FMT("Database",
        "Waveform mini-only rebuild skipped: DB switch in progress for DB: %s",
            state.currentDbPathUtf8.c_str());
        return;
    }
    const int64_t rebuildTotal = knownMiniCount >= 0
        ? knownMiniCount : state.database.countFilesNeedingWaveformCache();
    const int64_t miniTotal = rebuildTotal;
    const int64_t detailTotal = 0;
    if (rebuildTotal <= 0) {
        state.loadErrorToast = L(Wf_NoCacheToRebuild);
        state.loadErrorToastUntil = ImGui::GetTime() + 5.0;
        DIAG_SYSTEM_FMT("Database",
            "Waveform mini-only rebuild skipped: no missing mini cache debt for DB: %s",
            state.currentDbPathUtf8.c_str());
        return;
    }
    state.clearPendingWaveforms();
    state.waveformWorker.cancelAllPending();
    DIAG_SYSTEM_FMT("Database",
        "Waveform mini-only rebuild started: total=%lld mini=%lld detail=%lld db=%s",
        (long long)rebuildTotal,
        (long long)miniTotal,
        (long long)detailTotal,
        state.currentDbPathUtf8.c_str());
    if (StartWaveformRebuild(state, false, rebuildTotal, miniTotal, detailTotal)) {
        state.waveformRebuildMiniOnlyMode = true;
        g_waveformRebuildRuntimeState.setIncrementalMiniOnly(true);
    }
}

bool DetectHarkenSearchUserInteractionForIdleAssetBackfill() {
    const ImGuiIO& io = ImGui::GetIO();
    const bool mouseMoved =
        io.MouseDelta.x != 0.0f || io.MouseDelta.y != 0.0f;
    const bool mouseWheel =
        io.MouseWheel != 0.0f || io.MouseWheelH != 0.0f;
    const bool mouseClickOrDrag =
        ImGui::IsAnyMouseDown() ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
        ImGui::IsMouseClicked(ImGuiMouseButton_Middle);

    bool keyboardActivity = io.InputQueueCharacters.Size > 0;
    if (io.WantCaptureKeyboard) {
        for (int key = ImGuiKey_NamedKey_BEGIN;
             key < ImGuiKey_NamedKey_END && !keyboardActivity;
             ++key) {
            keyboardActivity = ImGui::IsKeyDown(static_cast<ImGuiKey>(key));
        }
    }
    return mouseMoved || mouseWheel || mouseClickOrDrag || keyboardActivity;
}

static constexpr auto kIdleAssetBackfillCheckInterval = std::chrono::seconds(60);
static constexpr auto kIdleAssetBackfillProgressPollInterval = std::chrono::seconds(2);

void ScheduleNextIdleAssetBackfillCheck(
    AppState& state,
    std::chrono::steady_clock::time_point now) {
    state.idleAssetBackfillNextCheckAt = now + kIdleAssetBackfillCheckInterval;
}

static void ScheduleNextIdleAssetBackfillProgressPoll(
    AppState& state,
    std::chrono::steady_clock::time_point now) {
    state.idleAssetBackfillNextProgressPollAt =
        now + kIdleAssetBackfillProgressPollInterval;
}

static const char* DescribeIdleAssetBackfillBlocker(const AppState& state) {
    if (!state.database.isOpen()) return "db_closed";
    if (state.dbSwitchInProgress) return "db_switch";
    if (state.audioEngine.isPlaying()) return "playback";
    if (state.isScanning.load(std::memory_order_acquire)) return "scan_running";
    if (state.database.isReconcileScanRunning()) return "reconcile_running";
    if (state.waveformRebuildActive && !state.idleAssetBackfillActive) {
        return "waveform_rebuild";
    }
    if (!state.idleAssetBackfillActive) {
        const auto snapshot = state.backfillQueue.snapshot();
        int queuedBackfillJobs = 0;
        for (int count : snapshot.byKind) queuedBackfillJobs += count;
        if (ShouldBlockIdleBackfillPoolTakeover(
                aura::GlobalBackfillWorkerPool().running(),
                snapshot.inFlight,
                queuedBackfillJobs)) {
            return "backfill_busy";
        }
    }
    return nullptr;
}

static int64_t CountIdleAssetCoverAndMetadataPending(AppState& state) {
    const int coverKind = static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb);
    const int metadataKind = static_cast<int>(aura::BackfillJobKind::MetadataRefresh);
    return (int64_t)state.database.countBackfillPendingKind(coverKind) +
           (int64_t)state.database.countBackfillPendingKind(metadataKind);
}

static int64_t RefreshIdleAssetBackfillProgress(AppState& state) {
    const int64_t miniDone = (std::max)(
        state.idleAssetBackfillCompletedMini,
        state.waveformRebuildProgress - state.idleAssetBackfillStartedMiniProgress);
    state.idleAssetBackfillCompletedMini = (std::max)(int64_t{0}, miniDone);
    const int64_t pendingCover = state.database.isOpen()
        ? CountIdleAssetCoverAndMetadataPending(state)
        : state.idleAssetBackfillStartedCoverPending;
    state.idleAssetBackfillCompletedCover = (std::max)(
        state.idleAssetBackfillCompletedCover,
        state.idleAssetBackfillStartedCoverPending - pendingCover);
    return pendingCover;
}

static HarkenSearch::LibraryStatisticsResult QueryIdleAssetCounts(
    const std::string& path, const HarkenSearch::LibraryStatisticsWorker::CancelCheck& cancel) {
    HarkenSearch::LibraryStatisticsResult result;
    Database readOnly;
    if (cancel() || !readOnly.openReadOnly(path)) return result;
    auto* check = const_cast<HarkenSearch::LibraryStatisticsWorker::CancelCheck*>(&cancel);
    readOnly.setQueryProgressHandler(1000, [](void* p) {
        return (*static_cast<HarkenSearch::LibraryStatisticsWorker::CancelCheck*>(p))() ? 1 : 0;
    }, check);
    sqlite3_busy_handler(readOnly.db(), [](void* p, int attempts) {
        if (attempts >= 50 || (*static_cast<HarkenSearch::LibraryStatisticsWorker::CancelCheck*>(p))()) return 0;
        sqlite3_sleep(10); return 1;
    }, check);
    {
        DiagScopedTimer timer("Performance", "IdleAssetBackfill.CountWaveforms");
        result.missingWaveforms = readOnly.countFilesNeedingWaveformCache();
    }
    if (cancel() || sqlite3_errcode(readOnly.db()) != SQLITE_OK) return result;
    {
        DiagScopedTimer timer("Performance", "IdleAssetBackfill.CountCoverMetadata");
        result.pendingAssets = readOnly.countBackfillPendingKind(
            static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb));
        if (cancel() || sqlite3_errcode(readOnly.db()) != SQLITE_OK) return result;
        result.pendingAssets += readOnly.countBackfillPendingKind(
            static_cast<int>(aura::BackfillJobKind::MetadataRefresh));
    }
    result.success = !cancel() && sqlite3_errcode(readOnly.db()) == SQLITE_OK;
    return result;
}

static bool StartIdleAssetBackfill(AppState& state) {
    if (state.idleAssetBackfillActive || DescribeIdleAssetBackfillBlocker(state) != nullptr) return false;
    if (!state.idleAssetStatistics) {
        state.idleAssetStatistics = std::make_shared<HarkenSearch::LibraryStatisticsWorker>(QueryIdleAssetCounts);
    }
    state.idleAssetStatistics->SetDatabase(state.currentDbPathUtf8, state.backfillDbGeneration);
    if (!state.idleAssetStatistics->Request()) return false;
    state.idleAssetStatisticsDbPath = state.currentDbPathUtf8;
    state.idleAssetStatisticsDbGeneration = state.backfillDbGeneration;
    state.idleAssetStatisticsPending = true;
    return true;
}

static bool ApplyIdleAssetCounts(AppState& state, const HarkenSearch::LibraryStatisticsResult& counts) {
    if (!counts.success || state.idleAssetBackfillActive || DescribeIdleAssetBackfillBlocker(state)) return false;
    const int64_t miniPending = counts.missingWaveforms;
    const int64_t coverAndMetadataPending = counts.pendingAssets;
    if (miniPending <= 0 && coverAndMetadataPending <= 0) {
        state.lastInputTime = std::chrono::steady_clock::now();
        return false;
    }

    state.idleAssetBackfillDbPath = state.currentDbPathUtf8;
    state.idleAssetBackfillStartedMiniProgress = 0;
    state.idleAssetBackfillStartedMiniTotal = miniPending;
    state.idleAssetBackfillStartedCoverPending = coverAndMetadataPending;
    state.idleAssetBackfillCompletedMini = 0;
    state.idleAssetBackfillCompletedCover = 0;
    state.idleAssetBackfillOwnsBackfillPool = false;

    if (miniPending > 0) {
        StartIncrementalWaveformRebuild(state, miniPending);
        state.idleAssetBackfillStartedMiniProgress = state.waveformRebuildProgress;
    }
    if (coverAndMetadataPending > 0) {
        state.backfillQueue.refillFromDatabaseIfBelowWaterMark(&state.database, 128, 4096);
        aura::GlobalBackfillWorkerPool().start(
            state.backfillQueue.currentDbPath(),
            state.backfillQueue.currentGeneration(),
            &state.backfillQueue,
            1);
        state.idleAssetBackfillOwnsBackfillPool = true;
    }

    state.idleAssetBackfillActive =
        state.waveformRebuildActive || coverAndMetadataPending > 0;
    state.idleAssetBackfillNextProgressPollAt =
        std::chrono::steady_clock::time_point{};
    DIAG_SYSTEM_FMT("Backfill",
                    "IdleAssetBackfillStart: db=%s mini=%lld coverMetadata=%lld",
                    state.idleAssetBackfillDbPath.c_str(),
                    (long long)miniPending,
                    (long long)coverAndMetadataPending);
    return state.idleAssetBackfillActive;
}

static void StopIdleAssetBackfill(AppState& state, bool completed, bool interrupted) {
    if (!state.idleAssetBackfillActive && !completed) return;

    (void)RefreshIdleAssetBackfillProgress(state);

    if (!completed && state.waveformRebuildActive) {
        state.waveformRebuildCancel = true;
    }
    if (state.idleAssetBackfillOwnsBackfillPool) {
        aura::GlobalBackfillWorkerPool().stop();
        state.idleAssetBackfillOwnsBackfillPool = false;
    }
    state.idleAssetBackfillActive = false;
    state.idleAssetBackfillNextProgressPollAt =
        std::chrono::steady_clock::time_point{};
    ScheduleNextIdleAssetBackfillCheck(state, std::chrono::steady_clock::now());
    state.lastInputTime = std::chrono::steady_clock::now();
    DIAG_SYSTEM_FMT("Backfill",
                    "IdleAssetBackfillStop: completed=%d interrupted=%d mini=%lld coverMetadata=%lld db=%s",
                    completed ? 1 : 0,
                    interrupted ? 1 : 0,
                    (long long)state.idleAssetBackfillCompletedMini,
                    (long long)state.idleAssetBackfillCompletedCover,
                    state.idleAssetBackfillDbPath.c_str());
}

void PumpIdleAssetBackfill(AppState& state, bool userInteraction) {
    const auto now = std::chrono::steady_clock::now();
    const auto cancelPendingCheck = [&state] {
        if (state.idleAssetStatistics) state.idleAssetStatistics->SetDatabase("", -1);
        state.idleAssetStatisticsPending = false;
    };
    if (state.lastInputTime.time_since_epoch().count() == 0) {
        state.lastInputTime = now;
    }
    if (state.idleAssetBackfillNextCheckAt.time_since_epoch().count() == 0) {
        ScheduleNextIdleAssetBackfillCheck(state, now);
    }
    if (userInteraction) {
        cancelPendingCheck();
        state.lastInputTime = now;
        ScheduleNextIdleAssetBackfillCheck(state, now);
        if (state.idleAssetBackfillActive) {
            StopIdleAssetBackfill(state, false, true);
        }
        return;
    }

    if (!state.settings.idleAssetBackfillEnabled) {
        cancelPendingCheck();
        if (state.idleAssetBackfillActive) {
            StopIdleAssetBackfill(state, false, false);
        }
        state.idleAssetBackfillNextCheckAt =
            std::chrono::steady_clock::time_point{};
        state.idleAssetBackfillNextProgressPollAt =
            std::chrono::steady_clock::time_point{};
        return;
    }

    if (state.idleAssetStatisticsPending) {
        const bool stale = state.idleAssetStatisticsDbPath != state.currentDbPathUtf8 ||
            state.idleAssetStatisticsDbGeneration != state.backfillDbGeneration;
        if (stale || DescribeIdleAssetBackfillBlocker(state) != nullptr ||
            !HasIdleAssetBackfillDelayElapsed(now, state.lastInputTime, state.settings.idleAssetBackfillDelayMinutes)) {
            cancelPendingCheck();
            ScheduleNextIdleAssetBackfillCheck(state, now);
            return;
        }
        if (auto result = state.idleAssetStatistics->Poll()) {
            state.idleAssetStatisticsPending = false;
            ApplyIdleAssetCounts(state, *result);
            ScheduleNextIdleAssetBackfillCheck(state, now);
            DIAG_SYSTEM_FMT("Performance", "IdleAssetBackfill.AsyncResult success=%d mini=%lld assets=%lld workerMs=%.3f",
                result->success ? 1 : 0, (long long)result->missingWaveforms,
                (long long)result->pendingAssets, result->queryMilliseconds);
        }
        return;
    }

    if (state.idleAssetBackfillActive) {
        if (state.idleAssetBackfillDbPath != state.currentDbPathUtf8 ||
            DescribeIdleAssetBackfillBlocker(state) != nullptr) {
            StopIdleAssetBackfill(state, false, true);
            return;
        }

        if (state.idleAssetBackfillNextProgressPollAt.time_since_epoch().count() == 0) {
            ScheduleNextIdleAssetBackfillProgressPoll(state, now);
        }
        if (now < state.idleAssetBackfillNextProgressPollAt) return;
        ScheduleNextIdleAssetBackfillProgressPoll(state, now);
        const int64_t coverPending = RefreshIdleAssetBackfillProgress(state);
        const auto snapshot = state.backfillQueue.snapshot();
        if (!state.waveformRebuildActive && coverPending <= 0 && snapshot.inFlight <= 0) {
            StopIdleAssetBackfill(state, true, false);
        }
        return;
    }

    if (!state.database.isOpen()) {
        ScheduleNextIdleAssetBackfillCheck(state, now);
        return;
    }
    if (!IsIdleAssetBackfillCheckDue(now, state.idleAssetBackfillNextCheckAt)) return;
    ScheduleNextIdleAssetBackfillCheck(state, now);
    if (!HasIdleAssetBackfillDelayElapsed(
            now,
            state.lastInputTime,
            state.settings.idleAssetBackfillDelayMinutes)) {
        return;
    }
    if (const char* blocker = DescribeIdleAssetBackfillBlocker(state)) {
        DIAG_SYSTEM_FMT("Backfill",
                        "IdleAssetBackfillCheck: skipped reason=%s db=%s",
                        blocker,
                        state.currentDbPathUtf8.c_str());
        return;
    }
    StartIdleAssetBackfill(state);
}

bool StartFullWaveformRebuild(AppState& state) {
    if (state.waveformRebuildActive) return false;
    if (state.dbSwitchInProgress) {
        DIAG_SYSTEM_FMT("Database",
            "Waveform full rebuild skipped: DB switch in progress for DB: %s",
            state.currentDbPathUtf8.c_str());
        return false;
    }
    DIAG_SYSTEM_FMT("Database",
        "Waveform full rebuild scheduled for DB: %s",
    state.currentDbPathUtf8.c_str());
    state.clearPendingWaveforms();
    state.waveformWorker.cancelAllPending();
    // Do not synchronously delete/compact the whole waveform sidecar here.
    // At 1M+ rows that blocks the UI thread on the click path. Full rebuild
    // streams every audio file through the bounded rebuild cursor below and
    // overwrites cache rows as each worker result lands.
    state.waveformFailed.clear();
    state.waveformMiniCacheMiss.clear();
    const int64_t rebuildTotal = state.database.countAllFilesForWaveformRebuild();
    const int64_t detailTotal = state.database.countFilesEligibleForPersistentDetailCache();
    if (!StartWaveformRebuild(state, true, rebuildTotal, rebuildTotal, detailTotal)) return false;
    // Files that failed before are done last: a bad file on a failing disk
    // keeps the disk busy, and everything else should be finished by then.
    state.waveformRebuildKnownBadIds = state.database.getWaveformFailedFileIds();
    return true;
}

void MaybeStartAdaptiveMiniWaveformFormatUpgrade(AppState& state) {
    if (!state.adaptiveMiniWaveformFormatRebuildPending) return;
    if (!state.database.isOpen() || state.dbSwitchInProgress || state.waveformRebuildActive) return;
    aura::waveform_rebuild::DatabaseAdaptiveMiniFormatPreparationSource
        preparationSource(state.database);
    const auto preparation =
        aura::waveform_rebuild::PrepareAdaptiveMiniWaveformFormat(
            preparationSource,
            {state.adaptiveMiniWaveformFormatRebuildPending,
             state.adaptiveMiniWaveformFormatStampPending});
    state.adaptiveMiniWaveformFormatRebuildPending =
        preparation.state.rebuildPending;
    state.adaptiveMiniWaveformFormatStampPending =
        preparation.state.stampPending;
    if (preparation.decision == aura::waveform_rebuild::
            AdaptiveMiniFormatPreparationDecision::Disabled) {
        return;
    }

    DIAG_SYSTEM_FMT("Waveform",
                    "Adaptive mini format upgrade check: rebuildTotal=%lld db=%s",
                    (long long)preparation.rebuildTotal,
                    state.currentDbPathUtf8.c_str());

    if (preparation.decision == aura::waveform_rebuild::
            AdaptiveMiniFormatPreparationDecision::NoWork) {
        aura::waveform_rebuild::DatabaseAdaptiveMiniFormatStampPort stampPort(
            state.database);
        const auto finalization =
            aura::waveform_rebuild::FinalizeAdaptiveMiniWaveformFormat(
                stampPort,
                aura::waveform_rebuild::
                    AdaptiveMiniFormatFinalizationReason::NoWork,
                {state.adaptiveMiniWaveformFormatRebuildPending,
                 state.adaptiveMiniWaveformFormatStampPending});
        state.adaptiveMiniWaveformFormatRebuildPending =
            finalization.state.rebuildPending;
        state.adaptiveMiniWaveformFormatStampPending =
            finalization.state.stampPending;
        return;
    }

    const bool startSucceeded = StartWaveformRebuild(
        state,
        false,
        preparation.rebuildTotal,
        preparation.rebuildTotal,
        0);
    const auto activation =
        aura::waveform_rebuild::ActivateAdaptiveMiniWaveformRebuild(
            startSucceeded,
            {state.waveformRebuildMiniOnlyMode,
             g_waveformRebuildRuntimeState.incrementalMiniOnly(),
             state.adaptiveMiniWaveformFormatRebuildPending,
             state.adaptiveMiniWaveformFormatStampPending});
    if (activation.activated) {
        state.waveformRebuildMiniOnlyMode =
            activation.state.waveformRebuildMiniOnlyMode;
        g_waveformRebuildRuntimeState.setIncrementalMiniOnly(
            activation.state.incrementalMiniOnly);
        state.adaptiveMiniWaveformFormatRebuildPending =
            activation.state.rebuildPending;
        state.adaptiveMiniWaveformFormatStampPending =
            activation.state.stampPending;
        DIAG_SYSTEM_FMT("Waveform",
                        "Adaptive mini format upgrade rebuild started: total=%lld db=%s",
                        (long long)preparation.rebuildTotal,
                        state.currentDbPathUtf8.c_str());
    }
}
