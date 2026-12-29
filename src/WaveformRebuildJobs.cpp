// 补波形的逐帧推进：整库重建、扫描时的补录队列、选中文件和当前文件的重建。
// 函数体从 main.cpp 原样搬来；入口说明见 WaveformRebuildJobs.h。

#include "WaveformRebuildJobs.h"

#include "AdaptiveMiniWaveformFormatFinalization.h"
#include "AppState.h"
#include "AsyncWorker.h"
#include "AudioEngine.h"
#include "BackfillQueue.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "Localization.h"
#include "MainPathText.h"
#include "MemoryBudget.h"
#include "MiniWaveTextureCache.h"
#include "MiniWaveformPresentation.h"
#include "ModuleUI.h"
#include "ScanInterruption.h"
#include "ScanWaveformBackfillDrainWorkflow.h"
#include "SelectedWaveformRebuildQueue.h"
#include "SelectedWaveformRebuildWorkflow.h"
#include "Utils.h"
#include "WaveformRebuildBatchLifecycle.h"
#include "WaveformRebuildBatchSelector.h"
#include "WaveformRebuildCancellationRecoveryStateAdapter.h"
#include "WaveformRebuildControl.h"
#include "WaveformRebuildEta.h"
#include "WaveformRebuildFailurePersistence.h"
#include "WaveformRebuildPumpGate.h"
#include "WaveformRebuildRecordWorkflow.h"
#include "WaveformRebuildRequestSubmission.h"
#include "WindowsMain.h"

#include "imgui.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

aura::waveform_rebuild::WaveformRebuildRuntimeState
    g_waveformRebuildRuntimeState;

// --- Rebuild all waveform caches (streaming batch, avoids kMaxPendingWaveforms truncation) ---
static const int WAVEFORM_REBUILD_BATCH_SIZE = 500;
static const int WAVEFORM_REBUILD_PER_FRAME  = 4;
static const size_t WAVEFORM_REBUILD_QUEUE_THRESHOLD = 16;
aura::waveform_rebuild::SelectedWaveformRebuildWorkflow
    g_selectedWaveformRebuildWorkflow;

static void ClearWaveformUiCachesForPath(AppState& state, const std::string& filePath) {
    if (filePath.empty()) return;
    state.waveformCache.erase(filePath);
    if (state.memoryBudget)
        state.memoryBudget->unregisterEntry(MemoryBudget::CacheType::Waveform, filePath);
    state.waveformFailed.erase(filePath);
    state.removePendingWaveform(filePath);
    state.waveformMiniCacheMiss.erase(filePath);

    auto texIt = g_miniWaveTextureCache.find(filePath);
    if (texIt != g_miniWaveTextureCache.end()) {
        if (texIt->second.textureId != 0) {
            DeleteMiniWaveTexture(texIt->second.textureId);
        }
        g_miniWaveTextureCache.erase(texIt);
    }
}

