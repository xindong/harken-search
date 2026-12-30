// 清理数据库里磁盘上已经不存在的记录：确认弹窗、弹窗里的条数统计、后台清理。
// 函数体从 main.cpp 原样搬来；入口说明见 MissingRecordsCleanup.h。

#include "MissingRecordsCleanup.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "Database.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "WindowsMain.h"

#include "imgui.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>

#ifdef __APPLE__
bool IsMissingRecordsCleanupActive(const AppState& state) {
    return state.isScanning.load() && state.scanPhase.load() == AppState::ScanPhase::RemoveMissing;
}
#endif

bool StartGlobalMissingRecordsCleanup(AppState& state, bool fromMaintenance) {
    if (state.dbSwitchInProgress || !state.database.isOpen() || state.isScanning.load() ||
        (fromMaintenance && state.coverRebuildActive) || state.database.getFileCount() <= 0) return false;
    state.audioEngine.stop();
    state.scanPhase.store(AppState::ScanPhase::RemoveMissing);
    state.isScanning = true;
    state.scanProgress = 0;
    state.scanTotal = (int)state.database.getFileCount();
    state.setScanFile(L(Misc_CleanGlobalPreparing));
    state.scanAddedCount = 0;
    state.scanUpdatedCount = 0;
    state.scanSkippedCount = 0;
    state.scanRemovedCount = 0;
    state.scanErrorCount = 0;
    state.scanIngestedCount = 0;
    state.scanIngestDurationMs = 0;
    state.scanSummaryToastUntil = 0.0;
    state.clearScanWorkflowState();
    state.resetScanReadyToWorkState();
    state.clearScanErrors();
    state.scanCancelRequested = false;
    state.scanWasCancelled = false;
    state.scanWasPaused = false;
    state.scanDataCommitted = false;
    state.needsDatabaseRefresh = false;
    const uint64_t scanGeneration = state.beginNewScanTask();
    std::shared_ptr<std::atomic<bool>> scanCancelToken = state.getActiveScanCancelToken();
    state.scanThread = std::thread([&state, scanGeneration, scanCancelToken, fromMaintenance]() {
        int removed = 0;
        bool hadException = false;
        try {
            const auto reportProgress = [&state, scanGeneration](int current, int total,
                                                                  const std::string& msg, bool) {
                if (!state.isScanTaskCurrent(scanGeneration)) return;
                state.scanProgress = current;
                state.scanTotal = total;
                state.setScanFile(msg);
            };
            removed = fromMaintenance
                ? state.database.cleanupMissingFiles(reportProgress, scanCancelToken.get())
                : state.database.removeMissingFilesDatabaseWide(reportProgress, scanCancelToken.get());
        } catch (...) {
            hadException = true;
            if (state.isScanTaskCurrent(scanGeneration)) {
                state.scanErrorCount = state.scanErrorCount.load(std::memory_order_relaxed) + 1;
                state.setScanFileKey(LStr::SCAN_CleanupAborted);
            }
        }
        if (state.isScanTaskCurrent(scanGeneration)) {
            state.scanRemovedCount = removed;
            state.scanPhase.store(AppState::ScanPhase::Idle);
            state.scanFinishedAtMs.store(AppState::nowSteadyMs(), std::memory_order_release);
#ifdef __APPLE__
            if (removed > 0) {
                state.macMissingRecordsRefreshGeneration.store(scanGeneration, std::memory_order_release);
            }
#endif
            state.isScanning = false;
#ifndef __APPLE__
            state.needsDatabaseRefresh = true;
#endif
            if (!hadException)
                if (removed > 0) state.setScanFileKeyStr(LStr::SCAN_CleanupDoneFmt, std::to_string(removed));
                else state.setScanFileKey(LStr::SCAN_CleanupNone);
        }
    });
    return true;
}

// 清理缺失记录的二次确认：确认框打开前异步统计一次可移除条数并缓存（TASK-20261127-DBF8AD）。
// 只读探测，不修改数据库；统计结果只用于确认框显示影响范围。
// 线程必须可 join：切库、关闭弹窗和应用退出前都先取消并等待，避免它在数据库连接关闭后继续读。
void StopCleanMissingCountProbe(AppState& state) {
    state.cleanMissingCountCancel.store(true, std::memory_order_release);
    if (state.cleanMissingCountThread.joinable()) state.cleanMissingCountThread.join();
    state.cleanMissingCountCancel.store(false, std::memory_order_release);
    state.cleanMissingCountActive.store(false, std::memory_order_relaxed);
    state.cleanMissingCandidateCount.store(-1, std::memory_order_relaxed);
}

void BeginCleanMissingCountProbe(AppState& state) {
    StopCleanMissingCountProbe(state);   // 复用前先收掉上一轮
    state.cleanMissingCountActive.store(true, std::memory_order_relaxed);
    state.cleanMissingCountThread = std::thread([&state]() {
        const int count = state.database.countMissingFilesOnDisk(
            nullptr, &state.cleanMissingCountCancel);
        if (!state.cleanMissingCountCancel.load(std::memory_order_acquire))
            state.cleanMissingCandidateCount.store(count, std::memory_order_relaxed);
        state.cleanMissingCountActive.store(false, std::memory_order_relaxed);
    });
}

void RenderCleanMissingConfirmDialog(AppState& state, bool fromMaintenance) {
    if (aura::ui::BeginAlertDialog(L(Misc_CleanGlobalMissingConfirmTitle), L(Misc_CleanGlobalMissingConfirmTitle))) {
        {
            ReadingTextScope readingScope;
            const int candidateCount = state.cleanMissingCandidateCount.load(std::memory_order_relaxed);
            if (candidateCount >= 0) {
                ImGui::TextWrapped(L(Misc_CleanGlobalMissingConfirmFmt), candidateCount);
            } else {
                ImGui::TextUnformatted(L(Misc_CleanGlobalMissingCounting));
            }
            ImGui::Spacing();
            ImGui::BeginDisabled(candidateCount < 0 || state.dbSwitchInProgress || state.isScanning.load() ||
                                 (fromMaintenance && state.coverRebuildActive));
            if (aura::ui::ActionButton(L(Main_ConfirmBtn), ImVec2(120, 35), aura::ui::ButtonVariant::Danger)) {
                ImGui::CloseCurrentPopup();
                StopCleanMissingCountProbe(state);
                StartGlobalMissingRecordsCleanup(state, fromMaintenance);
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (aura::ui::ActionButton(L(Cancel), ImVec2(100, 35), aura::ui::ButtonVariant::Quiet)) {
                ImGui::CloseCurrentPopup();
                StopCleanMissingCountProbe(state);
            }
        }
        aura::ui::EndAlertDialog();
    }
}

#if ARIS_PREVIEW_ISOLATION
bool StartGlobalMissingRecordsCleanupForQa(AppState& state) {
    const bool started = StartGlobalMissingRecordsCleanup(state);
    if (started) state.showScanDialog = true;
    return started;
}
#endif
