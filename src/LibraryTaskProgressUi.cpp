// 后台任务进度的显示：扫描弹窗的公共部件、相似分析的进度和结果、右下角进度浮层。
// 函数体从 main.cpp 原样搬来；入口说明见 LibraryTaskProgressUi.h。

#include "LibraryTaskProgressUi.h"

#include "AppState.h"
#include "AudioEmbeddingService.h"
#include "HarkenSearchWidgets.h"
#include "LibraryBackfillNotice.h"
#include "LibraryStatisticsWorker.h"
#include "Localization.h"
#include "SimilarSoundsWindow.h"
#include "SimilarityIndexCountState.h"
#include "Theme.h"
#include "ThemeInspector.h"
#include "ThemeModuleColors.h"
#include "TooltipHoverDelay.h"
#include "TransientScrollbarHost.h"
#include "UIRenderer.h"
#include "Utils.h"
#include "WindowsMain.h"
#include "WwiseTransferPanel.h"
#include "ui/TransportContrast.h"
#include "update/HarkenSearchUpdateComposition.h"
#include "../thirdparty/lucide/IconsLucide.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using aura::ui::DrawUnifiedProgressBar;

std::string FormatSimilarityCheckingProgress(const HarkenSearch::BatchFeatureResultSnapshot& progress) {
    char detail[96];
    std::snprintf(detail, sizeof(detail), L(Main_SimIndexCheckingFmt), progress.VisibleProgress(), progress.total);
    return detail;
}

void DrawSimilarityIndexProgress(AppState& state) {
    const bool sharedSimilarStyle = state.settings.theme != AppTheme::Custom &&
        !state.settings.useCustomColors && !ThemeColors::customized();
    ImGui::BeginDisabled(state.dbSwitchInProgress);
    const auto batchProgress = state.batchFeatureResults.Snapshot();
    const int progress = batchProgress.VisibleProgress();
    const int total = std::max(batchProgress.total, 1);
    const int reused = state.batchFeatureSkipped.load();
    const int saved = state.batchFeatureSaved.load();
    const float fraction = std::clamp(static_cast<float>(progress) / total, 0.0f, 1.0f);
    char progressLabel[48];
    snprintf(progressLabel, sizeof(progressLabel), "%d / %d", progress, total);
    if (batchProgress.IsChecking()) {
        ImGui::TextWrapped("%s", FormatSimilarityCheckingProgress(batchProgress).c_str());
    } else {
        ImGui::TextWrapped(L(Main_SimIndexBuildingFmt), progress, total, reused, saved);
    }
    DrawUnifiedProgressBar(fraction, ImVec2(-1, 18), progressLabel, true);
    if (state.manualSimilarityTask && ImGui::IsItemVisible())
        state.manualSimilarityProgressVisibleFrame = ImGui::GetFrameCount();
    ThemeInspector::RegisterLastItem("similar.index.progress");
    if (sharedSimilarStyle) {
        const auto& colors = ThemeColors::current();
        const ThemeModuleColors modules = ResolveThemeModuleColors(colors);
        ImGui::PushStyleColor(ImGuiCol_Button, modules.surface.toolbar);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
            ImLerp(modules.surface.toolbar, modules.metadata.text, 0.10f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive,
            ImLerp(modules.surface.toolbar, modules.metadata.text, 0.14f));
        ImGui::PushStyleColor(ImGuiCol_Border, modules.surface.border);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    }
    if (aura::ui::ActionButton(L(Cancel), ImVec2(-1, 30), aura::ui::ButtonVariant::Quiet)) {
        state.batchFeatureCancelRequested.store(true);
    }
    if (sharedSimilarStyle) {
        ImGui::PopStyleVar();
        ImGui::PopStyleColor(4);
    }
    ThemeInspector::RegisterLastItem("similar.index.cancel");
    ImGui::EndDisabled();
}