void PumpWaveformRebuild(AppState& state) {
    if (!state.waveformRebuildActive) return;
    if (state.waveformRebuildCancel) {
        aura::waveform_rebuild::DatabaseAdaptiveMiniFormatStampPort stampPort(
            state.database);
        aura::waveform_rebuild::
            WaveformRebuildCancellationRecoveryStateAdapter recoveryAdapter(
                state, g_waveformRebuildRuntimeState);
        recoveryAdapter.recover(
            stampPort,
            {state.adaptiveMiniWaveformFormatRebuildPending,
             state.adaptiveMiniWaveformFormatStampPending});
        return;
    }
    const int capacityWorkerPending = state.waveformWorker.pendingCount();
    // The list's own queue holds visible rows waiting to read their stored
    // minis while the rebuild runs; those reads use the worker's lookup lane
    // and must not slow the rebuild down, so they are not counted here.
    const auto capacityGate =
        aura::waveform_rebuild::EvaluateWaveformRebuildCapacityGate(
            {0,
             0,
             (size_t)capacityWorkerPending,
             WAVEFORM_REBUILD_QUEUE_THRESHOLD});
    size_t pending = capacityGate.pending;
    if (capacityGate.wait) return;

    aura::waveform_rebuild::WaveformRebuildBatchGateInput batchGateInput{
        state.waveformRebuildBatchIdx,
        state.waveformRebuildBatch.size(),
        state.waveformRebuildProgress,
        state.waveformRebuildOffset,
        0};
    if (aura::waveform_rebuild::
            ShouldSampleWaveformRebuildDrain(batchGateInput)) {
        // Wait only for the worker thread queue to drain before fetching next batch.
        // UI browsing queues (urgent/normal) are continuously replenished by the
        // file list renderer and must NOT block rebuild completion.
        // A file finished after this frame took the worker's results is not
        // done for the rebuild until its result has been read.
        batchGateInput.workerPending =
            (size_t)state.waveformWorker.pendingCount() +
            (size_t)state.waveformWorker.undeliveredResultCount();
    }
    const auto batchGate =
        aura::waveform_rebuild::EvaluateWaveformRebuildBatchGate(batchGateInput);
    if (batchGate == aura::waveform_rebuild::
            WaveformRebuildBatchGateDecision::WaitForDrain) return;
    if (batchGate == aura::waveform_rebuild::
            WaveformRebuildBatchGateDecision::LoadBatch) {
        aura::waveform_rebuild::DatabaseWaveformRebuildBatchSource source(state.database);
        aura::waveform_rebuild::DatabaseAdaptiveMiniFormatStampPort stampPort(
            state.database);
        auto lifecycle =
            aura::waveform_rebuild::LoadWaveformRebuildBatchLifecycle(
            source,
            stampPort,
            state.waveformRebuildQueuedIds,
            {{state.waveformRebuildFullMode,
              g_waveformRebuildRuntimeState.incrementalMiniOnly(),
              WAVEFORM_REBUILD_BATCH_SIZE,
              state.waveformRebuildOffset},
             {state.adaptiveMiniWaveformFormatRebuildPending,
              state.adaptiveMiniWaveformFormatStampPending}});
        state.waveformRebuildBatch = std::move(lifecycle.records);
        g_waveformRebuildRuntimeState.setBatchMiniOnly(
            lifecycle.batchMiniOnly);
        state.waveformRebuildBatchIdx = lifecycle.batchIndex;
        state.adaptiveMiniWaveformFormatRebuildPending =
            lifecycle.finalization.state.rebuildPending;
        state.adaptiveMiniWaveformFormatStampPending =
            lifecycle.finalization.state.stampPending;
        if (lifecycle.decision == aura::waveform_rebuild::
                WaveformRebuildBatchLifecycleDecision::RebuildCompleted &&
            !state.waveformRebuildDeferred.empty()) {
            // Every other file is done; now the ones held back as known bad.
            DIAG_SYSTEM_FMT("Waveform",
                            "Waveform rebuild deferred pass: files=%zu",
                            state.waveformRebuildDeferred.size());
            state.waveformRebuildBatch = std::move(state.waveformRebuildDeferred);
            state.waveformRebuildDeferred.clear();
            state.waveformRebuildKnownBadIds.clear();
            state.waveformRebuildBatchIdx = 0;
        } else if (lifecycle.decision == aura::waveform_rebuild::
                WaveformRebuildBatchLifecycleDecision::RebuildCompleted) {
            if (lifecycle.finalization.stampAttempted) {
                DIAG_SYSTEM_FMT("Waveform",
                                "Adaptive mini format upgrade stamp: ok=%d db=%s",
                                lifecycle.finalization.stampSucceeded ? 1 : 0,
                                state.currentDbPathUtf8.c_str());
            }
            const double rebuildSeconds = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - state.waveformRebuildStartedAt).count();
            DIAG_SYSTEM_FMT("Database",
                "Waveform rebuild complete: mode=%s total=%lld progress=%lld skipped=%d failed=%d seconds=%.1f perMinute=%.1f",
                state.waveformRebuildFullMode ? "full" : "incremental",
                (long long)state.waveformRebuildTotal,
                (long long)state.waveformRebuildProgress,
                state.waveformRebuildSkipped,
                state.waveformRebuildFailed,
                rebuildSeconds,
                aura::waveform_rebuild::EstimateWaveformRebuildPace(
                    state.waveformRebuildProgress, state.waveformRebuildTotal, rebuildSeconds).filesPerMinute);
            g_waveformRebuildRuntimeState.Complete(state);
            return;
        }
    }
    aura::waveform_rebuild::DatabaseWaveformRebuildFailureSink failureSink(
        state.database);
    aura::waveform_rebuild::WaveformWorkerRebuildSubmissionPort submissionPort(
        state.waveformWorker);
    for (int n = 0; n < WAVEFORM_REBUILD_PER_FRAME &&
                    pending < WAVEFORM_REBUILD_QUEUE_THRESHOLD &&
                    state.waveformRebuildBatchIdx < (int)state.waveformRebuildBatch.size(); n++) {
        const auto recordResult =
            aura::waveform_rebuild::ProcessNextWaveformRebuildRecord(
                failureSink,
                submissionPort,
                state.waveformRebuildQueuedIds,
                state.waveformFailed,
                {state.waveformRebuildBatch,
                 {state.waveformRebuildBatchIdx,
                  state.waveformRebuildOffset,
                  state.waveformRebuildProgress,
                  state.waveformRebuildFailed,
                  state.waveformRebuildSkipped,
                  pending},
                 state.waveformRebuildFullMode,
                 g_waveformRebuildRuntimeState.incrementalMiniOnly(),
                 g_waveformRebuildRuntimeState.batchMiniOnly(),
                 &state.waveformRebuildKnownBadIds,
                 &state.waveformRebuildDeferred});
        state.waveformRebuildBatchIdx = recordResult.state.batchIndex;
        state.waveformRebuildOffset = recordResult.state.offset;
        state.waveformRebuildProgress = recordResult.state.progress;
        state.waveformRebuildFailed = recordResult.state.failed;
        state.waveformRebuildSkipped = recordResult.state.skipped;
        pending = recordResult.state.pending;
    }
    const auto paceNow = std::chrono::steady_clock::now();
    if (paceNow - state.waveformRebuildPaceLoggedAt >= std::chrono::seconds(30)) {
        state.waveformRebuildPaceLoggedAt = paceNow;
        const auto pace = aura::waveform_rebuild::EstimateWaveformRebuildPace(
            state.waveformRebuildProgress, state.waveformRebuildTotal,
            std::chrono::duration<double>(paceNow - state.waveformRebuildStartedAt).count());
        DIAG_SYSTEM_FMT("Waveform",
            "Waveform rebuild pace: done=%lld total=%lld failed=%d heldBack=%zu perMinute=%.1f remainingSeconds=%.0f",
            (long long)state.waveformRebuildProgress,
            (long long)state.waveformRebuildTotal,
            state.waveformRebuildFailed,
            state.waveformRebuildDeferred.size(),
            pace.filesPerMinute,
            pace.remainingSeconds.value_or(-1.0));
    }
}

