// 扫描后首屏是否已经可用（主波形、小波形、封面），整次扫描是否真正结束，以及对应的提示。
// 函数体从 main.cpp 原样搬来；入口说明见 ScanCompletionStatus.h。

#include "ScanCompletionStatus.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "BackfillQueue.h"
#include "BackfillWorkerPool.h"
#include "BackgroundIoPolicy.h"
#include "CoverCachedKeyItemBuilder.h"
#include "CoverModule.h"
#include "CoverWallFailureCooldownPolicy.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "Localization.h"
#include "MainPathText.h"
#include "MiniWaveTextureCache.h"
#include "ScanInterruption.h"
#include "Theme.h"
#include "ThemeModuleColors.h"
#include "WindowsMain.h"

#include "imgui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using aura::cover_wall::BuildCoverWallItemsFromCachedKeys;
using aura::cover_wall::SanitizeCoverWallItemsForCache;

std::string GetReadyToWorkCurrentMainWavePath(const AppState& state,
                                                     const std::string& folderPathScope) {
    if (state.currentFileId <= 0) return {};

    const std::string loadedPath = state.audioEngine.getLoadedFilePath();
    if (loadedPath.empty()) return {};
    if (!folderPathScope.empty() &&
        !IsFileUnderFolderForCacheClear(loadedPath, folderPathScope)) {
        return {};
    }
    return loadedPath;
}

bool HasUsableReadyToWorkMainWaveform(const AppState& state,
                                             const std::string& expectedPath) {
    if (expectedPath.empty()) return true;

    auto waveform = state.audioEngine.getWaveformData();
    if (!waveform ||
        !waveform->isReady ||
        waveform->isFallbackPlaceholder ||
        waveform->peaks.empty()) {
        return false;
    }

    const std::string expectedNorm = NormalizePathForWaveformCompare(expectedPath);
    const std::string waveformNorm = NormalizePathForWaveformCompare(waveform->filePath);
    if (expectedNorm.empty() || waveformNorm.empty() || expectedNorm != waveformNorm) {
        return false;
    }

    const int channelCount = (std::max)(1, waveform->numChannels);
    const int completedPeaks = waveform->completedPeaks > 0
        ? waveform->completedPeaks
        : (int)(waveform->peaks.size() / (size_t)channelCount);
    constexpr int kMinUsableMainWavePeaks = 1024;
    return completedPeaks >= kMinUsableMainWavePeaks ||
           !state.audioEngine.isWaveformDetailPending();
}

static int CountReadyToWorkCoverPendingRows(Database& db,
                                            const std::string& folderPathScope) {
    const int coverKind = static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb);
    return folderPathScope.empty()
        ? db.countBackfillPendingKind(coverKind)
        : db.countBackfillPendingKindInFolder(coverKind, folderPathScope);
}

static bool HasOutstandingReadyToWorkCoverPostProcess(AppState& state,
                                                      const std::string& folderPathScope) {
    if (!state.database.isOpen()) return false;
    return CountReadyToWorkCoverPendingRows(state.database, folderPathScope) > 0 ||
           state.database.isCoverPostProcessRunning() ||
           state.database.hasPendingPostProcessCoverRefresh();
}

static bool HasPendingReadyToWorkSearchRefresh(const AppState& state) {
    return state.needsDatabaseRefresh ||
           state.asyncSearchInProgress ||
           state.pendingSearchRequestId != 0 ||
           state.pendingFacetRequestId != 0;
}

static bool HasPendingReadyToWorkCoverSourceRefresh(const AppState& state) {
    if (HasPendingReadyToWorkSearchRefresh(state)) {
        return true;
    }

    return state.coverWallDisplayRefreshRequested ||
           state.coverWallDatabaseInvalidationRequested ||
           state.needsCoverWallReload ||
           state.coverWall.loading ||
           state.coverWall.preloadInFlight ||
           state.coverWall.entriesInFlight ||
           state.coverWall.foldersInFlight ||
           (!state.coverWall.loaded &&
            (!state.coverWall.items.empty() ||
             !state.searchResults.empty() ||
             !state.coverWall.preloadFullList.empty()));
}

