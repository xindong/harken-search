// 随机播放和连续播放：随机挑一条没播过的、播完自动接下一条、按批取随机池里的记录。
// 函数体从 main.cpp 原样搬来；入口说明见 RandomPlayback.h，PlayRandomFile 和 UpdateContinuousPlayback 声明在 WindowsMain.h。

#include "RandomPlayback.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "Database.h"
#include "Localization.h"
#include "RelinkWorkflow.h"
#include "UIRenderer.h"
#include "WindowsMain.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

// Play a random file from current results (fast! no database query)
// Prioritize files with cached waveforms for smoother experience
void PlayRandomFile(AppState& state) {
    // Use current search results directly - FAST!
    if (state.searchResults.empty()) {
        return;  // No files to choose from
    }

    const size_t totalResults = state.searchResults.size();
    const size_t maxRange = std::min((size_t)200, totalResults);

    // 随机抽样找未播放的（O(1) 每次，不全量扫描，百万级零卡顿）
    std::random_device rd;
    std::mt19937 gen(rd());
    constexpr int kMaxAttempts = 40;
    size_t chosenIdx = 0;
    bool found = false;

    // 第一轮：前 200 条随机抽样找未播放的
    {
        std::uniform_int_distribution<size_t> dist(0, maxRange - 1);
        for (int a = 0; a < kMaxAttempts && !found; a++) {
            size_t idx = dist(gen);
            if (state.playedFileIds.find(state.searchResults[idx].id) == state.playedFileIds.end()) {
                chosenIdx = idx;
                found = true;
            }
        }
    }

    // 第二轮：前 200 大概都播过了，从全范围随机抽
    if (!found && totalResults > maxRange) {
        std::uniform_int_distribution<size_t> dist(0, totalResults - 1);
        for (int a = 0; a < kMaxAttempts && !found; a++) {
            size_t idx = dist(gen);
            if (state.playedFileIds.find(state.searchResults[idx].id) == state.playedFileIds.end()) {
                chosenIdx = idx;
                found = true;
            }
        }
    }

    // 全部播过 — 清空记录，新一轮
    if (!found) {
        state.randomAllPlayed = true;
        state.playedFileIds.clear();
        chosenIdx = std::uniform_int_distribution<size_t>(0, maxRange - 1)(gen);
    }

    const AudioRecord& chosen = state.searchResults[chosenIdx];

    // Load and play!（异步加载，pump 中绑定并 play）
    state.audioEngine.loadFileAsync(chosen.filePath, true);
    ScheduleDeferredWaveformDetail(state, chosen.filePath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
    ResetWaveformZoom(state);
    MarkFilePlayed(state, chosen.filePath, chosen.id);
    state.selectedIndicesSet.clear();
    state.selectedIndicesSet.insert((int)chosenIdx);
    state.beginAudioTargetFromSearchResult((int)chosenIdx);
    state.lastClickedIndex = (int)chosenIdx;
    state.scrollToSelected = true;
    state.syncToTab();
}

void UpdateContinuousPlayback(AppState& state) {
    const bool ended = state.audioEngine.consumeNaturalPlaybackEnd();
    if (!ended || !state.settings.continuousPlayback || aura::ui::IsRelinkAudition(state) ||
        state.viewMode == ViewMode::Browser || state.audioEngine.isLoadFilePending()) {
        return;
    }

    if (state.settings.shufflePlayback) {
        PlayRandomFile(state);
        return;
    }

    for (int nextIndex = state.selectedResultIndex + 1;
         nextIndex >= 0 && nextIndex < static_cast<int>(state.searchResults.size());
         ++nextIndex) {
        const auto& record = state.searchResults[nextIndex];
        if (record.filePath.empty()) continue;

        state.selectedIndicesSet.clear();
        state.selectedIndicesSet.insert(nextIndex);
        state.beginAudioTargetFromSearchResult(nextIndex);
        state.lastClickedIndex = nextIndex;
        state.scrollToSelected = true;
        state.audioEngine.loadFileAsync(record.filePath, true);
        ScheduleDeferredWaveformDetail(state, record.filePath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
        ResetWaveformZoom(state);
        MarkFilePlayed(state, record.filePath, record.id);
        state.syncToTab();
        return;
    }
}

// Load next random batch - one page (50 items) [kept for scrolling]
void LoadRandomSampleBatch(AppState& state) {
    state.searchResults.clear();
    state.bumpSearchResultsGen();
    state.clearPendingWaveforms();

    if (state.randomAvailableIds.empty()) {
        // All files have been shown
        state.hasMoreResults = false;
        state.randomAllPlayed = true;
        return;
    }

    // Use fixed page size of 50
    int batchSize = std::min(state.RANDOM_PAGE_SIZE, (int)state.randomAvailableIds.size());
    std::vector<int64_t> batchIds;
    batchIds.reserve(batchSize);

    // Take from the end (pre-shuffled)
    for (int i = 0; i < batchSize && !state.randomAvailableIds.empty(); ++i) {
        int64_t id = state.randomAvailableIds.back();
        state.randomAvailableIds.pop_back();
        state.randomShownIds.insert(id);
        batchIds.push_back(id);
    }

    // Fetch full records for these IDs
    state.searchResults = state.database.getFilesByIds(batchIds);
    state.bumpSearchResultsGen();

    state.totalFileCount = (int64_t)state.searchResults.size();
    state.loadedCount = (int)state.searchResults.size();
    state.hasMoreResults = !state.randomAvailableIds.empty();

    // Check if we've exhausted unplayed files
    if (state.randomAvailableIds.empty()) {
        state.randomAllPlayed = true;
    }
}

// Get random sampling status text
std::string GetRandomSamplingStatus(const AppState& state) {
    int shown = (int)state.randomShownIds.size();
    int remaining = (int)state.randomAvailableIds.size();
    int total = (int)state.randomTotalPool;

    char buf[128];
    snprintf(buf, sizeof(buf), L(Nav_ItemsShown), shown, total, remaining);
    return std::string(buf);
}