class AppScanWaveformBackfillDrainPorts final
    : public aura::backfill::ScanWaveformBackfillObservationPort,
      public aura::backfill::ScanWaveformBackfillQueuePort,
      public aura::backfill::ScanWaveformBackfillRecordPort,
      public aura::backfill::ScanWaveformBackfillSubmissionPort {
public:
    explicit AppScanWaveformBackfillDrainPorts(AppState& state)
        : state_(state) {}

    bool admissionScanning() const override {
        return state_.isScanning.load(std::memory_order_acquire);
    }
    bool batchScanning() const override {
        return state_.isScanning.load();
    }
    bool reconcileScanRunning() const override {
        return state_.database.isReconcileScanRunning();
    }
    std::size_t urgentPending() const override {
        return state_.waveformUrgentPending.size();
    }
    std::size_t normalPending() const override {
        return state_.waveformNormalPending.size();
    }
    std::size_t workerPending() const override {
        return static_cast<std::size_t>(state_.waveformWorker.pendingCount());
    }

    int queuedWaveformCount() const override {
        return state_.backfillQueue.snapshot().byKind[
            static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)];
    }
    bool tryDequeueWaveform(aura::BackfillJob& job) override {
        return state_.backfillQueue.tryDequeueKind(
            aura::BackfillJobKind::WaveformL1Overview, job);
    }
    void reportOutcome(
        const aura::BackfillJob& job,
        aura::BackfillCompletionOutcome outcome) override {
        state_.backfillQueue.reportOutcome(job, outcome);
    }
    aura::BackfillItemState itemState(
        std::int64_t fileId,
        aura::BackfillJobKind kind) const override {
        return state_.backfillQueue.itemState(fileId, kind);
    }

    std::vector<aura::backfill::ScanWaveformBackfillRecordRef> loadByIds(
        const std::vector<std::int64_t>& ids) override {
        const auto loaded = state_.database.getFilesByIds(ids);
        std::vector<aura::backfill::ScanWaveformBackfillRecordRef> records;
        records.reserve(loaded.size());
        for (const auto& record : loaded) {
            records.push_back({record.id, record.filePath});
        }
        return records;
    }
    bool markForegroundMiniFailed(
        std::int64_t sessionId,
        std::int64_t fileId,
        const char* reason) override {
        return state_.database.markScanForegroundMiniTerminal(
            sessionId,
            fileId,
            ScanForegroundTerminalState::Failed,
            reason);
    }
    void clearPending(
        std::int64_t fileId,
        aura::BackfillJobKind kind) override {
        state_.database.clearBackfillPending(
            fileId, static_cast<int>(kind));
    }
    bool submit(
        const std::string& filePath,
        const aura::BackfillJob& job) override {
        return state_.waveformWorker.submitBackfillDetailRequest(filePath, job);
    }