static bool HasOutstandingReadyToWorkMiniWavePresentation(
    AppState& state,
    const std::string& folderPathScope) {
    if (HasPendingReadyToWorkSearchRefresh(state)) {
        return true;
    }

    constexpr size_t kReadyToWorkMiniRows = 24;
    constexpr int kReadyMiniWidth = 220;
    constexpr int kReadyMiniHeight = 20;
    const uint64_t frame = (uint64_t)ImGui::GetFrameCount();

    size_t considered = 0;
    for (const auto& record : state.searchResults) {
        if (record.filePath.empty()) continue;
        if (!folderPathScope.empty() &&
            !IsFileUnderFolderForCacheClear(record.filePath, folderPathScope)) {
            continue;
        }

        ++considered;
        if (state.waveformFailed.count(record.filePath) > 0 ||
            state.waveformMiniCacheMiss.count(record.filePath) > 0) {
            if (considered >= kReadyToWorkMiniRows) break;
            continue;
        }

        auto cacheIt = state.waveformCache.find(record.filePath);
        if (cacheIt == state.waveformCache.end() || !cacheIt->second.isReady) {
            state.addPendingWaveform(record.filePath, true);
            return true;
        }

        if (!HasCompatibleMiniWaveTexture(
                record.filePath,
                kReadyMiniWidth,
                kReadyMiniHeight,
                frame)) {
            g_pendingMiniWaveTextureScheduler.scheduleFrontCoalescedByPath(
                record.filePath,
                kReadyMiniWidth,
                kReadyMiniHeight);
            g_pendingMiniWaveTextureScheduler.trimBackExcess(
                kMaxPendingMiniWaveTextures);
            return true;
        }

        if (considered >= kReadyToWorkMiniRows) break;
    }

    return false;
}

void RecomputeScanReadyToWorkCoverPending(AppState& state) {
    std::lock_guard<std::recursive_mutex> lk(state.scanReadyToWorkMutex);
    state.scanReadyToWorkCoversPending =
        state.scanReadyToWorkCoverPostProcessPending ||
        state.scanReadyToWorkCoverFirstScreenPending;
}

static void EnsureReadyToWorkFirstScreenCoverCandidates(AppState& state) {
    std::lock_guard<std::recursive_mutex> lk(state.scanReadyToWorkMutex);
    if (!state.scanReadyToWorkCoverFirstScreenPending) return;
    if (!state.coverWall.preloadFirstPage.empty()) return;

    constexpr size_t kCandidateSourceRows = 128;
    constexpr size_t kFirstScreenCandidateCount = 24;

    if (!state.searchResults.empty()) {
        std::vector<AudioRecord> candidateResults;
        candidateResults.reserve((std::min)(state.searchResults.size(), kCandidateSourceRows));
        for (size_t i = 0; i < state.searchResults.size() && i < kCandidateSourceRows; ++i) {
            candidateResults.push_back(state.searchResults[i]);
        }
        BuildCoverWallItemsFromCachedKeys(candidateResults, state.coverWall.preloadFirstPage);
        SanitizeCoverWallItemsForCache(state.coverWall.preloadFirstPage);
        if (state.coverWall.preloadFirstPage.size() > kFirstScreenCandidateCount) {
            state.coverWall.preloadFirstPage.resize(kFirstScreenCandidateCount);
        }
        return;
    }

    if (!state.coverWall.preloadFullList.empty()) {
        const size_t count = (std::min)(state.coverWall.preloadFullList.size(), kFirstScreenCandidateCount);
        state.coverWall.preloadFirstPage.assign(
            state.coverWall.preloadFullList.begin(),
            state.coverWall.preloadFullList.begin() + count);
    }
}