void DrawSimilarityIndexPanel(AppState& state, bool independentLayout) {
    const bool sharedSimilarStyle = state.settings.theme != AppTheme::Custom &&
        !state.settings.useCustomColors && !ThemeColors::customized();
    const bool showSeparators = independentLayout || !sharedSimilarStyle;
    // Full-table counts run on one independent read-only connection. This UI
    // path only submits work and polls values; it never waits for SQLite.
    static SimilarityIndexCountState count;
    static double lastCountTime = -999.0;
    static std::string cachedDbPath;
    static int64_t cachedDbGeneration = -1;
    static uint64_t cachedClearGeneration = 0;
    static bool wasExtracting = false;
    const bool extracting = state.batchFeatureExtracting.load();
    if (cachedDbPath != state.currentDbPathUtf8 ||
        cachedDbGeneration != state.backfillDbGeneration ||
        cachedClearGeneration != state.similarityAnalysisClearGeneration || state.dbSwitchInProgress) {
        count.Reset();
        cachedDbPath = state.currentDbPathUtf8;
        cachedDbGeneration = state.backfillDbGeneration;
        cachedClearGeneration = state.similarityAnalysisClearGeneration;
        lastCountTime = -999.0;
    }
    if (ImGui::IsWindowAppearing() || (wasExtracting && !extracting)) {
        lastCountTime = -999.0;
    }
    wasExtracting = extracting;
    const double now = ImGui::GetTime();
    if (!state.dbSwitchInProgress && state.database.isOpen()) {
        if (!state.featureIndexStatistics) {
            state.featureIndexStatistics = std::make_shared<HarkenSearch::LibraryStatisticsWorker>(
                HarkenSearch::MakeFeatureIndexCountHandler(true, [] {
                    HarkenSearch::AudioEmbeddingService model;
                    std::string error;
                    model.Load(GetSimilarityModelDirUtf8(), error);
                    return model.IsReady();
                }));
        }
        auto& statistics = *state.featureIndexStatistics;
        statistics.SetDatabase(state.currentDbPathUtf8, state.backfillDbGeneration);
        if (const auto result = statistics.Poll()) {
            count.Complete(result->success, result->indexed, result->semanticIndexed,
                           result->total, result->pending);
        }
        if (count.phase() != SimilarityIndexCountState::Phase::Failed &&
            now - lastCountTime > 2.0 && statistics.Request()) lastCountTime = now;
    }

    if (showSeparators) ImGui::Separator();
    ImGui::BeginDisabled(state.dbSwitchInProgress);
    if (state.dbSwitchInProgress) {
        ImGui::TextWrapped("%s", L(Similar_StatsSwitching));
    } else if (!state.database.isOpen()) {
        ImGui::TextWrapped("%s", L(Similar_StatsNoDatabase));
    } else if (count.phase() == SimilarityIndexCountState::Phase::Loading) {
        ImGui::TextWrapped("%s", L(Similar_StatsLoading));
    } else if (count.phase() == SimilarityIndexCountState::Phase::Failed) {
        ImGui::TextWrapped("%s", L(Similar_StatsFailed));
    } else {
        ImGui::TextWrapped(L(Main_IndexedProgressFmt), count.indexed(), count.total());
        ImGui::TextWrapped(L(Similar_SemanticCoverageFmt), count.semanticIndexed(), count.total());
    }
    ThemeInspector::RegisterLastItem("similar.index.count");
    if (!extracting) {
        const auto drawIndexStatusAction = [](const char* label) {
            const ImGuiStyle& style = ImGui::GetStyle();
            const float availableWidth = std::max(1.0f, ImGui::GetContentRegionAvail().x);
            const float buttonWidth = std::min(availableWidth, std::max(160.0f,
                ImGui::CalcTextSize(label).x + 2.0f * style.FramePadding.x));
            const float buttonX = ImGui::GetCursorPosX() + availableWidth - buttonWidth;
            if (ImGui::GetItemRectSize().x + style.ItemSpacing.x + buttonWidth <= availableWidth) {
                ImGui::SameLine();
            }
            ImGui::SetCursorPosX(buttonX);
            const auto caption = aura::ui::WrapSimilarSoundsLabel(label, buttonWidth - 2.0f * style.FramePadding.x);
            const float height = std::max(28.0f, ImGui::CalcTextSize(caption.c_str()).y + 2.0f * style.FramePadding.y);
            return aura::ui::ActionButton(caption.c_str(), ImVec2(buttonWidth, height),
                                          aura::ui::ButtonVariant::Secondary);
        };
        const int pending = count.pending();
        if (count.CanStart(state.dbSwitchInProgress, state.database.isOpen())) {
            ImGui::Spacing();
            ImGui::AlignTextToFramePadding();
            ImGui::TextWrapped(L(Similar_PendingCountFmt), pending);
            if (drawIndexStatusAction(L(Similar_Recheck))) {
                StartBatchFeatureExtraction(state, true);
                wasExtracting = true;
            }
            ThemeInspector::RegisterLastItem("similar.index.start");
        } else if (count.phase() == SimilarityIndexCountState::Phase::Failed &&
                   !state.dbSwitchInProgress && state.database.isOpen()) {
            if (drawIndexStatusAction(L(Similar_StatsRetry))) {
                count.Retry();
                lastCountTime = -999.0;
            }
        } else if (count.phase() == SimilarityIndexCountState::Phase::Loading ||
                   state.dbSwitchInProgress) {
            ImGui::BeginDisabled();
            drawIndexStatusAction(L(Similar_StatsWaitingAction));
            ImGui::EndDisabled();
        } else if (count.phase() == SimilarityIndexCountState::Phase::Ready &&
                   count.total() == 0) {
            ImGui::TextWrapped("%s", L(Similar_StatsEmpty));
        }
        if (count.phase() == SimilarityIndexCountState::Phase::Ready &&
            count.total() > 0 && state.batchFeatureCompletionNotice.load() &&
                   !state.batchFeatureCancelRequested.load()) {
            ImGui::Spacing();
            const ImVec4 success(0.3f, 0.9f, 0.3f, 1.0f);
            const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
            ImGui::TextColored(sharedSimilarStyle ? TransportContrast::ForSurface(
                success, modules.metadata.background, 6.0) : success, L(Main_IndexAllDone));
            if (state.manualSimilarityTask && ImGui::IsItemVisible())
                state.manualSimilarityResultVisibleFrame = ImGui::GetFrameCount();
            ThemeInspector::RegisterLastItem("similar.index.done");
        }
        std::lock_guard<std::mutex> reportLock(state.batchFeatureResultMutex);
        const auto& report = state.batchFeatureResult;
        if (report.cancelled || report.progress.failed > 0 || !report.error.empty() || !report.modelError.empty()) {
            const auto caption = aura::ui::WrapSimilarSoundsLabel(L(Similar_AnalysisReport),
                ImGui::GetContentRegionAvail().x - 2.0f * ImGui::GetStyle().FramePadding.x);
            const float height = std::max(28.0f,
                ImGui::CalcTextSize(caption.c_str()).y + 2.0f * ImGui::GetStyle().FramePadding.y);
            if (aura::ui::ActionButton(caption.c_str(), ImVec2(-1, height), aura::ui::ButtonVariant::Quiet)) {
                state.showSimilarAnalysisReport = true;
            }
            ThemeInspector::RegisterLastItem("similar.index.report");
        }
    }
    ImGui::EndDisabled();
    if (showSeparators) ImGui::Separator();
}

std::string ScanDialogLeafName(const std::string& path) {
    const auto end = path.find_last_not_of("/\\");
    if (end == std::string::npos) return path;
    const auto slash = path.find_last_of("/\\", end);
    return path.substr(slash == std::string::npos ? 0 : slash + 1,
        end - (slash == std::string::npos ? 0 : slash + 1) + 1);
}

bool DrawScanDialogHeader(const char* title, bool closable) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(title);
    bool close = false;
    if (closable) {
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowContentRegionMax().x - 28.f));
        close = aura::ui::IconButton(ICON_LC_X, L(Close));
        ThemeInspector::RegisterLastItem("scan.dialog.close");
    }
    ImGui::Dummy(ImVec2(0.f, 4.f));
    return close;
}

void DrawScanWaitingBar(float requestedWidth, float height) {
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float width = requestedWidth > 0.0f ? requestedWidth : ImGui::GetContentRegionAvail().x;
    const float segment = width * .24f;
    const float offset = (width - segment) * (.5f + .5f * std::sin(float(ImGui::GetTime()) * 2.f));
    auto* draw = ImGui::GetWindowDrawList();
    const ThemeModuleColors modules = ResolveThemeModuleColors(ThemeColors::current());
    draw->AddRectFilled(start, ImVec2(start.x + width, start.y + height), ImGui::GetColorU32(ImGuiCol_FrameBg), height * 0.5f);
    draw->AddRectFilled(ImVec2(start.x + offset, start.y), ImVec2(start.x + offset + segment, start.y + height),
        ImGui::GetColorU32(modules.controls.accent), height * 0.5f);
    ImGui::Dummy(ImVec2(width, height));
}