private:
    AppState& state_;
};

// Scan drain ownership is split in two places:
// - The scan drain dequeues BackfillQueue jobs and submits them to the
//   waveform worker. Jobs waiting in the worker request queue are still
//   counted as in-flight by BackfillQueue.
// - The waveform worker is stopped at every scan start / DB switch. Before
//   this card it silently dropped those queued backfill requests, so their
//   in-flight entries survived forever and the next scans preserved them.
// These helpers return such jobs to the durable pending set. Only a stopped
// scan reclaims ordinary queued requests; active background scanning keeps
// its queue.
static void ReleaseReclaimedBackfillJobs(AppState& state,
                                         std::vector<aura::BackfillJob>& jobs,
                                         const char* reason) {
    if (jobs.empty()) return;
    for (const auto& job : jobs) {
        state.backfillQueue.releaseInFlight(job);
    }
    DIAG_SYSTEM_FMT("Backfill",
                    "BackfillOwnershipReturned: reason=%s count=%zu",
                    reason, jobs.size());
}

static void ReclaimStoppedBackfillRequests(AppState& state) {
    std::vector<aura::BackfillJob> reclaimed;
    if (state.waveformWorker.takeStoppedBackfillJobs(reclaimed) <= 0) return;
    ReleaseReclaimedBackfillJobs(state, reclaimed, "worker_stopped");
}

static void ReclaimIdleScanDrainBackfillRequests(AppState& state) {
    std::vector<aura::BackfillJob> reclaimed;
    if (state.waveformWorker.reclaimQueuedBackfillJobs(reclaimed) <= 0) return;
    ReleaseReclaimedBackfillJobs(state, reclaimed, "scan_stopped");
}

void PumpScanWaveformBackfillQueue(AppState& state) {
    // The worker may have been stopped while this frame was queued; take its
    // dropped backfill jobs before any early return so nothing remains in the
    // ledger without an owner.
    ReclaimStoppedBackfillRequests(state);
    if (!state.database.isOpen()) return;
    if (state.waveformRebuildActive) return;
    const bool foregroundCompletionActive =
        state.scanCompletionPending.load(std::memory_order_acquire);
    // 暂停/取消后不再从扫描排空里取新任务；先把已取出、尚未开始的任务交回队列，
    // 让「在途」只反映真正在执行的任务。
    const bool scanStopped = state.scanStopDisposition.load(
        std::memory_order_acquire) != HarkenSearch::ScanStopDisposition::None;
    if (scanStopped) {
        ReclaimIdleScanDrainBackfillRequests(state);
        return;
    }
    // Automatic L1 waveform backfill is disabled by default. Product
    // semantics: only current-file playback, explicit rebuild, or scan-time
    // cache actions may decode uncached source audio.
    bool autoBackfillEnabled = false;
#ifdef _WIN32
    char* autoBackfill = nullptr;
    size_t autoBackfillLen = 0;
    if (_dupenv_s(&autoBackfill, &autoBackfillLen, "AURA_ENABLE_WAVEFORM_BACKFILL_DRAIN") == 0 &&
        autoBackfill && std::strcmp(autoBackfill, "1") == 0) {
        autoBackfillEnabled = true;
    }
    if (autoBackfill) free(autoBackfill);
#else
    const char* autoBackfill = std::getenv("AURA_ENABLE_WAVEFORM_BACKFILL_DRAIN");
    autoBackfillEnabled = autoBackfill && std::strcmp(autoBackfill, "1") == 0;
#endif
    AppScanWaveformBackfillDrainPorts ports(state);
    aura::backfill::DrainScanWaveformBackfillQueue(
        ports,
        ports,
        ports,
        ports,
        {foregroundCompletionActive, autoBackfillEnabled});
}