void PumpScanReadyToWorkFirstScreenCovers(AppState& state) {
    std::lock_guard<std::recursive_mutex> lk(state.scanReadyToWorkMutex);
    if (!state.scanReadyToWorkCoverFirstScreenPending) return;
    EnsureReadyToWorkFirstScreenCoverCandidates(state);

    auto& candidates = state.coverWall.preloadFirstPage;
    if (candidates.empty()) {
        if (HasPendingReadyToWorkCoverSourceRefresh(state)) {
            return;
        }
        state.scanReadyToWorkCoverFirstScreenPending = false;
        state.scanReadyToWorkCoverFirstScreenCursor = 0;
        RecomputeScanReadyToWorkCoverPending(state);
        return;
    }

    const double now = ImGui::GetTime();
    ImGuiIO& io = ImGui::GetIO();
    BackgroundIoContext bgIo;
    bgIo.coverWallPriorityMode = false;
    bgIo.playing = state.audioEngine.isPlaying();
    bgIo.waveformRebuildActive = state.waveformRebuildActive;
    bgIo.scanning = state.isScanning.load(std::memory_order_acquire);
    bgIo.dbSwitchInProgress = state.dbSwitchInProgress;
    bgIo.dbSwitchSettling = state.dbSwitchSettleFramesRemaining > 0;
    bgIo.loadFilePending = state.audioEngine.isLoadFilePending();
    bgIo.detailPending = state.audioEngine.isWaveformDetailPending();
    bgIo.detailDeferring = !state.pendingDetailFilePath.empty();
    bgIo.modeSwitchCoolingDown = state.lastProductModeSwitchTime > 0.0 &&
        (now - state.lastProductModeSwitchTime) < 2.5;
    bgIo.mouseIdle = std::abs(io.MouseDelta.x) <= 0.0f && std::abs(io.MouseDelta.y) <= 0.0f &&
                     !ImGui::IsAnyMouseDown();
    bgIo.userActive = ImGui::IsAnyMouseDown();
    bgIo.coverWarmup = true;
    if (state.lastSelectionOrLoadTime > 0.0) {
        bgIo.secondsSinceSelectionOrLoad = now - state.lastSelectionOrLoadTime;
    }
    const auto coverBudget = ResolveCoverWallBackgroundBudget(bgIo);
    if (coverBudget.maxTextureUploads > 0) {
        CoverModule::PumpCoverTextureUploads(coverBudget.maxTextureUploads,
                                             coverBudget.budgetMicroseconds);
    }
    if (!coverBudget.allowBackgroundRequests) return;

    const uint64_t frame = (uint64_t)ImGui::GetFrameCount();
    if (state.coverWall.failedTexCache.size() > 4096) {
        state.coverWall.failedTexCache.clear();
    }

    size_t readyCount = 0;
    for (const auto& item : candidates) {
        if (aura::cover_wall::ReadyToWorkCandidateSatisfied(
                state.coverWall,
                item,
                frame,
                now)) {
            ++readyCount;
        }
    }
    if (readyCount >= candidates.size()) {
        state.scanReadyToWorkCoverFirstScreenPending = false;
        state.scanReadyToWorkCoverFirstScreenCursor = 0;
        RecomputeScanReadyToWorkCoverPending(state);
        DIAG_SYSTEM_FMT("Scan",
                        "ReadyToWorkCoverFirstScreenSatisfied: db=%s ready=%zu",
                        state.scanReadyToWorkDbPath.c_str(),
                        readyCount);
        return;
    }

    if (state.scanReadyToWorkCoverFirstScreenCursor >= candidates.size()) {
        state.scanReadyToWorkCoverFirstScreenCursor = 0;
    }
    const size_t startCursor = state.scanReadyToWorkCoverFirstScreenCursor;
    const int maxRequests = (std::max)(0, coverBudget.maxRequestsPerFrame);
    int requests = 0;
    for (size_t step = 0;
         step < candidates.size() && requests < maxRequests;
         ++step) {
        const size_t idx = (startCursor + step) % candidates.size();
        const auto& item = candidates[idx];
        if (aura::cover_wall::ReadyToWorkCandidateSatisfied(
                state.coverWall,
                item,
                frame,
                now)) {
            continue;
        }
        CoverModule::TextureHandle tex;
        const bool ok = CoverModule::GetCoverTextureByKey(item, tex, false);
        requests++;
        if (tex.textureId != 0) {
            state.coverWall.texCache[item.key] = {
                tex.textureId,
                tex.width,
                tex.height,
                frame,
                state.coverWall.nonCoverTextureEpoch
            };
            aura::cover_wall::RecordSuccess(state.coverWall, item.key);
        } else if (!ok && aura::cover_wall::ShouldRecordConfirmedFailure(item)) {
            aura::cover_wall::RecordFailure(state.coverWall, item.key, frame, now);
        }
        state.scanReadyToWorkCoverFirstScreenCursor = (idx + 1) % candidates.size();
    }
}

