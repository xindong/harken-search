#include "RelinkWorkflow.h"

#include "AppState.h"
#include "CoverModule.h"
#include "HarkenSearchMetrics.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "Theme.h"
#include "UIRenderer.h"
#include "UiHostServices.h"
#include "Utils.h"
#include "imgui.h"
#include "ui/TextInk.h"
#include "platform/audio_file_dialog.h"
#include "platform/filesystem.h"
#include "platform/system.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <exception>
#include <thread>
#include <utility>
#include <vector>

namespace aura::ui {
namespace {

static void JoinRelinkThreadWithTimeout(std::thread& worker) {
    if (!worker.joinable()) {
        return;
    }
#ifdef _WIN32
    void* handle = reinterpret_cast<void*>(worker.native_handle());
    if (Platform::WaitForNativeThreadHandle(
            handle, static_cast<uint32_t>(kRelinkShutdownJoinTimeoutMs))) {
        worker.join();
        return;
    }
    worker.detach();
#elif defined(__APPLE__)
    // Tool searches borrow AppState until they exit.
    worker.join();
#else
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::milliseconds(kRelinkShutdownJoinTimeoutMs);
    while (worker.joinable() && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    if (worker.joinable()) {
        worker.detach();
    }
#endif
}

static void DrainRetiredRelinkThreads(AppState& state) {
    for (auto& worker : state.retiredRelinkSearchThreads) {
        JoinRelinkThreadWithTimeout(worker);
    }
    state.retiredRelinkSearchThreads.clear();
}

static void RetireRelinkThread(AppState& state, std::thread& worker) {
    if (worker.joinable()) {
        state.retiredRelinkSearchThreads.emplace_back(std::move(worker));
    }
}

static void RequestRelinkSearchCancel(std::atomic<bool>& cancelFlag) {
    cancelFlag.store(true, std::memory_order_release);
}

static void ArmRelinkSearch(std::atomic<bool>& cancelFlag) {
    cancelFlag.store(false, std::memory_order_release);
}

static const char* RelinkPathUpdateFailureText(
    Database::RelinkPathUpdateStatus status) {
    switch (status) {
        case Database::RelinkPathUpdateStatus::SourceChanged:
            return L(Relink_UpdateSourceChanged);
        case Database::RelinkPathUpdateStatus::TargetUnavailable:
            return L(Relink_UpdateTargetUnavailable);
        case Database::RelinkPathUpdateStatus::PathConflict:
            return L(Relink_UpdatePathConflict);
        case Database::RelinkPathUpdateStatus::Failed:
            return L(Relink_UpdateFailed);
        case Database::RelinkPathUpdateStatus::Updated:
            break;
    }
    return L(Relink_UpdateFailed);
}

bool RelinkUsesAutomaticChoice(const AppState::RelinkToolState& tool,
                               const std::vector<Database::RelinkCandidatePath>& paths) {
    return tool.searchReport.status == Database::RelinkSearchStatus::Completed &&
           paths.size() == 1 && paths.front().matchesRelativePath;
}

int RelinkChoiceIndex(const AppState::RelinkToolState& tool,
                      const Database::RelinkCandidate& record,
                      const std::vector<Database::RelinkCandidatePath>& paths) {
    const auto entry = tool.selectedByOrphanId.find(record.id);
    if (entry == tool.selectedByOrphanId.end()) {
        return RelinkUsesAutomaticChoice(tool, paths) ? 0 : -1;
    }
    const int choice = entry->second;
    return choice >= 0 && choice < static_cast<int>(paths.size()) ? choice : -1;
}

bool RelinkRowInGroup(const AppState::RelinkToolState& tool,
                      const Database::RelinkCandidate& record) {
    return tool.oldRoots.empty() || record.oldRoot == tool.oldRoots[tool.oldRootIndex];
}

void RebuildRelinkRows(AppState::RelinkToolState& tool) {
    tool.visibleRows.clear();
    tool.ready = tool.automatic = tool.pending = tool.missing = 0;
    for (int index = 0; index < static_cast<int>(tool.results.size()); ++index) {
        const auto& [record, paths] = tool.results[index];
        if (!RelinkRowInGroup(tool, record) || tool.updatedIds.count(record.id)) continue;
        const bool chosen = RelinkChoiceIndex(tool, record, paths) >= 0;
        const bool needsReview = !paths.empty() && !chosen;
        if (paths.empty()) ++tool.missing;
        else if (chosen) {
            ++tool.ready;
            if (RelinkUsesAutomaticChoice(tool, paths)) ++tool.automatic;
        }
        else ++tool.pending;
        if (!tool.onlyPending || needsReview) tool.visibleRows.push_back(index);
    }
}

void RebuildRelinkRoots(AppState::RelinkToolState& tool) {
    std::unordered_set<std::string> unique;
    for (const auto& [record, paths] : tool.results) unique.insert(record.oldRoot);
    tool.oldRoots.assign(unique.begin(), unique.end());
    std::sort(tool.oldRoots.begin(), tool.oldRoots.end());
    tool.oldRootIndex = 0;
    RebuildRelinkRows(tool);
}

void StartRelinkSearch(AppState& state, const std::string& folder) {
    auto& tool = state.relinkTool;
    if (tool.databasePath.empty() || tool.databasePath != state.database.getMainDbPath() ||
        tool.scanning || tool.writing) return;
    if (state.relinkToolSearchThread.joinable()) state.relinkToolSearchThread.join();
    tool.scanningRoot = folder;
    tool.failedRootsExpanded = false;
    tool.scanning = true;
    tool.cancelled = false;
    state.relinkToolProgress.Reset();
    state.relinkToolSearchDone.store(false, std::memory_order_relaxed);
    const uint64_t generation =
        state.relinkToolSearchGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
    ArmRelinkSearch(state.relinkToolSearchCancel);
    if (!folder.empty() && state.relinkToolSearchFn) {
        state.relinkToolSearchThread = std::thread(
            state.relinkToolSearchFn, std::ref(state), std::vector<std::string>{folder}, generation);
    } else {
        state.relinkToolSearchThread = std::thread([&state, folder, generation]() {
            Database::RelinkSearchResult report;
            try {
                if (folder.empty()) {
                    report = state.database.inspectMissingRelinkSources(
                        &state.relinkToolSearchCancel, nullptr, &state.relinkToolProgress);
                } else {
                    report = state.database.findBatchRelinkCandidates(
                        folder, &state.relinkToolSearchCancel, nullptr, &state.relinkToolProgress);
                }
            } catch (const std::exception& error) {
                report.status = Database::RelinkSearchStatus::Failed;
                report.errorMessage = error.what();
            }
            auto results = std::move(report.candidates);
            std::lock_guard<std::mutex> lock(state.relinkWorkflowResultMutex);
            if (state.relinkToolSearchGeneration.load(std::memory_order_acquire) != generation) return;
            state.pendingRelinkToolResults = std::move(results);
            state.pendingRelinkToolSearchReport = std::move(report);
            state.pendingRelinkToolGeneration = generation;
            state.relinkToolSearchDone.store(true, std::memory_order_release);
        });
    }
}

void StartRelinkWrite(AppState& state, bool undo) {
    auto& tool = state.relinkTool;
    if (tool.writing || tool.scanning || tool.databasePath != state.database.getMainDbPath()) return;
    std::vector<Database::RelinkPathUpdate> changes;
    if (undo) {
        changes = tool.lastBatch;
    } else {
        changes.reserve(tool.ready);
        for (const auto& [record, paths] : tool.results) {
            if (!RelinkRowInGroup(tool, record) || tool.updatedIds.count(record.id)) continue;
            const int choice = RelinkChoiceIndex(tool, record, paths);
            if (choice >= 0) changes.push_back({record, paths[choice].path});
        }
    }
    if (changes.empty()) return;
    if (state.relinkToolWriteThread.joinable()) state.relinkToolWriteThread.join();
    tool.writing = true;
    tool.undoing = undo;
    tool.writeTotal = changes.size();
    state.relinkToolWriteHandled.store(0, std::memory_order_relaxed);
    state.relinkToolWriteDone.store(false, std::memory_order_relaxed);
    ArmRelinkSearch(state.relinkToolWriteCancel);
    state.relinkToolWriteThread = std::thread([&state, undo, changes = std::move(changes)]() {
        Database::RelinkBatchResult result;
        try {
            result = state.database.applyRelinkBatch(
                changes, undo, &state.relinkToolWriteCancel, &state.relinkToolWriteHandled);
        } catch (const std::exception&) {
            for (const auto& change : changes) {
                result.failures.emplace(change.source.id, Database::RelinkPathUpdateStatus::Failed);
            }
        }
        std::lock_guard<std::mutex> lock(state.relinkWorkflowResultMutex);
        state.pendingRelinkToolWrite = std::move(result);
        state.relinkToolWriteDone.store(true, std::memory_order_release);
    });
}

}  // namespace

static void StartRelinkBannerSearch(AppState& state, const std::string& mp, uint64_t generation) {
    state.relinkBannerSearchScannedEntries.store(0, std::memory_order_release);
    ArmRelinkSearch(state.relinkBannerSearchCancel);
    auto search = [&state, mp, generation]() {
        if (state.relinkBannerSearchFn) {
            state.relinkBannerSearchFn(state, mp, generation);
            return;
        }
        auto roots = state.database.getWatchedRoots();
        auto report = state.database.findRelinkCandidatesDetailed(
            roots,
            &state.relinkBannerSearchCancel,
            &state.relinkBannerSearchScannedEntries);
        std::vector<std::string> cands;
        Database::RelinkCandidateMatches targetMatches;
        for (auto& [cand, paths] : report.candidates) {
            if (cand.dbPath == mp) {
                cands.reserve(paths.size());
                for (const auto& path : paths) cands.push_back(path.path);
                targetMatches.emplace_back(std::move(cand), std::move(paths));
                break;
            }
        }
        report.candidates = std::move(targetMatches);
        if (state.relinkBannerSearchGeneration.load(std::memory_order_acquire) !=
            generation) {
            return;
        }
        std::lock_guard<std::mutex> lock(state.relinkWorkflowResultMutex);
        if (state.relinkBannerSearchGeneration.load(std::memory_order_acquire) !=
            generation) {
            return;
        }
        state.pendingRelinkCandidates = std::move(cands);
        state.pendingRelinkBannerSearchReport = std::move(report);
        state.pendingRelinkBannerGeneration = generation;
        state.relinkBannerSearchDone.store(true, std::memory_order_release);
    };
#ifdef __APPLE__
    state.relinkBannerSearchTask = std::async(std::launch::async, std::move(search));
#else
    state.relinkBannerSearchThread = std::thread(std::move(search));
#endif
}

void PumpAudioLoadFailure(AppState& state) {
    std::string loadErr = state.audioEngine.getLastLoadError();
    if (loadErr.empty()) return;

    const std::string failedPath = state.pendingAudioTargetPath;
    state.clearPendingAudioTarget();
    const bool missingOnDisk = !failedPath.empty() &&
        Platform::FileSystem::ProbePath(failedPath) ==
            Platform::FileSystem::PathStatus::Missing;
    if (missingOnDisk) {
        AudioRecord missingRecord;
        missingRecord.filePath = failedPath;
        missingRecord.fileName = PathToUtf8(Utf8ToPath(failedPath).filename());
        for (const auto& candidate : state.searchResults) {
            if (candidate.filePath == failedPath) {
                missingRecord = candidate;
                break;
            }
        }
        EvaluateRelinkForRecord(state, missingRecord);
    } else {
        state.loadErrorToast = std::move(loadErr);
        state.loadErrorToastUntil = ImGui::GetTime() + 5.0;
    }
}

void EvaluateRelinkForRecord(AppState& state, const AudioRecord& record) {
#ifdef __APPLE__
    state.relinkBannerSearchQueued = false;
#endif
    RequestRelinkSearchCancel(state.relinkBannerSearchCancel);
    [[maybe_unused]] const uint64_t generation =
        state.relinkBannerSearchGeneration.fetch_add(
            1, std::memory_order_acq_rel) + 1;
    if (state.relinkIgnoredThisSession.count(record.filePath) ||
        state.relinkDeferredThisSession) {
        return;
    }

    bool fileMissing = false;
    try {
        fileMissing = !Platform::FileSystem::Exists(record.filePath);
    } catch (...) {
        fileMissing = true;
    }

    if (!fileMissing) {
        if (state.relinkBanner.visible &&
            state.relinkBanner.missingPath == record.filePath) {
            state.relinkBanner.visible = false;
            state.relinkBanner.promptPending = false;
        }
        return;
    }

    const bool wasVisible = state.relinkBanner.visible;
    const bool pathChanged = state.relinkBanner.missingPath != record.filePath;
    state.relinkBanner.visible = true;
    state.relinkBanner.promptPending = !wasVisible || pathChanged;
    state.relinkBanner.missingPath = record.filePath;
    state.relinkBanner.searching = true;
    state.relinkBanner.candidates.clear();
    state.relinkBanner.searchReport = {};
    state.relinkBanner.searchReport.status = Database::RelinkSearchStatus::Searching;
    state.relinkBanner.selectedCandidate = 0;
    state.relinkBannerSearchDone.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(state.relinkWorkflowResultMutex);
        state.pendingRelinkCandidates.clear();
        state.pendingRelinkBannerSearchReport = {};
        state.pendingRelinkBannerGeneration = 0;
    }

#ifdef __APPLE__
    // The render loop starts the newest request once the cancelled search exits.
    state.relinkBannerSearchQueued = true;
#else
    RetireRelinkThread(state, state.relinkBannerSearchThread);
    DrainRetiredRelinkThreads(state);
    StartRelinkBannerSearch(state, record.filePath, generation);
#endif
}

bool PumpRelinkWorkflow(AppState& state) {
#ifdef __APPLE__
    if (state.relinkBannerSearchQueued && state.relinkBanner.visible &&
        (!state.relinkBannerSearchTask.valid() ||
         state.relinkBannerSearchTask.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
        state.relinkBannerSearchQueued = false;
        StartRelinkBannerSearch(state, state.relinkBanner.missingPath,
                                state.relinkBannerSearchGeneration.load(std::memory_order_acquire));
    }
#endif
    auto& tool = state.relinkTool;
    bool refreshSearch = false;
    if (state.panelRelink.visible || tool.scanning || tool.writing) {
        const auto databasePath = state.database.getMainDbPath();
        if (tool.databasePath != databasePath && !tool.scanning && !tool.writing) {
            tool = AppState::RelinkToolState{};
            tool.databasePath = databasePath;
        }
        if (!state.panelRelink.visible || tool.databasePath != databasePath) {
            if (tool.scanning) RequestRelinkSearchCancel(state.relinkToolSearchCancel);
            if (tool.writing) RequestRelinkSearchCancel(state.relinkToolWriteCancel);
        }
    }
    if (state.relinkBannerSearchDone.exchange(false)) {
        std::vector<std::string> candidates;
        Database::RelinkSearchResult searchReport;
        uint64_t generation = 0;
        {
            std::lock_guard<std::mutex> lock(state.relinkWorkflowResultMutex);
            generation = state.pendingRelinkBannerGeneration;
            candidates = std::move(state.pendingRelinkCandidates);
            searchReport = std::move(state.pendingRelinkBannerSearchReport);
            state.pendingRelinkBannerGeneration = 0;
        }
        if (generation == state.relinkBannerSearchGeneration.load(
                std::memory_order_acquire)) {
            state.relinkBanner.searching = false;
            state.relinkBanner.candidates = std::move(candidates);
            state.relinkBanner.searchReport = std::move(searchReport);
        }
    }
    if (state.relinkToolSearchDone.exchange(
            false, std::memory_order_acquire)) {
        decltype(state.relinkTool.results) results;
        Database::RelinkSearchResult searchReport;
        uint64_t generation = 0;
        {
            std::lock_guard<std::mutex> lock(state.relinkWorkflowResultMutex);
            generation = state.pendingRelinkToolGeneration;
            results = std::move(state.pendingRelinkToolResults);
            searchReport = std::move(state.pendingRelinkToolSearchReport);
            state.pendingRelinkToolGeneration = 0;
        }
        if (generation == state.relinkToolSearchGeneration.load(
                std::memory_order_acquire)) {
            state.relinkTool.scanning = false;
            using SearchStatus = Database::RelinkSearchStatus;
            tool.cancelled = searchReport.status == SearchStatus::Cancelled ||
                state.relinkToolSearchCancel.load(std::memory_order_acquire);
            if (!tool.cancelled && tool.databasePath == state.database.getMainDbPath()) {
                state.relinkTool.results = std::move(results);
                tool.searchReport = std::move(searchReport);
                tool.searchRoot = std::move(tool.scanningRoot);
                tool.selectedByOrphanId.clear();
                tool.updateFailures.clear();
                tool.updatedIds.clear();
                tool.lastSuccess = -1;
                tool.onlyPending = !tool.searchRoot.empty();
                RebuildRelinkRoots(tool);
            }
            std::snprintf(tool.folderInput, sizeof(tool.folderInput), "%s", tool.searchRoot.c_str());
        }
    }
    if (state.relinkToolWriteDone.exchange(false, std::memory_order_acquire)) {
        Database::RelinkBatchResult result;
        {
            std::lock_guard<std::mutex> lock(state.relinkWorkflowResultMutex);
            result = std::move(state.pendingRelinkToolWrite);
        }
        tool.writing = false;
        if (tool.databasePath == state.database.getMainDbPath()) {
            tool.lastSuccess = static_cast<int>(result.updated.size());
            tool.lastUnchanged = static_cast<int>(tool.writeTotal - result.updated.size());
            tool.updateFailures = std::move(result.failures);
            refreshSearch = !result.updated.empty();
            for (const auto& update : result.updated) {
                if (tool.undoing) tool.updatedIds.erase(update.source.id);
                else tool.updatedIds.insert(update.source.id);
            }
            if (tool.undoing) {
                std::unordered_set<int> restored;
                for (const auto& update : result.updated) restored.insert(update.source.id);
                tool.lastBatch.erase(std::remove_if(tool.lastBatch.begin(), tool.lastBatch.end(),
                    [&restored](const auto& update) { return restored.count(update.source.id) != 0; }),
                    tool.lastBatch.end());
            } else if (!result.updated.empty()) {
                tool.lastBatch = std::move(result.updated);
            }
            if (!tool.undoing) {
                for (const auto& failure : tool.updateFailures) {
                    tool.selectedByOrphanId.insert_or_assign(failure.first, -1);
                }
            }
            if (refreshSearch) {
                std::vector<std::string> coverPaths;
                const auto& written = tool.undoing ? result.updated : tool.lastBatch;
                coverPaths.reserve(written.size() * 2);
                for (const auto& update : written) {
                    coverPaths.push_back(update.source.dbPath);
                    coverPaths.push_back(update.targetPath);
                }
                CoverModule::InvalidateFileCoverCaches(coverPaths);
            }
            RebuildRelinkRows(tool);
        }
    }
    return refreshSearch;
}

void ShutdownRelinkWorkflow(AppState& state) {
    state.relinkBannerSearchGeneration.fetch_add(1, std::memory_order_acq_rel);
    state.relinkToolSearchGeneration.fetch_add(1, std::memory_order_acq_rel);
    state.relinkBannerSearchDone.store(false, std::memory_order_release);
    state.relinkToolSearchDone.store(false, std::memory_order_release);
    RequestRelinkSearchCancel(state.relinkBannerSearchCancel);
    RequestRelinkSearchCancel(state.relinkToolSearchCancel);
    RequestRelinkSearchCancel(state.relinkToolWriteCancel);
    if (state.relinkToolWriteThread.joinable()) state.relinkToolWriteThread.join();

#ifdef __APPLE__
    state.relinkBannerSearchQueued = false;
    if (state.relinkBannerSearchTask.valid()) {
        state.relinkBannerSearchTask.wait();
    }
#else
    RetireRelinkThread(state, state.relinkBannerSearchThread);
#endif
    RetireRelinkThread(state, state.relinkToolSearchThread);
    DrainRetiredRelinkThreads(state);
    {
        std::lock_guard<std::mutex> lock(state.relinkWorkflowResultMutex);
        state.pendingRelinkCandidates.clear();
        state.pendingRelinkToolResults.clear();
        state.pendingRelinkBannerSearchReport = {};
        state.pendingRelinkToolSearchReport = {};
        state.pendingRelinkBannerGeneration = 0;
        state.pendingRelinkToolGeneration = 0;
        state.pendingRelinkToolWrite = {};
    }
    state.relinkToolWriteDone.store(false, std::memory_order_release);
    state.relinkTool.writing = false;
    state.relinkBanner.searching = false;
    state.relinkTool.scanning = false;
}

bool RenderRelinkBanner(AppState& state) {
    if (!state.relinkBanner.visible) return false;

    static constexpr const char* kRelinkPromptId = u8"音效关联文件丢失##RelinkPrompt";
    if (state.relinkBanner.promptPending) {
        ImGui::OpenPopup(kRelinkPromptId);
        state.relinkBanner.promptPending = false;
    }

    bool refreshSearch = false;
    ImGui::SetNextWindowSize(ImVec2(560.0f, 0.0f), ImGuiCond_FirstUseEver);
    if (aura::ui::BeginAlertDialog(kRelinkPromptId, L(Relink_MissingFileHeader),
                                   ImGuiWindowFlags_None)) {
        ImGui::TextWrapped("%s", state.relinkBanner.missingPath.c_str());
        ImGui::Spacing();
        ImGui::TextWrapped(L(Relink_ChooseActionHint));
        ImGui::Spacing();

        const float buttonHeight = metrics::kHeightSm;
        const float buttonPadY = std::max(0.0f, (buttonHeight - ImGui::GetFontSize()) * 0.5f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(metrics::kPadXSm, buttonPadY));
        const ImVec2 buttonMinimum(0.0f, buttonHeight);
        const ImVec2 laterSize = FittedActionButtonSize(L(Relink_RemindLaterBtn), buttonMinimum);
        const ImVec2 settingsSize = FittedActionButtonSize(L(Relink_OpenSettingsBtn), buttonMinimum);
        const ImVec2 skipSize = FittedActionButtonSize(L(Relink_SkipThisBtn), buttonMinimum);
        const float actionsRight = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        if (ActionButton(L(Relink_RemindLaterBtn), laterSize, ButtonVariant::Secondary)) {
            RequestRelinkSearchCancel(state.relinkBannerSearchCancel);
            state.relinkBannerSearchGeneration.fetch_add(1, std::memory_order_acq_rel);
            state.relinkDeferredThisSession = true;
            state.relinkBanner.visible = false;
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::GetItemRectMax().x + gap + settingsSize.x <= actionsRight) ImGui::SameLine();
        if (ActionButton(L(Relink_OpenSettingsBtn), settingsSize, ButtonVariant::PrimarySearch)) {
            RequestRelinkSearchCancel(state.relinkBannerSearchCancel);
            state.relinkBanner.visible = false;
            state.openRelinkMaintenanceSettings = true;
            state.showSettingsDialog = true;
            ImGui::CloseCurrentPopup();
        }
        if (ImGui::GetItemRectMax().x + gap + skipSize.x <= actionsRight) ImGui::SameLine();
        if (ActionButton(L(Relink_SkipThisBtn), skipSize, ButtonVariant::Quiet)) {
            RequestRelinkSearchCancel(state.relinkBannerSearchCancel);
            state.relinkBannerSearchGeneration.fetch_add(1, std::memory_order_acq_rel);
            state.relinkIgnoredThisSession.insert(state.relinkBanner.missingPath);
            state.relinkBanner.visible = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::PopStyleVar();
        aura::ui::EndAlertDialog();
    }
    return refreshSearch;
}

void StartRelinkToolScan(AppState& state) {
    auto& tool = state.relinkTool;
    const auto folder = tool.searchRoot;
    if (!tool.scanning && !tool.writing && tool.databasePath != state.database.getMainDbPath()) {
        tool = AppState::RelinkToolState{};
        tool.databasePath = state.database.getMainDbPath();
    }
    StartRelinkSearch(state, folder);
}

namespace {
unsigned g_relinkToolRenderedFrame = 0;
}

unsigned RelinkToolRenderedFrame() { return g_relinkToolRenderedFrame; }

bool IsRelinkAudition(const AppState& state) {
    const auto token = state.relinkTool.auditionLoadToken;
    return token != 0 && state.audioEngine.currentLoadToken() == token;
}

static void StartRelinkAudition(AppState& state, const std::string& path, float position = -1.0f) {
    auto& tool = state.relinkTool;
    if (position >= 0.0f && IsRelinkAudition(state) && tool.auditionPath == path) {
        if (state.audioEngine.isLoadFilePending()) {
            state.audioEngine.seekToPosition(position);
            return;
        }
        if (state.audioEngine.getLoadedFilePath() == path) {
            state.audioEngine.seekToPosition(position);
            if (!state.audioEngine.isPlaying()) state.audioEngine.play();
            return;
        }
    }
    state.audioEngine.stop();
    state.clearPendingAudioTarget();
    state.uiState.pendingMiniWaveSeekPos = -1.0f;
    const auto previous = state.audioEngine.currentLoadToken();
    state.audioEngine.loadFileAsync(path, true);
    const auto requested = state.audioEngine.currentLoadToken();
    if (requested != previous) {
        tool.auditionPath = path;
        tool.auditionLoadToken = requested;
        if (position >= 0.0f) state.audioEngine.seekToPosition(position);
    }
}

static void RenderRelinkAuditionButton(AppState& state, const std::string& path) {
    auto& tool = state.relinkTool;
    const bool isCandidate = IsRelinkAudition(state) && tool.auditionPath == path;
    const bool playing = isCandidate && !state.audioEngine.isLoadFilePending() &&
        state.audioEngine.getLoadedFilePath() == path && state.audioEngine.isPlaying();
    const bool loading = isCandidate && state.audioEngine.isLoadFilePending();
    ImGui::BeginDisabled(loading);
    if (SmallActionButton(playing ? L(Relink_StopAudition) : L(Relink_Audition), ButtonVariant::Quiet)) {
        if (playing) state.audioEngine.stop();
        else StartRelinkAudition(state, path);
    }
    ImGui::EndDisabled();
}


static void RenderRelinkMiniWaveform(AppState& state, const std::string& path, float width,
                                    bool canAudition) {
    width = (std::max)(1.0f, width);
    const float height = ImGui::GetFrameHeight();
    const auto cached = state.waveformCache.find(path);
    if (canAudition) {
        if (cached == state.waveformCache.end() && !state.waveformPendingSet.count(path)) {
            state.addPendingWaveform(path, true);
        }
        state.visibleFilePaths.insert(path);
    }
    if (cached == state.waveformCache.end() || !cached->second.isReady ||
        cached->second.peaks.empty() || cached->second.isFallbackPlaceholder) {
        ImGui::Dummy(ImVec2(width, height));
        return;
    }
    const bool active = canAudition && IsRelinkAudition(state) &&
        state.relinkTool.auditionPath == path && !state.audioEngine.isLoadFilePending() &&
        state.audioEngine.getLoadedFilePath() == path;
    DrawMiniWaveform(cached->second, active ? state.audioEngine.getPlaybackPosition() : -1.0f, width, height);
    if (canAudition && ImGui::IsItemClicked()) {
        const float seek = std::clamp((ImGui::GetMousePos().x - ImGui::GetItemRectMin().x) / width, 0.0f, 1.0f);
        StartRelinkAudition(state, path, seek);
    }
}

void RenderRelinkContent(AppState& state) {
    g_relinkToolRenderedFrame = static_cast<unsigned>(ImGui::GetFrameCount());
    auto& tool = state.relinkTool;

    if (tool.databasePath != state.database.getMainDbPath()) {
        ImGui::TextDisabled("%s", L(Relink_SearchStopping));
        return;
    }
    if (tool.databasePath.empty()) {
        ImGui::TextDisabled("%s", L(Relink_OpenLibraryFirst));
        return;
    }

    const bool busy = tool.scanning || tool.writing;
    const bool needsFolder = tool.searchRoot.empty() && !tool.results.empty();
    const char* scan = L(Relink_ScanMissing);
    const char* browse = L(Relink_SelectNewFolder);
    const auto& style = ImGui::GetStyle();
    const float availableWidth = ImGui::GetContentRegionAvail().x;
    const float actionsWidth = ImGui::CalcTextSize(scan).x + ImGui::CalcTextSize(browse).x +
        style.FramePadding.x * 4.0f + style.ItemSpacing.x;
    ImGui::BeginDisabled(busy);
    const bool scanClicked = ActionButton(scan, ImVec2(0, 0),
        needsFolder ? ButtonVariant::Secondary : ButtonVariant::PrimarySearch);
    if (availableWidth >= actionsWidth) ImGui::SameLine();
    const bool browseClicked = ActionButton(browse, ImVec2(0, 0),
        needsFolder ? ButtonVariant::PrimarySearch : ButtonVariant::Secondary);
    if (scanClicked) StartRelinkSearch(state, {});
    if (browseClicked) {
        const auto* viewport = ImGui::GetWindowViewport();
        void* owner = viewport ? viewport->PlatformHandleRaw : nullptr;
        const auto folder = Platform::BrowseFolderDialogModern(
            owner ? owner : HarkenSearch::UiHost::MainWindowOwner(), browse);
        if (!folder.empty()) {
            std::snprintf(tool.folderInput, sizeof(tool.folderInput), "%s", folder.c_str());
            StartRelinkSearch(state, folder);
        }
    }
    ImGui::SetNextItemWidth(availableWidth);
    if (ImGui::InputTextWithHint("##RelinkFolder", L(Relink_NewFolder), tool.folderInput,
            sizeof(tool.folderInput), ImGuiInputTextFlags_EnterReturnsTrue) && tool.folderInput[0]) {
        StartRelinkSearch(state, tool.folderInput);
    }
    ImGui::EndDisabled();
    ImGui::Spacing();

    using SearchStatus = Database::RelinkSearchStatus;
    const auto status = tool.searchReport.status;
    if (tool.scanning) {
        ImGui::TextDisabled(tool.scanningRoot.empty() ? L(Relink_InspectingFmt) : L(Relink_SearchingFmt),
            static_cast<unsigned long long>(state.relinkToolProgress.scannedEntries.load(std::memory_order_acquire)));
    } else if (tool.writing) {
        ImGui::TextDisabled("%llu / %llu",
            static_cast<unsigned long long>(state.relinkToolWriteHandled.load(std::memory_order_acquire)),
            static_cast<unsigned long long>(tool.writeTotal));
    } else if (tool.cancelled) {
        ImGui::TextDisabled(L(Relink_SearchCancelledFmt),
            static_cast<unsigned long long>(state.relinkToolProgress.scannedEntries.load(std::memory_order_acquire)));
    } else if (status == SearchStatus::Failed) {
        ImGui::TextColored(ThemeColors::current().meterWarning, "%s",
            tool.searchReport.errorMessage.empty() ? L(Relink_SearchFailedFallback) : tool.searchReport.errorMessage.c_str());
    } else if (status == SearchStatus::PartialFailure) {
        ImGui::TextColored(ThemeColors::current().meterWarning, L(Relink_SearchPartialFailureFmt),
            static_cast<unsigned long long>(tool.searchReport.scannedEntries), tool.searchReport.failedRoots.size());
        if (!tool.searchReport.failedRoots.empty()) {
            ImGui::SameLine();
            if (SmallActionButton(tool.failedRootsExpanded ? L(Relink_HideFailedRoots) :
                    L(Relink_ShowFailedRoots), ButtonVariant::Quiet)) {
                tool.failedRootsExpanded = !tool.failedRootsExpanded;
            }
            if (tool.failedRootsExpanded) {
                for (const auto& root : tool.searchReport.failedRoots) ImGui::TextWrapped("%s", root.c_str());
            }
        }
    } else if (tool.lastSuccess >= 0) {
        ImGui::Text(tool.undoing ? L(Relink_UndoResultFmt) : L(Relink_WriteResultFmt),
            tool.lastSuccess, tool.lastUnchanged);
    }

    const bool hasActions = tool.scanning || tool.writing || tool.ready > 0 || !tool.lastBatch.empty();
    if (!tool.scanning && !tool.writing &&
        (status == SearchStatus::Completed || status == SearchStatus::PartialFailure)) {
        const bool inspection = tool.searchRoot.empty();
        ImGui::BeginDisabled(tool.scanning || tool.writing);
        if (tool.oldRoots.size() > 1) {
            const auto& root = tool.oldRoots[tool.oldRootIndex];
            ImGui::SetNextItemWidth((std::min)(ImGui::GetContentRegionAvail().x, 340.0f));
            if (ImGui::BeginCombo("##RelinkOldRoot", root.empty() ? L(Relink_MissingFiles) : root.c_str())) {
                for (int index = 0; index < static_cast<int>(tool.oldRoots.size()); ++index) {
                    ImGui::PushID(index);
                    const auto& oldRoot = tool.oldRoots[index];
                    if (ImGui::Selectable(oldRoot.empty() ? L(Relink_MissingFiles) : oldRoot.c_str(), index == tool.oldRootIndex)) {
                        tool.oldRootIndex = index;
                        RebuildRelinkRows(tool);
                    }
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        }
        if (inspection || tool.results.empty()) {
            const auto checked = static_cast<unsigned long long>(tool.searchReport.scannedEntries);
            if (tool.missing > 0 || tool.searchReport.unverifiedSources > 0) {
                ImGui::TextDisabled(L(Relink_InspectionResultFmt), tool.missing, checked);
            } else {
                ImGui::TextDisabled(L(Relink_NoMissingRecordsFmt), checked);
            }
            if (tool.searchReport.unverifiedSources > 0) {
                ImGui::TextColored(ThemeColors::current().meterWarning, L(Relink_UnverifiedFmt),
                    static_cast<unsigned long long>(tool.searchReport.unverifiedSources));
            }
        } else if ((tool.ready + tool.pending + tool.missing) > 0) {
            char pending[128];
            char kept[128];
            std::snprintf(pending, sizeof(pending), L(Relink_PendingFmt), tool.pending);
            std::snprintf(kept, sizeof(kept), L(Relink_KeepFmt), tool.missing);
            ImGui::TextWrapped("%s %d · %s · %s", L(Relink_AutoMatch), tool.automatic, pending, kept);
            const char* detailLabel = tool.onlyPending ? L(Relink_ShowAll) : L(Relink_OnlyPending);
            const float detailWidth = ImGui::CalcTextSize(detailLabel).x + style.FramePadding.x * 2.0f;
            if (ImGui::GetItemRectSize().x + detailWidth + style.ItemSpacing.x <= availableWidth) {
                ImGui::SameLine();
            }
            const bool toggleDetail = SmallActionButton(detailLabel, ButtonVariant::Quiet);
            if (toggleDetail) {
                tool.onlyPending = !tool.onlyPending;
                RebuildRelinkRows(tool);
            }
        }

        const float rowHeight = ImGui::GetFrameHeight() + 2.0f * style.CellPadding.y;
        const float availableTableHeight = (std::max)(64.0f, ImGui::GetContentRegionAvail().y -
            (hasActions ? ImGui::GetFrameHeightWithSpacing() : 0.0f));
        const float populatedTableHeight = rowHeight * static_cast<float>(tool.visibleRows.size() + 1) +
            2.0f * style.CellPadding.y;
        const float tableHeight = (std::min)(availableTableHeight, populatedTableHeight);
        if (!tool.visibleRows.empty() && ImGui::BeginTable("##RelinkResults", inspection ? 3 : 4,
                ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
                ImVec2(0, tableHeight))) {
            if (!inspection) {
                ImGui::TableSetupColumn("##selected", ImGuiTableColumnFlags_WidthFixed,
                    ImGui::GetFrameHeight() + style.CellPadding.x);
            }
            ImGui::TableSetupColumn(L(Relink_MissingFiles), ImGuiTableColumnFlags_WidthStretch, 0.85f);
            ImGui::TableSetupColumn(L(Col_Waveform), ImGuiTableColumnFlags_WidthFixed,
                std::clamp(availableWidth * 0.24f, ImGui::GetFontSize() * 2.5f, ImGui::GetFontSize() * 9.0f));
            ImGui::TableSetupColumn(inspection ? L(FolderTable_OldPath) : L(Relink_NewFolder),
                ImGuiTableColumnFlags_WidthStretch, 1.15f);
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableHeadersRow();
            bool choiceChanged = false;
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(tool.visibleRows.size()), rowHeight);
            while (clipper.Step()) {
                for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                    const auto& [record, paths] = tool.results[tool.visibleRows[index]];
                    const int choice = RelinkChoiceIndex(tool, record, paths);
                    ImGui::PushID(record.id);
                    ImGui::TableNextRow(ImGuiTableRowFlags_None, rowHeight);
                    if (!inspection) ImGui::TableSetColumnIndex(0);
                    if (!inspection && (choice >= 0 || RelinkUsesAutomaticChoice(tool, paths))) {
                        bool checked = choice >= 0;
                        if (ImGui::Checkbox("##RelinkSelected", &checked)) {
                            tool.selectedByOrphanId.insert_or_assign(record.id,
                                checked ? (choice >= 0 ? choice : 0) : -1);
                            choiceChanged = true;
                        }
                    }
                    ImGui::TableSetColumnIndex(inspection ? 0 : 1);
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(record.fileName.c_str());
                    if (HoveredForHelp()) HarkenSearch::SetTooltip("%s", record.dbPath.c_str());

                    if (ImGui::TableSetColumnIndex(inspection ? 1 : 2)) {
                        const float width = ImGui::GetContentRegionAvail().x;
                        if (inspection) {
                            RenderRelinkMiniWaveform(state, record.dbPath, width, false);
                        } else if (choice >= 0 || paths.size() == 1) {
                            RenderRelinkMiniWaveform(state, paths[choice >= 0 ? choice : 0].path, width, true);
                        }
                    }
                    ImGui::TableSetColumnIndex(inspection ? 2 : 3);
                    if (inspection) {
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(record.dbPath.c_str());
                        if (HoveredForHelp()) HarkenSearch::SetTooltip("%s", record.dbPath.c_str());
                    } else if (paths.empty()) {
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextDisabled("%s", L(Relink_NoMatchForFile));
                    } else if (RelinkUsesAutomaticChoice(tool, paths)) {
                        RenderRelinkAuditionButton(state, paths.front().path);
                        ImGui::SameLine();
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextUnformatted(paths.front().path.c_str());
                        if (HoveredForHelp()) HarkenSearch::SetTooltip("%s\n%s",
                            paths.front().path.c_str(), L(Relink_AutoRelativeMatch));
                    } else {
                        const char* label = choice >= 0 ? paths[choice].path.c_str() : L(Relink_ChooseCandidate);
                        if (choice >= 0) {
                            RenderRelinkAuditionButton(state, paths[choice].path);
                            ImGui::SameLine();
                        }
                        ImGui::SetNextItemWidth((std::max)(1.0f, ImGui::GetContentRegionAvail().x));
                        const bool candidateOpen = ImGui::BeginCombo("##RelinkCandidate", label);
                        if (candidateOpen) {
                            if (choice >= 0 && ImGui::Selectable(L(Relink_NoMatchForFile), false)) {
                                tool.selectedByOrphanId.insert_or_assign(record.id, -1);
                                choiceChanged = true;
                            }
                            ImGuiListClipper choices;
                            choices.Begin(static_cast<int>(paths.size()));
                            while (choices.Step()) {
                                for (int candidate = choices.DisplayStart; candidate < choices.DisplayEnd; ++candidate) {
                                    ImGui::PushID(candidate);
                                    RenderRelinkAuditionButton(state, paths[candidate].path);
                                    ImGui::SameLine();
                                    RenderRelinkMiniWaveform(state, paths[candidate].path, ImGui::GetFontSize() * 5.0f, true);
                                    ImGui::SameLine();
                                    if (ImGui::Selectable(paths[candidate].path.c_str(), choice == candidate)) {
                                        tool.selectedByOrphanId.insert_or_assign(record.id, candidate);
                                        choiceChanged = true;
                                    }
                                    ImGui::PopID();
                                }
                            }
                            ImGui::EndCombo();
                        }
                        if (HoveredForHelp()) HarkenSearch::SetTooltip("%s", L(Relink_ManualMatch));
                    }
                    const auto failure = tool.updateFailures.find(record.id);
                    if (failure != tool.updateFailures.end() && HoveredForHelp()) {
                        HarkenSearch::SetTooltip("%s", RelinkPathUpdateFailureText(failure->second));
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndTable();
            if (choiceChanged) RebuildRelinkRows(tool);
        }
        ImGui::EndDisabled();
    }
    if (tool.scanning || tool.writing) {
        const bool stop = ActionButton(tool.scanning ? L(Relink_CancelSearch) : L(Relink_StopWrite),
            ImVec2(0, 0), ButtonVariant::Quiet);
        if (stop) {
            if (tool.scanning) RequestRelinkSearchCancel(state.relinkToolSearchCancel);
            else RequestRelinkSearchCancel(state.relinkToolWriteCancel);
        }
    } else {
        const bool canUndo = !tool.lastBatch.empty();
        if (canUndo) {
            const bool undo = ActionButton(L(Relink_UndoLatest), ImVec2(0, 0), ButtonVariant::Quiet);
            if (undo) StartRelinkWrite(state, true);
        }
        if (tool.ready > 0 && !tool.writing) {
            char label[128];
            std::snprintf(label, sizeof(label), L(Relink_ApplyCountFmt), tool.ready);
            if (canUndo && (ImGui::GetItemRectSize().x + style.ItemSpacing.x +
                ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0f <= availableWidth)) {
                ImGui::SameLine();
            }
            const bool apply = ActionButton(label, ImVec2(0, 0), ButtonVariant::PrimarySearch);
            if (apply) StartRelinkWrite(state, false);
        }
    }
}

} // namespace aura::ui