void DrawScanDialogSource(const std::vector<std::string>& folders) {
    if (folders.empty()) return;
    const auto first = ScanDialogLeafName(folders.front());
    char caption[1024];
    if (folders.size() > 1) std::snprintf(caption, sizeof(caption), L(ScanUi_FolderCountFmt), first.c_str(), int(folders.size()));
    else std::snprintf(caption, sizeof(caption), "%s", first.c_str());
    if (ImGui::TreeNodeEx("##ScanFolders", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", caption)) {
        for (const auto& path : folders) ImGui::TextWrapped("%s", path.c_str());
        ImGui::TreePop();
    }
}

void DrawScanDialogMetrics(const HarkenSearch::ScanDialogMetricsSnapshot& metrics, bool showSpeed) {
    char elapsed[96];
    std::snprintf(elapsed, sizeof(elapsed), L(Main_TotalElapsedFmt), FormatDurationMsCompact(metrics.elapsedMs).c_str());
    if (showSpeed) {
        char speed[96];
        if (metrics.waitingForProgress) std::snprintf(speed, sizeof(speed), "%s", L(ScanUi_NoNewProgress));
        else if (metrics.speedKnown) std::snprintf(speed, sizeof(speed), L(ScanUi_SpeedFmt), metrics.filesPerSecond);
        else std::snprintf(speed, sizeof(speed), "%s", L(ScanUi_SpeedPending));
        const bool sameLine = ImGui::CalcTextSize(speed).x + 24.f + ImGui::CalcTextSize(elapsed).x <= ImGui::GetContentRegionAvail().x;
        ImGui::TextUnformatted(speed);
        ThemeInspector::RegisterLastItem("scan.metrics.speed");
        if (sameLine) ImGui::SameLine(0.f, 24.f);
    }
    ImGui::TextUnformatted(elapsed);
    ThemeInspector::RegisterLastItem("scan.metrics.elapsed");
}

void ResetScanDialogResult(AppState& state) {
    // Presentation dismissal only. Refresh stays deferred on the main loop.
    if (state.isScanning.load() || state.scanCompletionPending.load()) return;
    if (state.scanTotal.load() > 0 && !state.scanWasCancelled) {
        state.dbSwitchSettleFramesRemaining = std::max(state.dbSwitchSettleFramesRemaining, 120);
        state.needsDatabaseRefresh = true;
    }
    state.scanProgress = 0; state.scanTotal = 0;
    state.scanAddedCount = 0; state.scanUpdatedCount = 0;
    state.scanSkippedCount = 0; state.scanRemovedCount = 0; state.scanErrorCount = 0;
    state.scanIngestedCount = 0; state.scanIngestDurationMs = 0;
    state.clearScanTiming(); state.clearScanWorkflowState();
    state.scanSummaryToastUntil = 0.; state.resetScanReadyToWorkState(); state.clearScanErrors();
    state.scanCancelRequested = false; state.scanWasCancelled = false; state.scanWasPaused = false;
    state.scanDialogAutoStart = false; state.scanDataCommitted = false;
    // A paused scan stays paused after dismissing its result. Only the next
    // beginNewScanTask clears this latch and permits background work again.

}

void ScanDialogNextAction(float width) {
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + width <= right)
        ImGui::SameLine();
}

void PlaceDialogInMainViewport(const char* name, float width, float maxHeight) {
    const auto* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowViewport(viewport->ID);
    const auto* previous = ImGui::FindWindowByName(name);
    if (previous && previous->WasActive) {
        const float left = viewport->WorkPos.x + 16.f;
        const float top = viewport->WorkPos.y + 16.f;
        const float right = std::max(left, viewport->WorkPos.x + viewport->WorkSize.x - 16.f - width);
        const float bottom = std::max(top, viewport->WorkPos.y + viewport->WorkSize.y - 16.f - std::min(previous->Size.y, maxHeight));
        const ImVec2 position(std::clamp(previous->Pos.x, left, right), std::clamp(previous->Pos.y, top, bottom));
        if (position.x != previous->Pos.x || position.y != previous->Pos.y)
            ImGui::SetNextWindowPos(position, ImGuiCond_Always);
    } else {
        ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * .5f,
            viewport->WorkPos.y + viewport->WorkSize.y * .5f), ImGuiCond_Appearing, ImVec2(.5f, .5f));
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.f), ImVec2(width, maxHeight));
}