bool WaitForScanWaveformBackfillCompletion(AppState& state,
                                                  Database& scanDb,
                                                  uint64_t scanGeneration,
                                                  const std::shared_ptr<std::atomic<bool>>& scanCancelToken,
                                                  int scanTotal,
                                                  const std::string& folderPathScope,
                                                  int64_t maxWaitMs) {
    const int waveformKind = static_cast<int>(aura::BackfillJobKind::WaveformL1Overview);
    const bool scopedDrain = !folderPathScope.empty();
    int lastPendingRows = -1;
    int waveformCacheTotal = 0;
    const auto started = std::chrono::steady_clock::now();
    auto lastProgressAt = started;

    while (state.isScanTaskCurrent(scanGeneration) &&
           !state.isScanTaskCancelled(scanGeneration, scanCancelToken)) {
        const auto now = std::chrono::steady_clock::now();
        const int fixedCompletedPending = scanDb.fixCompletedPendingWaveformStates();
        if (fixedCompletedPending > 0) {
            DIAG_SYSTEM_FMT("Scan",
                            "WaveformCachePendingFixedDone: count=%d scanTotal=%d",
                            fixedCompletedPending,
                            scanTotal);
        }
        const int pendingRows = scopedDrain
            ? scanDb.countBackfillPendingKindInFolder(waveformKind, folderPathScope)
            : scanDb.countBackfillPendingKind(waveformKind);
        if (waveformCacheTotal <= 0) {
            waveformCacheTotal = std::max(1, pendingRows);
            if (state.isScanTaskCurrent(scanGeneration)) {
                state.scanPhase.store(AppState::ScanPhase::WaveformCache);
                state.scanProgress = 0;
                state.scanTotal = waveformCacheTotal;
            }
            DIAG_SYSTEM_FMT("Scan",
                            "WaveformCacheDrainScope: scoped=%d pending=%d scanTotal=%d cacheTotal=%d scope=%s",
                            scopedDrain ? 1 : 0,
                            pendingRows,
                            scanTotal,
                            waveformCacheTotal,
                            scopedDrain ? folderPathScope.c_str() : "<all>");
        } else if (pendingRows > waveformCacheTotal) {
            waveformCacheTotal = pendingRows;
        }
        if (pendingRows <= 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - started).count();
            const double filesPerSec = elapsed > 0
                ? static_cast<double>(waveformCacheTotal) * 1000.0 / static_cast<double>(elapsed)
                : static_cast<double>(waveformCacheTotal);
            DIAG_SYSTEM_FMT("Scan",
                            "WaveformCacheDrainComplete: cacheTotal=%d scanTotal=%d elapsedMs=%lld filesPerSec=%.2f",
                            waveformCacheTotal,
                            scanTotal,
                            (long long)elapsed,
                            filesPerSec);
            return true;
        }
        if (maxWaitMs >= 0) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                now - started).count();
            if (elapsed >= maxWaitMs) {
                DIAG_SYSTEM_FMT("Scan",
                                "WaveformCacheDrainBudgetExceeded: scoped=%d pending=%d cacheTotal=%d scanTotal=%d waitMs=%lld scope=%s",
                                scopedDrain ? 1 : 0,
                                pendingRows,
                                waveformCacheTotal,
                                scanTotal,
                                (long long)elapsed,
                                scopedDrain ? folderPathScope.c_str() : "<all>");
                return false;
            }
        }
        if (pendingRows != lastPendingRows) {
            lastProgressAt = now;
            DIAG_SYSTEM_FMT("Scan",
                            "WaveformCacheDrainProgress: scoped=%d pending=%d cacheTotal=%d scanTotal=%d scope=%s",
                            scopedDrain ? 1 : 0,
                            pendingRows,
                            waveformCacheTotal,
                            scanTotal,
                            scopedDrain ? folderPathScope.c_str() : "<all>");
            lastPendingRows = pendingRows;
        } else if (now - lastProgressAt >=
                   std::chrono::seconds(5)) {
            constexpr int64_t kStaleInFlightMs = 30000;
            const auto snapshot = state.backfillQueue.snapshot();
            const bool workerRunning = aura::GlobalBackfillWorkerPool().running();
            const auto staleJobs = workerRunning
                ? std::vector<aura::BackfillJob>{}
                : state.backfillQueue.markStaleInFlightPermanent(kStaleInFlightMs);
            for (const auto& staleJob : staleJobs) {
                const bool terminalRecorded =
                    staleJob.scanSessionId <= 0 ||
                    staleJob.kind != aura::BackfillJobKind::WaveformL1Overview ||
                    scanDb.markScanForegroundMiniTerminal(
                        staleJob.scanSessionId,
                        staleJob.fileId,
                        ScanForegroundTerminalState::Failed,
                        "stale_in_flight");
                if (terminalRecorded) {
                    scanDb.clearBackfillPending(staleJob.fileId, static_cast<int>(staleJob.kind));
                }
            }
            int reconciledTerminal = 0;
            int requeuedMissing = 0;
            const auto pendingBackfillRows = scopedDrain
                ? scanDb.getBackfillPendingRowsInFolder(folderPathScope, 512, 0, 0, waveformKind)
                : scanDb.getBackfillPendingRows(512, 0, 0, waveformKind);
            for (const auto& row : pendingBackfillRows) {
                if (row.kind != waveformKind || row.fileId <= 0) continue;
                const auto kind = static_cast<aura::BackfillJobKind>(row.kind);
                const auto queueState = state.backfillQueue.itemState(row.fileId, kind);
                if (queueState == aura::BackfillItemState::Cached) {
                    const bool terminalRecorded =
                        scanDb.markScanForegroundMiniTerminal(
                            static_cast<int64_t>(scanGeneration),
                            row.fileId,
                            ScanForegroundTerminalState::Cached,
                            "queue_cached");
                    if (terminalRecorded &&
                        scanDb.clearBackfillPending(row.fileId, row.kind)) {
                        ++reconciledTerminal;
                    }
                } else if (queueState == aura::BackfillItemState::Unknown) {
                    state.backfillQueue.enqueueFromScan(
                        row.fileId,
                        kind,
                        aura::BackfillPriority::RecentScan,
                        state.backfillQueue.currentDbPath(),
                        state.backfillQueue.currentGeneration(),
                        static_cast<int64_t>(scanGeneration));
                    ++requeuedMissing;
                }
            }
            if (!scopedDrain &&
                pendingRows > 0 &&
                snapshot.byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 0 &&
                snapshot.inFlight == 0 &&
                staleJobs.empty() &&
                reconciledTerminal == 0 &&
                requeuedMissing == 0) {
                const auto recoverRows = scanDb.getBackfillPendingRows(512, 0, 0, waveformKind);
                for (const auto& row : recoverRows) {
                    if (row.kind != waveformKind || row.fileId <= 0) continue;
                    state.backfillQueue.enqueueFromScan(
                        row.fileId,
                        static_cast<aura::BackfillJobKind>(row.kind),
                        aura::BackfillPriority::RecentScan,
                        state.backfillQueue.currentDbPath(),
                        state.backfillQueue.currentGeneration(),
                        static_cast<int64_t>(scanGeneration));
                }
                DIAG_SYSTEM_FMT("Scan",
                                "WaveformCacheDrainQueueRebuild: pending=%d cacheTotal=%d scanTotal=%d",
                                pendingRows,
                                waveformCacheTotal,
                                scanTotal);
            }
            DIAG_SYSTEM_FMT("Scan",
                            "WaveformCacheDrainStall: scoped=%d pending=%d queued=%d inFlight=%d staleCleared=%d terminalCleared=%d requeued=%d workerRunning=%d cacheTotal=%d scanTotal=%d scope=%s",
                            scopedDrain ? 1 : 0,
                            pendingRows,
                            snapshot.byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)],
                            snapshot.inFlight,
                            (int)staleJobs.size(),
                            reconciledTerminal,
                            requeuedMissing,
                            workerRunning ? 1 : 0,
                            waveformCacheTotal,
                            scanTotal,
                            scopedDrain ? folderPathScope.c_str() : "<all>");
            lastProgressAt = now;
        }
        if (state.isScanTaskCurrent(scanGeneration)) {
            waveformCacheTotal = std::max(waveformCacheTotal, std::max(0, pendingRows));
            state.scanTotal = std::max(waveformCacheTotal, 1);
            state.scanProgress = std::clamp(waveformCacheTotal - std::max(0, pendingRows), 0, waveformCacheTotal);
            state.setScanFileKeyStr(scopedDrain ? LStr::SCAN_CachingScopedFmt : LStr::SCAN_CachingWaveFmt,
                       std::to_string(std::max(0, pendingRows)));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    DIAG_SYSTEM_FMT("Scan",
                    "WaveformCacheDrainCancelled: cacheTotal=%d scanTotal=%d scope=%s",
                    waveformCacheTotal,
                    scanTotal,
                    scopedDrain ? folderPathScope.c_str() : "<all>");
    return false;
}