// Rebuild waveforms for selected files
void RebuildWaveformsForSelected(AppState& state, const std::vector<AudioRecord>& records) {
    std::vector<SelectedWaveformRebuildItem> items;
    items.reserve(records.size());

    for (const auto& record : records) {
        if (record.filePath.empty()) continue;
        SelectedWaveformRebuildItem item;
        item.id = record.id;
        item.filePath = record.filePath;
        items.push_back(std::move(item));
    }

    g_selectedWaveformRebuildWorkflow.start(items);

    const int rebuildThreads = 2;
    state.waveformWorker.start(&state.database, rebuildThreads);
    state.waveformWorker.ensureThreadCount(rebuildThreads);

    DIAG_SYSTEM_FMT("Waveform",
        "Manual rebuild selected waveforms queued: count=%d unique=%zu",
        (int)records.size(),
        g_selectedWaveformRebuildWorkflow.remaining());
}

void ShowCurrentFileWaveformRebuildToast(AppState& state) {
    const auto life = g_selectedWaveformRebuildWorkflow.lifecycle();
    switch (life.state) {
        case aura::waveform_rebuild::SelectedWaveformRebuildLifecycle::Running:
            state.loadErrorToast = u8"正在重建当前文件波形";
            state.loadErrorToastUntil = ImGui::GetTime() + 8.0;
            break;
        case aura::waveform_rebuild::SelectedWaveformRebuildLifecycle::Completed:
            state.loadErrorToast = L(Wf_RebuildDone);
            state.loadErrorToastUntil = ImGui::GetTime() + 4.0;
            break;
        case aura::waveform_rebuild::SelectedWaveformRebuildLifecycle::Failed:
            state.loadErrorToast = life.message == "missing"
                ? L(Wave_RebuildMissing)
                : L(Wave_RebuildFailed);
            state.loadErrorToastUntil = ImGui::GetTime() + 4.0;
            break;
        case aura::waveform_rebuild::SelectedWaveformRebuildLifecycle::Cancelled:
            state.loadErrorToast = L(Wave_RebuildCancelled);
            state.loadErrorToastUntil = ImGui::GetTime() + 3.0;
            break;
        default:
            break;
    }
}

void RebuildCurrentFileMainWaveform(AppState& state) {
    if (!state.database.isOpen()) return;
    if (!state.audioEngine.isLoaded()) return;

    const std::string loadedPath = state.audioEngine.getLoadedFilePath();
    if (loadedPath.empty()) return;

    SelectedWaveformRebuildItem item;
    item.id = state.currentFileId;
    item.filePath = loadedPath;
    const auto decision = g_selectedWaveformRebuildWorkflow.queueCurrentFile(
        item,
        PathExistsUtf8(loadedPath));
    if (decision ==
        aura::waveform_rebuild::SelectedWaveformRebuildQueueDecision::Queued) {
        const int rebuildThreads = 2;
        state.waveformWorker.start(&state.database, rebuildThreads);
        state.waveformWorker.ensureThreadCount(rebuildThreads);
        DIAG_SYSTEM_FMT(
            "Waveform",
            "Manual rebuild current file waveform queued: %s",
            loadedPath.c_str());
    }
    ShowCurrentFileWaveformRebuildToast(state);
}