void DrawScanSimilarityDialogs(AppState& state) {
    constexpr const char* progressId = "##ScanSimilarityProgress";
    constexpr const char* resultId = "##ScanSimilarityResult";
    if (!state.scanSimilarityOwned && !state.manualSimilarityTask) {
        // A database switch must not leave an unrendered modal on the stack.
        for (const char* id : {progressId, resultId}) {
            if (BeginTransientScrollbarPopupModal(id, nullptr, ImGuiWindowFlags_NoTitleBar)) {
                ImGui::CloseCurrentPopup(); ImGui::EndPopup();
            }
        }
        return;
    }
    const auto result = state.batchFeatureResults.Snapshot();
    if (!result.available) return;
    const auto& colors = ThemeColors::current();
    const ThemeModuleColors modules = ResolveThemeModuleColors(colors);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, modules.surface.elevated);
    ImGui::PushStyleColor(ImGuiCol_Text, modules.topBar.text);
    ImGui::PushStyleColor(ImGuiCol_Border, modules.surface.border);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.f, 18.f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(12.f, 12.f));
    const float width = std::min(520.f, std::max(300.f, ImGui::GetMainViewport()->WorkSize.x - 32.f));
    const float maxHeight = std::max(240.f, ImGui::GetMainViewport()->WorkSize.y - 32.f);
    const auto flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings;
    if (state.showScanSimilarityDialog && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        ImGui::OpenPopup(result.running ? progressId : resultId);
        state.showScanSimilarityDialog = false;
    }
    bool openResult = false;
    PlaceDialogInMainViewport(progressId, width, maxHeight);
    if (BeginTransientScrollbarPopupModal(progressId, nullptr, flags)) {
        { ReadingTextScope reading;
        if (!result.running) {
            ImGui::CloseCurrentPopup(); openResult = true;
        } else {
            if (state.manualSimilarityTask) state.manualSimilarityProgressVisibleFrame = ImGui::GetFrameCount();
            DrawScanDialogHeader(L(ScanUi_SimilarTitle), false);
            const bool stopping = state.batchFeatureCancelRequested.load();
            ImGui::PushFont(GetUIFontEmphasis());
            ImGui::TextUnformatted(stopping ? L(ScanUi_StoppingAnalysis) : L(ScanUi_Analyzing));
            ImGui::PopFont();
            if (!state.manualSimilarityTask) ImGui::TextDisabled("%s", L(ScanUi_ImportComplete));
            if (result.total > 0 && !stopping) {
                const int progress = result.VisibleProgress();
                const float fraction = std::clamp(static_cast<float>(progress) / result.total, 0.f, 1.f);
                DrawUnifiedProgressBar(fraction, ImVec2(-1, 8.f));
                if (result.IsChecking()) ImGui::TextUnformatted(FormatSimilarityCheckingProgress(result).c_str());
                else ImGui::Text("%d / %d", progress, result.total);
                ImGui::SameLine(); ImGui::TextDisabled("%.0f%%", fraction * 100.f);
                if (!result.currentFile.empty()) ImGui::TextWrapped("%s", ScanDialogLeafName(result.currentFile).c_str());
            } else DrawScanWaitingBar();
            if (!stopping) {
                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
                if (aura::ui::ActionButton(L(ScanUi_StopAnalysis), ImVec2(0, 32.f), aura::ui::ButtonVariant::Quiet)) state.batchFeatureCancelRequested.store(true);
                ThemeInspector::RegisterLastItem("scan.similar.stop");
                ImGui::SameLine();
                if (aura::ui::ActionButton(L(Main_ContinueBackgroundBtn), ImVec2(0, 32.f), aura::ui::ButtonVariant::PrimarySearch)) ImGui::CloseCurrentPopup();
                ThemeInspector::RegisterLastItem("scan.similar.background");
            }
        }
        }
        ImGui::EndPopup();
    }
    if (openResult) ImGui::OpenPopup(resultId);
    PlaceDialogInMainViewport(resultId, width, maxHeight);
    if (BeginTransientScrollbarPopupModal(resultId, nullptr, flags)) {
        if (state.manualSimilarityTask) state.manualSimilarityResultVisibleFrame = ImGui::GetFrameCount();
        { ReadingTextScope reading;
        const bool analysisError = !result.error.empty() || !result.modelError.empty();
        if (DrawScanDialogHeader(result.stopped ? L(ScanUi_AnalysisStopped)
                : analysisError ? L(Similar_AnalysisFailed) : L(ScanUi_AnalysisComplete), true) ||
            (ImGui::IsWindowFocused() && ImGui::IsKeyPressed(ImGuiKey_Escape))) {
            state.scanSimilarityOwned = false; ImGui::CloseCurrentPopup();
        }
        ImGui::PushFont(GetUIFontEmphasis());
        ImGui::Text(result.stopped ? L(ScanUi_AnalyzedFmt) : L(ScanUi_AnalysisSuccessFmt), result.succeeded);
        ImGui::PopFont();
        if (result.Failed() > 0) {
            ImGui::Text(L(Main_FailedFmt), result.Failed());
            const char* labels[] = {L(ScanUi_Unsupported), L(ScanUi_FailedRead), L(ScanUi_FailedEmpty),
                L(ScanUi_FailedSave), L(Similar_FailureChanged), L(Similar_FailureModel)};
            for (size_t i = 0; i < result.failures.size(); ++i) ImGui::Text("%s  %d", labels[i], result.failures[i]);
        }
        if (!result.error.empty()) ImGui::TextWrapped("%s", L(Similar_AnalysisFailed));
        if (!result.modelError.empty()) ImGui::TextWrapped("%s", L(Similar_AnalysisModelMissing));
        if (result.Remaining() > 0) ImGui::Text(L(ScanUi_UnprocessedFmt), result.Remaining());
        ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
        if (aura::ui::ActionButton(L(Done), ImVec2(-1.f, 32.f), aura::ui::ButtonVariant::PrimarySearch)) {
            state.scanSimilarityOwned = false; ImGui::CloseCurrentPopup();
        }
        ThemeInspector::RegisterLastItem("scan.similar.done");
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar(2); ImGui::PopStyleColor(3);
}

std::vector<LibraryTaskRow> BuildLibraryTaskRows(
    AppState& state, const HarkenSearch::ScanDialogView& scan, bool scanIsCleanup, bool scanVisible) {
    using Phase = HarkenSearch::LibraryTaskPhase;
    using ScanPhase = HarkenSearch::ScanDialogPhase;
    using Surface = HarkenSearch::ScanDialogSurface;
    const double now = ImGui::GetTime();
    std::vector<LibraryTaskRow> rows;
    if (state.folderRemovalNotice.Update(state.folderRemovalSerial, state.folderRemovalPhase, false, now)) {
        char count[96];
        std::snprintf(count, sizeof(count), L(Task_RemoveDoneFmt), state.folderRemovalCount);
        const char* detail = state.folderRemovalPhase == Phase::Running ? L(Task_RemoveRunning) :
            state.folderRemovalPhase == Phase::Failed ? L(Task_Failed) :
            state.folderRemovalPhase == Phase::NoMatch ? L(Task_RemoveNoMatch) :
            state.folderRemovalCount == 0 ? L(Task_RemoveEmptyRoot) : count;
        rows.push_back({LibraryTaskKind::Removal, state.folderRemovalPhase, L(Task_RemovePath), detail});
    }
    const Phase scanPhase = scanIsCleanup || scan.surface == Surface::Setup ? Phase::Idle :
        scan.surface == Surface::Progress ? Phase::Running :
        scan.phase == ScanPhase::Failed || scan.phase == ScanPhase::Partial ? Phase::Failed :
        scan.phase == ScanPhase::Paused || scan.phase == ScanPhase::Cancelled ? Phase::Stopped :
        scan.phase == ScanPhase::Empty ? Phase::NoMatch : Phase::Succeeded;
    if (state.scanTaskNotice.Update(state.scanTaskGeneration.load(), scanPhase, scanVisible, now)) {
        std::string detail;
        if (scanPhase == Phase::Running) {
            const char* stage = L(ScanUi_Finalizing);
            switch (scan.phase) {
                case ScanPhase::Counting: stage = L(ScanUi_Counting); break;
                case ScanPhase::Ingesting: stage = L(ScanUi_Ingesting); break;
                case ScanPhase::Waveforms: stage = L(ScanUi_Waveforms); break;
                case ScanPhase::Saving: stage = L(ScanUi_Saving); break;
                case ScanPhase::Revoking: stage = L(ScanUi_Revoking); break;
                case ScanPhase::CancellingKeepingCommitted: stage = L(ScanUi_CancelKeepingCommitted); break;
                default: break;
            }
            detail = stage;
            if (scan.progressKnown) {
                detail += "  " + std::to_string(scan.current) + " / " + std::to_string(scan.total);
            } else if (scan.phase == ScanPhase::Ingesting || scan.phase == ScanPhase::Counting) {
                detail += "  " + std::to_string(scan.current);
            }
        } else if (scanPhase == Phase::Succeeded) {
            char count[96];
            std::snprintf(count, sizeof(count), L(ScanUi_ImportedFmt), scan.succeeded);
            detail = count;
        } else {
            detail = scanPhase == Phase::Stopped ? L(Task_Stopped) :
                scanPhase == Phase::NoMatch ? L(ScanUi_Empty) : L(Task_Failed);
        }
        rows.push_back({LibraryTaskKind::Scan, scanPhase, L(ScanUi_Title), std::move(detail),
            scanPhase == Phase::Running && scan.progressKnown ? scan.fraction : -1.0f});
    }

    const auto similar = state.manualSimilarityTask ? state.batchFeatureResults.Snapshot()
                                                     : HarkenSearch::BatchFeatureResultSnapshot{};
    const Phase similarPhase = !similar.available ? Phase::Idle :
        similar.running ? Phase::Running :
        !similar.error.empty() || !similar.modelError.empty() || similar.Failed() > 0 ? Phase::Failed :
        similar.stopped ? Phase::Stopped : Phase::Succeeded;
    const int similarVisibleFrame = similarPhase == Phase::Running
        ? state.manualSimilarityProgressVisibleFrame : state.manualSimilarityResultVisibleFrame;
    const bool similarVisible = similarVisibleFrame >= ImGui::GetFrameCount() - 1;
    if (state.manualSimilarityNotice.Update(state.batchFeatureStartGeneration.load(), similarPhase, similarVisible, now)) {
        std::string detail;
        float fraction = -1.0f;
        if (similar.running) {
            const bool stopping = state.batchFeatureCancelRequested.load();
            detail = stopping ? L(ScanUi_StoppingAnalysis) : L(ScanUi_Analyzing);
            if (similar.total > 0) {
                const int progress = similar.VisibleProgress();
                if (similar.IsChecking() && !stopping) detail = FormatSimilarityCheckingProgress(similar);
                else detail += "  " + std::to_string(progress) + " / " + std::to_string(similar.total);
                fraction = std::clamp(static_cast<float>(progress) / similar.total, 0.0f, 1.0f);
            }
        } else {
            detail = similarPhase == Phase::Stopped ? L(Task_Stopped) :
                similarPhase == Phase::Failed ? L(Task_Failed) : L(ScanUi_AnalysisComplete);
        }
        rows.push_back({LibraryTaskKind::Similarity, similarPhase, L(ScanUi_SimilarTitle), std::move(detail), fraction});
    }

    // 波形重建 / 封面重建：没有独立提示生成器，用状态边沿做 3 秒成功短报。
    const auto pushDerivedRow = [&](LibraryTaskKind kind, bool active, int64_t done, int64_t total,
                                    const char* title, bool* wasActive, double* doneAt,
                                    HarkenSearch::LibraryTaskPhase* lastPhase,
                                    bool cancelled = false) {
        if (active) {
            *wasActive = true;
            *doneAt = 0.0;
            std::string detail;
            float fraction = -1.0f;
            if (total > 0) {
                detail = std::to_string(done) + " / " + std::to_string(total);
                fraction = std::clamp(static_cast<float>(done) / static_cast<float>(total), 0.0f, 1.0f);
            } else {
                detail = std::to_string(done);
            }
            rows.push_back({kind, Phase::Running, title, std::move(detail), fraction});
            return;
        }
        if (*wasActive) {
            *wasActive = false;
            *doneAt = now;
            *lastPhase = cancelled ? Phase::Stopped : Phase::Succeeded;
        }
        if (*doneAt > 0.0 && now - *doneAt < 3.0) {
            rows.push_back({kind, *lastPhase, title,
                            *lastPhase == Phase::Stopped ? L(Task_Stopped) : L(Task_Done), -1.0f});
        }
    };

    const bool waveformMenuVisible = state.waveformMenuVisibleFrame >= ImGui::GetFrameCount() - 1;
    if (!state.waveformRebuildActive && !state.waveformRebuildFailures.empty()) {
        state.waveformTaskWasActive = false;
        state.waveformTaskDoneAt = 0.0;
        char detail[96];
        std::snprintf(detail, sizeof(detail), L(ScanUi_FailuresTitleFmt),
                      static_cast<int>(state.waveformRebuildFailures.size()));
        rows.push_back({LibraryTaskKind::Waveform, Phase::Failed, L(Ctx_RebuildWaveform), detail});
    } else {
        pushDerivedRow(LibraryTaskKind::Waveform, state.waveformRebuildActive && !waveformMenuVisible,
                       state.waveformRebuildProgress, state.waveformRebuildTotal,
                       L(Ctx_RebuildWaveform), &state.waveformTaskWasActive, &state.waveformTaskDoneAt,
                       &state.waveformTaskLastPhase,
                       state.waveformRebuildCancel && !state.waveformRebuildActive);
    }
    pushDerivedRow(LibraryTaskKind::Cover, state.coverRebuildActive,
                   state.coverRebuildProgress, state.coverRebuildTotal,
                   L(Set_RebuildCoverIndex), &state.coverTaskWasActive, &state.coverTaskDoneAt,
                   &state.coverTaskLastPhase, state.coverRebuildCancel && !state.coverRebuildActive);

    aura::ui::BackfillNotice backfillNotice;
    try {
        backfillNotice = aura::ui::BuildBackfillNotice(state.backfillQueue.snapshot());
    } catch (...) {
        backfillNotice = {};
    }
    // 标题按真实排队/在途的 kind 写，数字写剩余（排队 + 在途）：
    // 暂停保留后不再用瞬时在途数冒充某一类任务的数量。
    if (backfillNotice.visible && !state.isScanning.load()) {
        const char* backfillTitle = L(Task_BackfillAssets);
        switch (backfillNotice.title) {
            case aura::ui::BackfillNoticeTitle::Covers: backfillTitle = L(Task_BackfillCovers); break;
            case aura::ui::BackfillNoticeTitle::Waveforms: backfillTitle = L(Task_BackfillWaveforms); break;
            case aura::ui::BackfillNoticeTitle::Metadata: backfillTitle = L(Task_BackfillMetadata); break;
            default: break;
        }
        char detail[96];
        std::snprintf(detail, sizeof(detail), L(Task_BackfillRemainingFmt), backfillNotice.remaining);
        rows.push_back({LibraryTaskKind::Backfill, Phase::Running, backfillTitle,
                        detail, -1.0f});
    }

    // Wwise 传输：后台线程执行，这里只读进度快照。
    {
        const auto wwise = aura::wwise::GetWwiseTransferProgress();
        if (wwise.active) {
            state.wwiseTaskWasActive = true;
            state.wwiseTaskDoneAt = 0.0;
            state.wwiseTaskDismissed = false;
            std::string detail = std::to_string(wwise.done) + " / " + std::to_string(wwise.total);
            const float fraction = wwise.total > 0
                ? std::clamp(static_cast<float>(wwise.done) / static_cast<float>(wwise.total), 0.0f, 1.0f)
                : -1.0f;
            rows.push_back({LibraryTaskKind::Wwise, Phase::Running, L(Task_WwiseImport),
                            std::move(detail), fraction});
        } else {
            if (state.wwiseTaskWasActive) {
                state.wwiseTaskWasActive = false;
                state.wwiseTaskDoneAt = now;
            }
            if (!state.wwiseTaskDismissed &&
                state.wwiseTaskDoneAt > 0.0 && now - state.wwiseTaskDoneAt < 3.0) {
                // 失败（聚合错误或条目失败）不能报成完成。
                const bool wwiseFailed = wwise.failed;
                char failedDetail[64];
                if (wwiseFailed && wwise.failedCount > 0) {
                    std::snprintf(failedDetail, sizeof(failedDetail), L(Task_WwiseFailedFmt), wwise.failedCount);
                } else {
                    std::snprintf(failedDetail, sizeof(failedDetail), "%s", L(Task_Failed));
                }
                rows.push_back({LibraryTaskKind::Wwise,
                                wwiseFailed ? Phase::Failed : Phase::Succeeded,
                                L(Task_WwiseImport),
                                wwiseFailed ? failedDetail : L(Task_Done), -1.0f});
            }
        }
    }

    // 批量改元数据：后台会话执行，这里只读进度快照。
    // 起止边界由 StartMetadataBatch / PumpMetadataBatch 记，不靠这里是否恰好看到运行中。
    {
        const auto batch = state.metadataBatch.Snapshot();
        if (batch.active) {
            std::string detail;
            float fraction = -1.0f;
            if (batch.verifying) {
                // 预检阶段没有可信百分比：走等待条，只说清在核对哪一条。
                char verifying[96];
                std::snprintf(verifying, sizeof(verifying), L(Task_MetadataPreparingFmt),
                              batch.done, std::max(batch.total, batch.done));
                detail = verifying;
            } else if (batch.total > 0) {
                detail = std::to_string(batch.done) + " / " + std::to_string(batch.total);
                fraction = std::clamp(static_cast<float>(batch.done) /
                                      static_cast<float>(batch.total), 0.0f, 1.0f);
            } else {
                detail = std::to_string(batch.done);
            }
            if (batch.cancelRequested) detail = std::string(L(Task_MetadataCancelRequested)) + "  " + detail;
            rows.push_back({LibraryTaskKind::Metadata, Phase::Running, L(Task_MetadataBatch),
                            std::move(detail), fraction});
        } else {
            // 失败一直留着等人读；成功和取消 3 秒淡出。
            const bool keptFailure = state.metadataTaskLastPhase == Phase::Failed;
            if (!state.metadataTaskDismissed && state.metadataTaskDoneAt > 0.0 &&
                (keptFailure || now - state.metadataTaskDoneAt < 3.0)) {
                std::string detail;
                const Phase last = state.metadataTaskLastPhase;
                if (last == Phase::Succeeded) {
                    char applied[96];
                    std::snprintf(applied, sizeof(applied), L(Task_MetadataAppliedFmt),
                                  state.metadataTaskAppliedCount);
                    detail = applied;
                } else if (last == Phase::Stopped) {
                    detail = L(Task_MetadataCancelled);
                } else {
                    detail = L(Task_Failed);
                }
                rows.push_back({LibraryTaskKind::Metadata, last, L(Task_MetadataBatch),
                                std::move(detail), -1.0f});
            }
        }
    }

    // 单通道导出：聚合进行中作业的写样本进度。
    {
        uint64_t exportDone = 0;
        uint64_t exportTotal = 0;
        int exportJobs = 0;
        for (const auto& job : state.channelExportJobs) {
            if (!job.progress) continue;
            exportDone += job.progress->writtenFrames.load(std::memory_order_relaxed);
            exportTotal += job.progress->totalFrames.load(std::memory_order_relaxed);
            ++exportJobs;
        }
        const bool exportActive = exportJobs > 0 && !state.channelExportJobs.empty();
        if (exportActive) {
            state.exportTaskWasActive = true;
            state.exportTaskDoneAt = 0.0;
            char channels[64];
            std::snprintf(channels, sizeof(channels), L(Task_ExportChannelFmt), exportJobs);
            std::string detail = channels;
            float fraction = -1.0f;
            if (exportTotal > 0) {
                char buffer[64];
                std::snprintf(buffer, sizeof(buffer), "%d%%",
                              static_cast<int>(100.0 * static_cast<double>(exportDone) /
                                               static_cast<double>(exportTotal) + 0.5));
                detail = std::string(channels) + "  " + buffer;
                fraction = static_cast<float>(static_cast<double>(exportDone) /
                                              static_cast<double>(exportTotal));
            }
            rows.push_back({LibraryTaskKind::Export, Phase::Running, L(Task_ExportAudio),
                            std::move(detail), fraction});
        } else {
            if (state.exportTaskWasActive) {
                state.exportTaskWasActive = false;
                state.exportTaskDoneAt = now;
            }
            if (state.exportTaskDoneAt > 0.0 && now - state.exportTaskDoneAt < 3.0) {
                rows.push_back({LibraryTaskKind::Export, Phase::Succeeded, L(Task_ExportAudio),
                                L(Task_Done), -1.0f});
            }
        }
    }

    // 应用更新下载：读取更新模块的字节计数，更新中心窗口可见时不重复显示。
    {
        using HarkenSearch::LibraryTaskPhase;
        const auto update = aris::update::GetHarkenSearchUpdateUiState();
        const bool updateDownloading = update.phase == aris::update::HarkenSearchUpdateUiPhase::Downloading;
        const bool updateVisible = state.showUpdateCenter;
        if (update.phase != aris::update::HarkenSearchUpdateUiPhase::Error) state.updateTaskDismissed = false;
        if (update.SuppressesDownloadNotice()) {
            state.updateTaskWasActive = false;
            state.updateTaskDoneAt = 0.0;
            state.updateTaskDismissed = false;
        } else if (updateDownloading) {
            state.updateTaskWasActive = true;
            state.updateTaskDoneAt = 0.0;
            std::string detail;
            float fraction = -1.0f;
            if (update.totalBytes > 0) {
                const double doneMb = static_cast<double>(update.downloadedBytes) / (1024.0 * 1024.0);
                const double totalMb = static_cast<double>(update.totalBytes) / (1024.0 * 1024.0);
                char buffer[96];
                std::snprintf(buffer, sizeof(buffer), "%.1f / %.1f MB", doneMb, totalMb);
                detail = buffer;
                fraction = std::clamp(static_cast<float>(doneMb / totalMb), 0.0f, 1.0f);
            } else {
                char buffer[64];
                std::snprintf(buffer, sizeof(buffer), "%.1f MB",
                              static_cast<double>(update.downloadedBytes) / (1024.0 * 1024.0));
                detail = buffer;
            }
            if (!updateVisible) {
                rows.push_back({LibraryTaskKind::Update, Phase::Running, L(Task_DownloadUpdate),
                                std::move(detail), fraction});
            }
        } else {
            if (state.updateTaskWasActive) {
                state.updateTaskWasActive = false;
                state.updateTaskDoneAt = now;
            }
            const bool failed = update.phase == aris::update::HarkenSearchUpdateUiPhase::Error;
            if (!updateVisible && !state.updateTaskDismissed &&
                (failed || (state.updateTaskDoneAt > 0.0 && now - state.updateTaskDoneAt < 3.0))) {
                rows.push_back({LibraryTaskKind::Update, failed ? Phase::Failed : Phase::Succeeded,
                                L(Task_DownloadUpdate),
                                failed ? (update.lastError.empty() ? L(Task_Failed) : update.lastError.c_str())
                                       : L(Task_Done),
                                -1.0f});
            }
        }
    }

    // 最多显示 3 条：运行中优先，其次失败，最后完成。
    // 被挤掉的完成态派生任务不开始 3 秒倒计时，等它有位置时再显示。
    if (rows.size() > 3) {
        const auto priority = [](HarkenSearch::LibraryTaskPhase phase) {
            if (phase == Phase::Running) return 0;
            if (phase == Phase::Failed) return 1;
            if (phase == Phase::Stopped) return 2;
            return 3;
        };
        std::stable_sort(rows.begin(), rows.end(),
            [&](const LibraryTaskRow& a, const LibraryTaskRow& b) {
                return priority(a.phase) < priority(b.phase);
            });
        rows.resize(3);
    }

    return rows;
}

void DrawLibraryTaskToasts(AppState& state, const std::vector<LibraryTaskRow>& rows) {
    using Phase = HarkenSearch::LibraryTaskPhase;
    if (rows.empty()) return;

    const auto* viewport = ImGui::GetMainViewport();
    const float inset = 16.0f;
    const float width = 300.0f;
    const float rowHeight = 46.0f;
    const float padding = 10.0f;
    const size_t shown = std::min<size_t>(rows.size(), 3);
    const float spacing = ImGui::GetStyle().ItemSpacing.y;
    const float height = padding * 2.0f + rowHeight * static_cast<float>(shown) +
        spacing * static_cast<float>(shown > 0 ? shown - 1 : 0);

    ImGui::SetNextWindowPos(
        ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - inset,
               viewport->WorkPos.y + viewport->WorkSize.y - inset),
        ImGuiCond_Always, ImVec2(1.0f, 1.0f));
    ImGui::SetNextWindowSize(ImVec2(width, height), ImGuiCond_Always);

    const auto modules = ResolveThemeModuleColors(ThemeColors::current());
    ImGui::PushStyleColor(ImGuiCol_WindowBg, modules.surface.toolbar);
    ImGui::PushStyleColor(ImGuiCol_Border, modules.surface.border);
    ImGui::PushStyleColor(ImGuiCol_Text, modules.results.text);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(padding, padding));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, spacing));
    ImGui::PushFont(GetUIFontRegular());

    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoDocking;

    if (BeginTransientScrollbarWindow("##LibraryTaskToasts", nullptr, flags)) {
        for (size_t index = 0; index < shown; ++index) {
            const auto& row = rows[index];
            ImGui::PushID(static_cast<int>(row.kind));
            const bool running = row.phase == Phase::Running;
            const bool failed = row.phase == Phase::Failed;
            // 批量改元数据跑着时，× 就是这个任务的停止按钮；其他行保持原样。
            const bool stoppable = running && row.kind == LibraryTaskKind::Metadata;
            const bool closable = failed || stoppable;
            const ImVec2 origin = ImGui::GetCursorScreenPos();
            const float rowWidth = ImGui::GetContentRegionAvail().x;
            auto* draw = ImGui::GetWindowDrawList();

            // 标题行：标题 + 右侧状态（失败可收起，元数据运行中可停止）
            const float textWidth = rowWidth - (closable ? 18.0f : 0.0f);
            draw->PushClipRect(ImVec2(origin.x, origin.y),
                               ImVec2(std::max(origin.x, origin.x + textWidth), origin.y + 20.0f), true);
            draw->AddText(origin, ImGui::GetColorU32(ImGuiCol_Text), row.title);
            const float titleWidth = ImGui::CalcTextSize(row.title).x;
            if (titleWidth + 8.0f < textWidth) {
                draw->AddText(ImVec2(origin.x + titleWidth + 8.0f, origin.y),
                              ImGui::GetColorU32(ImGuiCol_TextDisabled), row.detail.c_str());
            }
            draw->PopClipRect();

            // 失败行的 × 与整行按钮不能叠在一起：ImGui 里同一块矩形只能有一个 item
            // 拿到 hover，谁先谁后都会让提示文案互相覆盖，点击也会跟着飘。
            // 所以 × 先提交，整行按钮在失败行缩短 18px，两边矩形不重叠。
            if (closable) {
                ImGui::SetCursorScreenPos(ImVec2(origin.x + rowWidth - 16.0f, origin.y + 2.0f));
                if (ImGui::InvisibleButton("##close", ImVec2(16.0f, 16.0f))) {
                    if (stoppable) state.RequestMetadataBatchCancel();
                    else if (row.kind == LibraryTaskKind::Scan) state.scanTaskNotice.Dismiss();
                    else if (row.kind == LibraryTaskKind::Similarity) state.manualSimilarityNotice.Dismiss();
                    else if (row.kind == LibraryTaskKind::Waveform) state.waveformRebuildFailures.clear();
                    else if (row.kind == LibraryTaskKind::Update) state.updateTaskDismissed = true;
                    else if (row.kind == LibraryTaskKind::Wwise) state.wwiseTaskDismissed = true;
                    else if (row.kind == LibraryTaskKind::Metadata) state.metadataTaskDismissed = true;
                    else state.folderRemovalNotice.Dismiss();
                }
                if (ImGui::IsItemHovered())
                    HarkenSearch::SetTooltipUngated("%s", stoppable ? L(Task_MetadataStop) : L(Task_Dismiss));
                const ImVec2 closeMin = ImGui::GetItemRectMin();
                const ImVec2 closeMax = ImGui::GetItemRectMax();
                const ImU32 color = ImGui::GetColorU32(ImGuiCol_TextDisabled);
                draw->AddLine(ImVec2(closeMin.x + 4.0f, closeMin.y + 4.0f),
                              ImVec2(closeMax.x - 4.0f, closeMax.y - 4.0f), color, 1.2f);
                draw->AddLine(ImVec2(closeMax.x - 4.0f, closeMin.y + 4.0f),
                              ImVec2(closeMin.x + 4.0f, closeMax.y - 4.0f), color, 1.2f);
            }

            ImGui::SetCursorScreenPos(origin);
            ImGui::InvisibleButton("##row", ImVec2(closable ? rowWidth - 18.0f : rowWidth, 20.0f));
            const bool waveformFailure = row.kind == LibraryTaskKind::Waveform && failed;
            if (ImGui::IsItemHovered()) {
                HarkenSearch::SetTooltipUngated("%s  ·  %s", row.title,
                    waveformFailure ? L(ScanUi_ViewFailures) : row.detail.c_str());
            }
            if (ImGui::IsItemClicked()) {
                if (waveformFailure) {
                    state.showWaveformRebuildFailureDetails = true;
                } else if (!closable) {
                    if (row.kind == LibraryTaskKind::Scan) state.showScanDialog = true;
                    else if (row.kind == LibraryTaskKind::Similarity) state.showScanSimilarityDialog = true;
                }
            }

            // 进度条
            const float barY = origin.y + 26.0f;
            const float barWidth = rowWidth - 44.0f;
            ImGui::SetCursorScreenPos(ImVec2(origin.x, barY));
            if (running) {
                if (row.fraction >= 0.0f) DrawUnifiedProgressBar(row.fraction, ImVec2(barWidth, 4.0f));
                else DrawScanWaitingBar(barWidth, 4.0f);
            } else {
                draw->AddRectFilled(ImVec2(origin.x, barY),
                                    ImVec2(origin.x + barWidth, barY + 4.0f),
                    failed ? ImGui::GetColorU32(ImGuiCol_TextDisabled)
                           : ImGui::GetColorU32(ImGuiCol_TextDisabled, 0.35f), 2.0f);
            }
            if (running && row.fraction >= 0.0f) {
                char percent[16];
                std::snprintf(percent, sizeof(percent), "%d%%", static_cast<int>(row.fraction * 100.0f + 0.5f));
                ImGui::SetCursorScreenPos(ImVec2(origin.x + barWidth + 8.0f, barY - 7.0f));
                ImGui::TextUnformatted(percent);
            }

            ImGui::SetCursorScreenPos(origin);
            ImGui::Dummy(ImVec2(rowWidth, rowHeight));
            ThemeInspector::RegisterLastItem(row.kind == LibraryTaskKind::Removal ? "task.toast.remove" :
                row.kind == LibraryTaskKind::Scan ? "task.toast.scan" :
                row.kind == LibraryTaskKind::Similarity ? "task.toast.similarity" :
                row.kind == LibraryTaskKind::Waveform ? "task.toast.waveform" :
                row.kind == LibraryTaskKind::Cover ? "task.toast.cover" :
                row.kind == LibraryTaskKind::Update ? "task.toast.update" :
                row.kind == LibraryTaskKind::Export ? "task.toast.export" :
                row.kind == LibraryTaskKind::Wwise ? "task.toast.wwise" :
                row.kind == LibraryTaskKind::Metadata ? "task.toast.metadata" : "task.toast.backfill");
            ImGui::PopID();
        }
    }
    ImGui::End();

    ImGui::PopFont();
    ImGui::PopStyleVar(4);
    ImGui::PopStyleColor(3);
}