bool ScanReadyToWorkPendingAny(const AppState& state) {
    std::lock_guard<std::recursive_mutex> lk(state.scanReadyToWorkMutex);
    return state.scanReadyToWorkWaveformsPending ||
           state.scanReadyToWorkCoversPending ||
           state.scanReadyToWorkMainWavePending;
}

bool ScanActivityIndicatorVisible(const AppState& state) {
    if (HarkenSearch::IsScanPause(
            state.scanStopDisposition.load(std::memory_order_acquire))) {
        return false;
    }
    if (state.isScanning.load(std::memory_order_acquire) ||
        state.scanCompletionPending.load(std::memory_order_acquire) ||
        ScanReadyToWorkPendingAny(state)) {
        return true;
    }
    if (!state.scanMiniWaveformsContinueInBackground.load(std::memory_order_acquire)) {
        return false;
    }

    const auto snapshot = state.backfillQueue.snapshot();
    int queuedBackfillJobs = 0;
    for (const int count : snapshot.byKind) queuedBackfillJobs += count;
    return queuedBackfillJobs > 0 ||
           snapshot.inFlight > 0 ||
           snapshot.pendingTableRows > 0;
}

static void DrawScanActivityIndicatorGlyph(
    ImDrawList* draw,
    const ImVec2& cursor,
    float statusTextHeight) {
    constexpr float kTau = 6.2831853071795864769f;
    const float centerX = cursor.x + 8.0f;
    const float centerY = cursor.y + statusTextHeight * 0.5f;
    const float phase = static_cast<float>(std::fmod(ImGui::GetTime() * kTau, kTau));
    const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
    const ImVec4 accent = modules.controls.accent;
    for (int i = 0; i < 8; ++i) {
        const float angle = phase + static_cast<float>(i) * (kTau / 8.0f);
        const float alpha = 0.22f + 0.78f * (static_cast<float>(i + 1) / 8.0f);
        const ImVec2 from(centerX + std::cos(angle) * 5.0f,
                          centerY + std::sin(angle) * 5.0f);
        const ImVec2 to(centerX + std::cos(angle) * 10.0f,
                        centerY + std::sin(angle) * 10.0f);
        ImVec4 color = accent;
        color.w = alpha;
        draw->AddLine(from, to, ImGui::GetColorU32(color), 2.0f);
    }
}