void RecordWaveformRebuildFailure(AppState& state, const WaveformResult& result) {
    g_waveformRebuildRuntimeState.RecordFailure(state, result);
}

void ObserveWaveformRebuildWorkerResult(AppState& state, const WaveformResult& res) {
    if (!res.metersOnlyMerge &&
        res.errorCode != "mini_cache_miss_no_decode" &&
        res.errorCode != "deferred_scan_db_write" &&
        g_selectedWaveformRebuildWorkflow.observeWorkerResult(
            res.filePath, res.success, res.errorCode)) {
        ShowCurrentFileWaveformRebuildToast(state);
    }
}

void ShutdownSelectedWaveformRebuild() {
    g_selectedWaveformRebuildWorkflow.shutdown();
}

class AppSelectedWaveformRebuildPorts final
    : public aura::waveform_rebuild::SelectedWaveformRebuildStoragePort,
      public aura::waveform_rebuild::SelectedWaveformRebuildEffectsPort {
public:
    explicit AppSelectedWaveformRebuildPorts(AppState& state) : state_(state) {}

    bool beginTransaction() override {
        return state_.database.beginTransaction();
    }
    bool clearWaveformCacheByPath(const std::string& filePath) override {
        return state_.database.clearWaveformCacheByPath(filePath);
    }
    bool commitTransaction() override {
        return state_.database.commitTransaction();
    }
    void rollbackTransaction() override {
        state_.database.rollbackTransaction();
    }
    bool miniOnlyPolicy() const override {
        return state_.database.getWaveformCacheMode() ==
               WaveformCachePolicy::Mode::MiniOnly;
    }

    std::string loadedFilePath() const override {
        return state_.audioEngine.isLoaded()
            ? state_.audioEngine.getLoadedFilePath()
            : std::string();
    }
    void clearWaveformUiCachesForPath(const std::string& filePath) override {
        ClearWaveformUiCachesForPath(state_, filePath);
    }
    void addPendingWaveform(
        const std::string& filePath,
        bool detail) override {
        state_.addPendingWaveform(filePath, detail);
    }
    bool isLoadedItem(
        const SelectedWaveformRebuildItem& item,
        const std::string& loadedPath) const override {
        return (item.id > 0 && item.id == state_.currentFileId) ||
               NormalizePathForWaveformCompare(item.filePath) ==
                   NormalizePathForWaveformCompare(loadedPath);
    }
    void forceLoadedItem(const SelectedWaveformRebuildItem&) override {
        state_.pendingDetailFilePath.clear();
        state_.pendingDetailTime = 0.0;
        state_.pendingDetailPeaks = 0;
        state_.audioEngine.clearCurrentWaveformVisual();
        state_.audioEngine.forceRegenerateWaveform(
            AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
    }
    void reportTransactionCommitFailure() override {
        DIAG_SYSTEM(
            "Waveform",
            "Manual rebuild selected waveforms: transaction commit failed");
    }
    void reportForcedCurrent(
        const SelectedWaveformRebuildItem& item) override {
        DIAG_SYSTEM_FMT(
            "Waveform",
            "Manual rebuild selected current waveform forced: id=%lld path=%s",
            (long long)item.id,
            item.filePath.c_str());
    }
    void reportCompleted(
        const aura::waveform_rebuild::SelectedWaveformRebuildStats& stats)
        override {
        DIAG_SYSTEM_FMT(
            "Waveform",
            "Manual rebuild selected waveforms complete: cleared=%d queued=%d pending=%d",
            stats.cleared,
            stats.queued,
            stats.pending);
    }

private:
    AppState& state_;
};

void PumpSelectedWaveformRebuild(AppState& state) {
    if (!g_selectedWaveformRebuildWorkflow.active()) return;
    if (state.waveformRebuildActive) return;

    AppSelectedWaveformRebuildPorts ports(state);
    aura::waveform_rebuild::WaveformWorkerRebuildSubmissionPort submissionPort(
        state.waveformWorker);
    g_selectedWaveformRebuildWorkflow.pump(
        ports,
        ports,
        submissionPort,
        {false, state.database.isOpen()});
}