void DrawScanActivityIndicator(const AppState& state, float statusTextHeight) {
    if (!ScanActivityIndicatorVisible(state)) return;
    DrawScanActivityIndicatorGlyph(
        ImGui::GetWindowDrawList(),
        ImGui::GetCursorScreenPos(),
        statusTextHeight);
    ImGui::Dummy(ImVec2(18.0f, statusTextHeight));
    ImGui::SameLine(0.0f, 8.0f);
}

bool ScanCompletionPendingAny(const AppState& state) {
    return state.scanCompletionWaveformsPending.load(std::memory_order_acquire) ||
           state.scanCompletionCoversPending.load(std::memory_order_acquire) ||
           state.scanCompletionMetadataUnresolved.load(std::memory_order_acquire) > 0;
}

std::string BuildScanCompletionPendingLabel(const AppState& state) {
    const bool waveformsPending =
        state.scanCompletionWaveformsPending.load(std::memory_order_acquire);
    const bool coversPending =
        state.scanCompletionCoversPending.load(std::memory_order_acquire);
    const bool metadataPending =
        state.scanCompletionMetadataUnresolved.load(std::memory_order_acquire) > 0;
    if (metadataPending && waveformsPending && coversPending) {
        return L(ScanPend_MetaCoverMini);
    }
    if (metadataPending && waveformsPending) {
        return L(ScanPend_MetaMini);
    }
    if (metadataPending && coversPending) {
        return L(ScanPend_MetaCover);
    }
    if (waveformsPending && coversPending) {
        return L(ScanPend_CoverMini);
    }
    if (metadataPending) {
        return L(ScanPend_MetaRefresh);
    }
    if (coversPending) {
        return L(ScanPend_CoverMerge);
    }
    if (waveformsPending) {
        return L(ScanPend_MiniCache);
    }
    return L(ScanPend_ImportFinalize);
}

static std::string BuildScanReadyToWorkPendingLabel(const AppState& state) {
    std::lock_guard<std::recursive_mutex> lk(state.scanReadyToWorkMutex);
    if (state.scanReadyToWorkWaveformsPending &&
        state.scanReadyToWorkCoversPending &&
        state.scanReadyToWorkMainWavePending) {
        return L(ScanReady_CoverPreheatWave);
    }
    if (state.scanReadyToWorkWaveformsPending && state.scanReadyToWorkCoversPending) {
        return L(ScanReady_CoverPreheat);
    }
    if (state.scanReadyToWorkCoversPending) {
        return L(ScanReady_CoverOrganize);
    }
    if (state.scanReadyToWorkWaveformsPending) {
        return L(ScanReady_MiniPreheat);
    }
    if (state.scanReadyToWorkMainWavePending) {
        return L(ScanReady_MainWave);
    }
    return L(ScanReady_Preparing);
}

static void CommitScanReadyToWorkState(AppState& state) {
    std::lock_guard<std::recursive_mutex> lk(state.scanReadyToWorkMutex);
    const bool pendingBefore = state.scanReadyToWorkPending;
    state.scanReadyToWorkPending = ScanReadyToWorkPendingAny(state);
    if (pendingBefore != state.scanReadyToWorkPending &&
        !state.scanReadyToWorkPending &&
        state.scanTotal.load() > 0) {
        DIAG_SYSTEM_FMT("Scan",
                        "ReadyToWorkSatisfied: db=%s",
                        state.scanReadyToWorkDbPath.c_str());
    }
}

static void CommitScanCompletionState(AppState& state) {
    const bool pendingBefore =
        state.scanCompletionPending.load(std::memory_order_acquire);
    const bool pendingNow = ScanCompletionPendingAny(state);
    state.scanCompletionPending.store(pendingNow, std::memory_order_release);
    if (pendingBefore != pendingNow &&
        !pendingNow &&
        state.scanTotal.load() > 0) {
        state.markScanCompletionReadyNow();
        state.scanSummaryToastUntil = ImGui::GetTime() + 10.0;
        DIAG_SYSTEM_FMT("Scan",
                        "ScanCompletionSatisfied: session=%lld durationMs=%lld",
                        (long long)state.scanCompletionSessionId.load(std::memory_order_acquire),
                        (long long)state.scanCompletionDurationMs.load(std::memory_order_acquire));
    }
}

void MarkScanReadyToWorkCoversSatisfied(AppState& state) {
    std::lock_guard<std::recursive_mutex> lk(state.scanReadyToWorkMutex);
    if (!state.scanReadyToWorkCoverPostProcessPending) return;
    state.scanReadyToWorkCoverPostProcessPending = false;
    RecomputeScanReadyToWorkCoverPending(state);
    DIAG_SYSTEM_FMT("Scan",
                    "ReadyToWorkCoversSatisfied: db=%s firstScreenPending=%d",
                    state.scanReadyToWorkDbPath.c_str(),
                    state.scanReadyToWorkCoverFirstScreenPending ? 1 : 0);
    CommitScanReadyToWorkState(state);
}

void RefreshScanReadyToWorkState(AppState& state) {
    std::lock_guard<std::recursive_mutex> lk(state.scanReadyToWorkMutex);
    if (state.isScanning.load(std::memory_order_acquire)) return;
    if (!state.scanReadyToWorkPending) return;
    if (!state.scanReadyToWorkDbPath.empty() &&
        !state.currentDbPathUtf8.empty() &&
        state.scanReadyToWorkDbPath != state.currentDbPathUtf8) {
        state.resetScanReadyToWorkState();
        return;
    }

    bool changed = false;
    if (state.scanReadyToWorkCoverPostProcessPending && state.database.isOpen()) {
        if (!HasOutstandingReadyToWorkCoverPostProcess(
                state,
                state.scanReadyToWorkWaveformScope)) {
            MarkScanReadyToWorkCoversSatisfied(state);
        }
    }

    if (state.scanReadyToWorkWaveformsPending && state.database.isOpen()) {
        const int waveformKind = static_cast<int>(aura::BackfillJobKind::WaveformL1Overview);
        const int pendingRows = state.scanReadyToWorkWaveformScope.empty()
            ? state.database.countBackfillPendingKind(waveformKind)
            : state.database.countBackfillPendingKindInFolder(
                waveformKind, state.scanReadyToWorkWaveformScope);
        const bool presentationPending =
            HasOutstandingReadyToWorkMiniWavePresentation(
                state,
                state.scanReadyToWorkWaveformScope);
        if (pendingRows <= 0 && !presentationPending) {
            state.scanReadyToWorkWaveformsPending = false;
            changed = true;
            DIAG_SYSTEM_FMT("Scan",
                            "ReadyToWorkWaveformsSatisfied: db=%s scope=%s",
                            state.scanReadyToWorkDbPath.c_str(),
                            state.scanReadyToWorkWaveformScope.empty()
                                ? "<all>"
                                : state.scanReadyToWorkWaveformScope.c_str());
        }
    }

    if (state.scanReadyToWorkMainWavePending) {
        const std::string currentMainWavePath =
            GetReadyToWorkCurrentMainWavePath(state, state.scanReadyToWorkWaveformScope);
        if (currentMainWavePath.empty()) {
            state.scanReadyToWorkMainWavePending = false;
            state.scanReadyToWorkMainWavePath.clear();
            changed = true;
        } else {
            state.scanReadyToWorkMainWavePath = currentMainWavePath;
            if (HasUsableReadyToWorkMainWaveform(state, currentMainWavePath)) {
                state.scanReadyToWorkMainWavePending = false;
                changed = true;
                DIAG_SYSTEM_FMT("Scan",
                                "ReadyToWorkMainWaveSatisfied: db=%s path=%s",
                                state.scanReadyToWorkDbPath.c_str(),
                                currentMainWavePath.c_str());
            } else if (state.pendingDetailFilePath.empty() &&
                       !state.audioEngine.isWaveformDetailPending()) {
                ScheduleDeferredWaveformDetail(
                    state,
                    currentMainWavePath,
                    AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
                DIAG_ACTION_FMT("Waveform",
                                "ReadyToWorkMainWaveRearmed: path=%s",
                                currentMainWavePath.c_str());
            }
        }
    }

    if (changed) CommitScanReadyToWorkState(state);
}

void RefreshScanCompletionState(AppState& state) {
    if (state.isScanning.load(std::memory_order_acquire) &&
        !state.scanCompletionPending.load(std::memory_order_acquire)) {
        return;
    }
    if (!state.scanCompletionPending.load(std::memory_order_acquire)) return;
    // Throttle: the 8× SUM(CASE) aggregate can scan 100K+ rows; running it at
    // 60 fps causes visible main-thread stutter during backfill.  500 ms is
    // fast enough for the progress bar to feel live without the overhead.
    static auto lastRefresh = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now - lastRefresh < std::chrono::milliseconds(500)) return;
    lastRefresh = now;
    const int64_t scanSessionId =
        state.scanCompletionSessionId.load(std::memory_order_acquire);
    if (scanSessionId <= 0 || !state.database.isOpen()) return;

    const ScanForegroundCompletionCounts counts =
        state.database.getScanForegroundCompletionCounts(scanSessionId);
    if (counts.total <= 0) return;

    const bool waveformCompletionRequired = state.settings.cacheWaveformsOnScan;
    const int effectiveMiniUnresolved =
        waveformCompletionRequired ? counts.miniUnresolved : 0;
    const bool coversPending = counts.coverUnresolved > 0;
    const bool waveformsPending = effectiveMiniUnresolved > 0;
    const bool coversBefore =
        state.scanCompletionCoversPending.load(std::memory_order_acquire);
    const bool waveformsBefore =
        state.scanCompletionWaveformsPending.load(std::memory_order_acquire);
    const bool metadataBefore =
        state.scanCompletionMetadataUnresolved.load(std::memory_order_acquire) > 0;
    const bool metadataPending = counts.metadataUnresolved > 0;

    state.scanCompletionTotal.store(counts.total, std::memory_order_release);
    state.scanCompletionPendingFiles.store(counts.pendingFiles, std::memory_order_release);
    state.scanCompletionMiniUnresolved.store(effectiveMiniUnresolved, std::memory_order_release);
    state.scanCompletionCoverUnresolved.store(counts.coverUnresolved, std::memory_order_release);
    state.scanCompletionMetadataUnresolved.store(counts.metadataUnresolved, std::memory_order_release);
    // The last worker may finish after the Windows frame refresh. Publish its
    // count before clearing the gate, which disables subsequent refreshes.
    state.setScanMiniWaveformProgress(
        waveformCompletionRequired ? counts.miniTerminal : 0,
        waveformCompletionRequired ? counts.total : 0);
    state.scanCompletionCoversPending.store(coversPending, std::memory_order_release);
    state.scanCompletionWaveformsPending.store(waveformsPending, std::memory_order_release);

    if (coversBefore && !coversPending) {
            DIAG_SYSTEM_FMT("Scan",
                            "ScanCompletionCoversSatisfied: session=%lld total=%d",
                            (long long)scanSessionId,
                            counts.total);
            if (state.scanCoverResultsRefresh.scanGeneration == static_cast<uint64_t>(scanSessionId) &&
                state.scanCompletionSessionId.load(std::memory_order_acquire) == scanSessionId) {
                state.scanCoverResultsRefresh.sawCoverWork = true;
            }
    }
    if (waveformsBefore && !waveformsPending) {
            DIAG_SYSTEM_FMT("Scan",
                            "ScanCompletionWaveformsSatisfied: session=%lld total=%d",
                            (long long)scanSessionId,
                            counts.total);
    }
    if (metadataBefore && !metadataPending) {
            DIAG_SYSTEM_FMT("Scan",
                            "ScanCompletionMetadataSatisfied: session=%lld total=%d",
                            (long long)scanSessionId,
                            counts.total);
    }

    if (coversBefore != coversPending ||
        waveformsBefore != waveformsPending ||
        metadataBefore != metadataPending) {
        CommitScanCompletionState(state);
    }
}
