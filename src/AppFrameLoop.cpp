// Shared per-frame business steps; see AppFrameLoop.h for the frame order.

#include "AppFrameLoop.h"

#include "AppState.h"
#include "BackfillWorkerPool.h"
#include "BackgroundIoPolicy.h"
#include "CoverModule.h"
#include "DiagnosticsLogger.h"
#include "FrameBudgetDiagnostics.h"
#include "MemoryBudget.h"
#include "ModuleUI.h"
#include "RelinkWorkflow.h"
#include "CoverKeyCachePersistenceWorkflow.h"
#include "WaveformCachePolicy.h"
#include "WaveformCacheRemoval.h"
#include "WaveformPrewarmPolicy.h"
#include "WorkerThreadPolicy.h"
#include "platform/audio_data_source.h"
#include "platform/system.h"
#include "DevToolsModule.h"
#include "Localization.h"
#include "PathUtils.h"
#include "PlaybackHistoryStateAdapter.h"
#include "Utils.h"
#include "WindowsMain.h"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <future>
#include <map>
#include <unordered_set>
#include <limits>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace harken::frame {

namespace {

// Cover prefetch (progressive, avoids empty covers on large libraries)

struct CoverPrefetchState {
    uint64_t sig = 0;
    size_t index = 0;
    size_t lastSize = 0;
};

static uint64_t HashString64(const std::string& s) {
    return std::hash<std::string>{}(s);
}

static uint64_t BuildCoverPrefetchSignature(const AppState& state) {
    uint64_t h = 1469598103934665603ULL;
    auto mix = [&](uint64_t v) {
        h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    };
    mix(state.backfillDbGeneration);
    mix((uint64_t)state.viewMode);
    mix((uint64_t)state.selectedPlaylistId);
    mix(HashString64(state.selectedFolderPath));
    mix(HashString64(state.searchBuffer));
    mix(HashString64(state.artistFilterBuffer));
    mix(HashString64(state.albumFilterBuffer));
    mix(HashString64(state.categoryFilterBuffer));
    mix(HashString64(state.subcategoryPrefixFilterBuffer));
    mix(HashString64(state.subcategoryFilterNormalized));
    mix((uint64_t)state.subcategoryEmptyFilterActive);
    mix((uint64_t)state.coverFilterActive);
    mix(HashString64(state.coverFilterPath));
    mix((uint64_t)state.searchResults.size());
    return h;
}

static void PumpCoverPrefetch(AppState& state, const BackgroundIoContext& coverIo) {
    if (!state.settings.showCoverColumn) return;
    if (state.viewMode == ViewMode::Browser) return;
    if (state.searchResults.empty()) return;
    if (IsRapidUiClickBurstActive()) return;

    const auto coverBudget = ResolveCoverWallBackgroundBudget(coverIo);
    if (!coverBudget.allowBackgroundRequests || coverBudget.maxRequestsPerFrame <= 0) return;
    if (coverIo.coverWallPriorityMode) return;

    static CoverPrefetchState g_prefetch;
    uint64_t sig = BuildCoverPrefetchSignature(state);
    if (sig != g_prefetch.sig || state.searchResults.size() < g_prefetch.lastSize) {
        g_prefetch.sig = sig;
        g_prefetch.index = 0;
        g_prefetch.lastSize = state.searchResults.size();
    } else {
        g_prefetch.lastSize = state.searchResults.size();
    }

    // Keep the decode/upload queue bounded, but let cover-wall priority mode use
    // the explicit BackgroundIoPolicy budget instead of the legacy 3/20 trickle.
    const int pendingLimit = 20;
    if (CoverModule::GetPendingCoverWorkCount() > pendingLimit) return;

    int perFrame = std::min(coverBudget.maxRequestsPerFrame, 1);
    for (int n = 0; n < perFrame && !state.searchResults.empty(); ++n) {
        if (g_prefetch.index >= state.searchResults.size()) {
            g_prefetch.index = 0; // 循环预取，逐步补齐
        }
        const auto& r = state.searchResults[g_prefetch.index];
        if (!r.filePath.empty()) {
            CoverModule::TextureHandle tex;
            bool hasTex = false;
            if (!r.embeddedCoverKey.empty()) {
                hasTex = CoverModule::GetEmbeddedCoverTexture(r.embeddedCoverKey, r.filePath, tex);
            }
            if (!hasTex && r.embeddedCoverKey.empty()) {
                hasTex = CoverModule::GetEmbeddedCoverTextureByPath(r.filePath, tex);
            }
            if (!hasTex) {
                // 统一语义：
                // 列表预取一律走 folderPath。
                // folderCoverKey 只做身份，不再作为“路径型参数”传入。
                if (!r.folderPath.empty()) {
                    CoverModule::GetFolderCoverTexture(r.folderPath, tex);
                }
            }
        }
        g_prefetch.index++;
    }
}

// Cache metadata for played files (cover + main waveform detail)

struct PlayedMetaCacheState {
    uint64_t generation = 0;
    int64_t lastFileId = -1;
    std::string lastFilePath;
    std::string lastFolderPath;
    std::unordered_set<std::string> cachedCoverPaths;
    std::unordered_set<std::string> cachedDetailPaths;
};

static void PumpPlayedMetadataCache(AppState& state, bool isMouseIdle) {
    static PlayedMetaCacheState s;

    if (state.dbSwitchInProgress || !state.database.isOpen() || state.currentFileId <= 0) return;
    if (s.generation != state.backfillDbGeneration) {
        s = {};
        s.generation = state.backfillDbGeneration;
    }
    if (state.currentFileId != s.lastFileId) {
        s.lastFileId = state.currentFileId;
        AudioRecord rec = state.database.getFileById(state.currentFileId);
        s.lastFilePath = rec.filePath;
        s.lastFolderPath = rec.folderPath;
        if (!s.lastFilePath.empty()) {
            // If this file is played, request a higher-detail waveform (main view); delay 150ms
            ScheduleDeferredWaveformDetail(state, s.lastFilePath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS);
        }
    }

    if (s.lastFilePath.empty()) return;

    // 1) Playback keeps main waveform detail in memory only. Persistent detail
    // cache is reserved for explicit maintenance/rebuild actions.
    if (s.cachedDetailPaths.find(s.lastFilePath) == s.cachedDetailPaths.end()) {
        auto wf = state.audioEngine.getWaveformData();
        if (wf &&
            wf->isReady &&
            !wf->isFallbackPlaceholder &&
            wf->filePath == s.lastFilePath &&
            (int)wf->peaks.size() >= AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS) {
            DIAG_ACTION_FMT("Waveform",
                            "PlaybackDetailCacheSkipped: path=%s peaksSize=%d",
                            s.lastFilePath.c_str(), (int)wf->peaks.size());
            s.cachedDetailPaths.insert(s.lastFilePath);
        } else if (wf &&
                   wf->isReady &&
                   wf->isFallbackPlaceholder &&
                   wf->filePath == s.lastFilePath) {
            DIAG_ACTION_FMT("Waveform",
                            "SkipCachingFallbackDetail: path=%s, peaksSize=%d",
                            s.lastFilePath.c_str(), (int)wf->peaks.size());
        }
    }

    // 2) Cache cover key/texture for played file (idle-only to avoid stutter)
    if (isMouseIdle &&
        !IsCoverWallPriorityMode() &&
        !IsRapidUiClickBurstActive() &&
        s.cachedCoverPaths.find(s.lastFilePath) == s.cachedCoverPaths.end()) {
        CoverModule::TextureHandle tex;
        bool identityPending = false;
        bool hasTex = CoverModule::GetEmbeddedCoverTextureByPath(s.lastFilePath, tex, &identityPending);
        if (identityPending) return;
        if (!hasTex) {
            // Fallback to folder cover：只按 folderPath 请求，folderCoverKey 不做路径参数
            if (!s.lastFolderPath.empty()) {
                CoverModule::GetFolderCoverTexture(s.lastFolderPath, tex);
            }
        }
        s.cachedCoverPaths.insert(s.lastFilePath);
    }
}

// Idle prewarm for lightweight main waveform detail cache.
// This never upgrades an existing detail blob to full main resolution; exact
// 12000-peak detail remains a lazy on-selection/on-playback request.

struct MainDetailPrewarmResult {
    std::string path;
    uint64_t generation = 0;
    std::vector<float> peaks;
    std::vector<float> minPeaks;
    std::vector<float> rms;
    int channels = 0;
    double durationSeconds = 0.0;
    bool ok = false;
    double elapsedMs = 0.0;
};

struct MainDetailPrewarmCandidate {
    std::string path;
    double durationSeconds = 0.0;
};

struct MainDetailPrewarmState {
    std::deque<MainDetailPrewarmCandidate> queue;
    std::unordered_set<std::string> queued;
    std::unordered_set<std::string> completed;
    std::future<MainDetailPrewarmResult> active;
    std::string activePath;
    uint64_t signature = 0;
};

static bool IsMainDetailPrewarmEnabled() {
    static int enabled = -1;
    if (enabled < 0) {
        const char* value = std::getenv("AURA_ENABLE_MAIN_DETAIL_PREWARM");
        // Product semantics: only the current played file may persist main
        // waveform detail by default. Neighbor-result AOT detail prewarm is an
        // explicit diagnostics/benchmark opt-in because it performs disk
        // reads and DB writes unrelated to the user's current sound.
        if (value && value[0] != '\0') {
            enabled = (value[0] == '1') ? 1 : 0;
        } else {
            enabled = 0;
            DIAG_SYSTEM("Waveform", "Main detail waveform prewarm disabled by default; current-file caching remains enabled.");
        }
    }
    return enabled == 1;
}

static void EnqueueMainDetailPrewarmCandidate(MainDetailPrewarmState& s,
                                              AppState& state,
                                              const std::string& path) {
    if (path.empty()) return;
    if (s.completed.count(path) > 0 || s.queued.count(path) > 0) return;
    if (path == state.audioEngine.getLoadedFilePath()) return;

    // Avoid decoding files that already have detail cached. This reads only
    // a bounded number of candidates per idle pump, which is cheaper than a full decode.
    std::vector<float> cached = state.database.getWaveformDetailByPath(path);
    if (HarkenSearch::WaveformPrewarm::HasUsableDetailCache(cached.size())) {
        s.completed.insert(path);
        return;
    }
    const AudioRecord rec = state.database.getFileByPath(path);
    const auto policy =
        WaveformCachePolicy::PersistentMainDetailForDuration(
            state.database.getWaveformCacheMode(),
            rec.durationSeconds);
    if (!policy.persistMainDetail) {
        s.completed.insert(path);
        return;
    }

    s.queued.insert(path);
    s.queue.push_back({path, rec.durationSeconds});
    constexpr size_t kMaxQueuedPrewarmDetails = 8;
    while (s.queue.size() > kMaxQueuedPrewarmDetails) {
        s.queued.erase(s.queue.front().path);
        s.queue.pop_front();
    }
}

static MainDetailPrewarmState& GetMainDetailPrewarmState() {
    static MainDetailPrewarmState s;
    return s;
}

static void PumpMainDetailPrewarm(AppState& state, bool isMouseIdle) {
    auto& s = GetMainDetailPrewarmState();
    if (!IsMainDetailPrewarmEnabled()) return;

    if (s.active.valid() &&
        s.active.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        MainDetailPrewarmResult r = s.active.get();
        s.activePath.clear();
        s.queued.erase(r.path);
        // A switched library cannot receive the previous library's result.
        if (r.generation != state.backfillDbGeneration || state.dbSwitchInProgress) return;
        if (r.ok && !r.peaks.empty()) {
            if (WaveformCachePolicy::ShouldPersistGeneratedMainDetail(
                    state.database.getWaveformCacheMode(),
                    r.durationSeconds,
                    r.peaks.size(),
                    r.channels) &&
                state.database.saveWaveformDetailByPath(r.path, r.peaks, r.minPeaks, r.channels)) {
                s.completed.insert(r.path);
                DIAG_ACTION_FMT("Waveform",
                                "MainDetailPrewarmSaved: path=%s peaks=%d elapsedMs=%.2f",
                                r.path.c_str(), (int)r.peaks.size(), r.elapsedMs);
            }
        } else {
            DIAG_ACTION_FMT("Waveform",
                            "MainDetailPrewarmFailed: path=%s elapsedMs=%.2f",
                            r.path.c_str(), r.elapsedMs);
        }
    }

    if (state.waveformRebuildActive) {
        s.queue.clear();
        s.queued.clear();
        return;
    }
    if (state.dbSwitchInProgress || !state.database.isOpen()) return;
    if (state.audioEngine.isLoadFilePending()) return;
    if (state.audioEngine.isWaveformDetailPending()) return;
    if (s.active.valid()) return;
    if (state.searchResults.empty()) return;
    (void)isMouseIdle;

    const uint64_t sig = BuildCoverPrefetchSignature(state);
    if (sig != s.signature) {
        s.signature = sig;
        s.queue.clear();
        s.queued.clear();
    }

    std::string loadedPath = state.audioEngine.getLoadedFilePath();
    int currentIndex = -1;
    if (!loadedPath.empty()) {
        for (int i = 0; i < (int)state.searchResults.size(); ++i) {
            if (state.searchResults[(size_t)i].filePath == loadedPath) {
                currentIndex = i;
                break;
            }
        }
    }

    int checked = 0;
    constexpr int kCandidateWindow = 10;
    constexpr int kMaxDbChecksPerPump = 3;
    if (currentIndex >= 0) {
        for (int offset = 1; offset <= kCandidateWindow && checked < kMaxDbChecksPerPump; ++offset) {
            const int idx = currentIndex + offset;
            if (idx >= (int)state.searchResults.size()) break;
            EnqueueMainDetailPrewarmCandidate(s, state, state.searchResults[(size_t)idx].filePath);
            ++checked;
        }
    } else {
        for (int i = 0; i < (int)state.searchResults.size() && checked < kMaxDbChecksPerPump; ++i) {
            EnqueueMainDetailPrewarmCandidate(s, state, state.searchResults[(size_t)i].filePath);
            ++checked;
        }
    }

    while (!s.queue.empty()) {
        MainDetailPrewarmCandidate candidate = std::move(s.queue.front());
        s.queue.pop_front();
        std::string path = candidate.path;
        if (path.empty() || s.completed.count(path) > 0) continue;
        const auto cacheMode = state.database.getWaveformCacheMode();
        const auto generation = state.backfillDbGeneration;

        s.activePath = path;
        s.active = std::async(std::launch::async, [&state, candidate, cacheMode, generation]() {
            Platform::SetThreadBackgroundMode(true);
            const auto started = std::chrono::steady_clock::now();
            const auto policy =
                WaveformCachePolicy::PersistentMainDetailForDuration(
                    cacheMode,
                    candidate.durationSeconds);
            WaveformData wf;
            const bool ok = policy.persistMainDetail &&
                state.audioEngine.buildWaveformDetailForCache(candidate.path, wf, policy.targetPeaks);
            const auto finished = std::chrono::steady_clock::now();
            Platform::SetThreadBackgroundMode(false);
            MainDetailPrewarmResult r;
            r.path = candidate.path;
            r.generation = generation;
            r.ok = ok && wf.isReady && !wf.peaks.empty();
            r.durationSeconds = candidate.durationSeconds;
            if (r.ok) {
                r.peaks = std::move(wf.peaks);
                r.minPeaks = std::move(wf.minPeaks);
                r.rms = std::move(wf.rms);
                r.channels = wf.numChannels;
            }
            r.elapsedMs = std::chrono::duration<double, std::milli>(finished - started).count();
            return r;
        });
        DIAG_ACTION_FMT("Waveform", "MainDetailPrewarmStart: path=%s targetPeaks=dynamic",
                        path.c_str());
        break;
    }
}

// Low-priority decoder prewarm for the next likely audio selections.
// This does not change waveform quality or substitute a rough display. It only
// pays slow file/decoder initialization on a background thread before the user
// lands on the next row during rapid browse/play workflows.

struct AudioDecoderPrewarmResult {
    std::string path;
    bool ok = false;
    int code = 0;
    double elapsedMs = 0.0;
};

struct AudioDecoderPrewarmState {
    std::deque<std::string> queue;
    std::unordered_set<std::string> queued;
    std::unordered_set<std::string> completed;
    std::future<AudioDecoderPrewarmResult> active;
    std::string activePath;
    uint64_t signature = 0;
};

static AudioDecoderPrewarmState& GetAudioDecoderPrewarmState() {
    static AudioDecoderPrewarmState s;
    return s;
}

static void EnqueueAudioDecoderPrewarmCandidate(const std::string& path) {
    if (path.empty()) return;
    auto& s = GetAudioDecoderPrewarmState();
    if (s.completed.count(path) > 0 || s.queued.count(path) > 0 || s.activePath == path) return;

    s.queued.insert(path);
    s.queue.push_back(path);
    constexpr size_t kMaxQueuedDecoderPrewarms = 16;
    while (s.queue.size() > kMaxQueuedDecoderPrewarms) {
        s.queued.erase(s.queue.front());
        s.queue.pop_front();
    }
    if (s.completed.size() > 512) {
        s.completed.clear();
    }
}

static AudioDecoderPrewarmResult PrewarmAudioDecoder(const std::string& path) {
    Platform::SetThreadBackgroundMode(true);
    const auto started = std::chrono::steady_clock::now();

    Platform::AudioDataSource::Decoder decoder;
    const auto initResult = Platform::AudioDataSource::InitializeDecoderFromFileWithFormat(
        decoder, path, 2, 0);
    const int result = initResult.backendCode;
    if (initResult.Succeeded()) {
        Platform::AudioDataSource::UninitializeDecoder(decoder);
    }

    const auto finished = std::chrono::steady_clock::now();
    Platform::SetThreadBackgroundMode(false);

    AudioDecoderPrewarmResult r;
    r.path = path;
    r.ok = initResult.Succeeded();
    r.code = (int)result;
    r.elapsedMs = std::chrono::duration<double, std::milli>(finished - started).count();
    return r;
}

static BackgroundIoContext BuildBackgroundIoContext(AppState& state,
                                                    bool contextMenuHeavyFreeze,
                                                    bool coverWallPriorityMode,
                                                    bool mouseIdle) {
    BackgroundIoContext ctx;
    const double now = ImGui::GetTime();
    ctx.contextMenuHeavyFreeze = contextMenuHeavyFreeze;
    ctx.coverWallPriorityMode = coverWallPriorityMode;
    ctx.playing = state.audioEngine.isPlaying();
    ctx.waveformRebuildActive = state.waveformRebuildActive;
    ctx.scanning = state.isScanning.load(std::memory_order_acquire);
    ctx.dbSwitchInProgress = state.dbSwitchInProgress;
    ctx.dbSwitchSettling = state.dbSwitchSettleFramesRemaining > 0;
    ctx.loadFilePending = state.audioEngine.isLoadFilePending();
    ctx.detailPending = state.audioEngine.isWaveformDetailPending();
    ctx.detailDeferring = !state.pendingDetailFilePath.empty();
    ctx.modeSwitchCoolingDown = state.lastProductModeSwitchTime > 0.0 &&
        (now - state.lastProductModeSwitchTime) < 2.5;
    ctx.mouseIdle = mouseIdle;
    ctx.userActive = ImGui::IsAnyMouseDown();
    ctx.hasBrowseAnchor = state.selectedResultIndex >= 0 || !state.audioEngine.getLoadedFilePath().empty();
    if (state.lastSelectionOrLoadTime > 0.0) {
        ctx.secondsSinceSelectionOrLoad = now - state.lastSelectionOrLoadTime;
    }
    return ctx;
}

static void PumpAudioDecoderPrewarm(AppState& state, const BackgroundIoContext& ioContext) {
    auto& s = GetAudioDecoderPrewarmState();

    if (s.active.valid() &&
        s.active.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        AudioDecoderPrewarmResult r = s.active.get();
        s.activePath.clear();
        s.queued.erase(r.path);
        if (r.ok) {
            s.completed.insert(r.path);
        }
        DIAG_ACTION_FMT("Audio",
                        "DecoderPrewarmComplete: ok=%d code=%d elapsedMs=%.2f path=%s",
                        r.ok ? 1 : 0, r.code, r.elapsedMs, r.path.c_str());
    }

    const DecoderPrewarmDecision decision = ResolveDecoderPrewarmDecision(ioContext);
    if (!decision.allowed) {
        s.queue.clear();
        s.queued.clear();
#if AURA_BUILD_DIAGNOSTICS
        static double s_lastSkipLogAt = 0.0;
        const double now = ImGui::GetTime();
        if ((now - s_lastSkipLogAt) >= 1.0) {
            s_lastSkipLogAt = now;
            DIAG_ACTION_FMT("Audio", "DecoderPrewarmSkippedByForeground: reason=%s", decision.reason);
        }
#endif
        return;
    }
    if (!state.database.isOpen()) return;
    if (state.searchResults.empty()) return;
    if (state.audioEngine.isLoadFilePending()) return;
    if (s.active.valid()) return;

    const uint64_t sig = BuildCoverPrefetchSignature(state);
    if (sig != s.signature) {
        s.signature = sig;
        s.queue.clear();
        s.queued.clear();
    }

    int anchorIndex = state.selectedResultIndex;
    const std::string loadedPath = state.audioEngine.getLoadedFilePath();
    if (!loadedPath.empty()) {
        for (int i = 0; i < (int)state.searchResults.size(); ++i) {
            if (state.searchResults[(size_t)i].filePath == loadedPath) {
                anchorIndex = i;
                break;
            }
        }
    }
    EnqueueAudioDecoderPrewarmWindow(state, anchorIndex, decision.lookahead);

    while (!s.queue.empty()) {
        std::string path = s.queue.front();
        s.queue.pop_front();
        if (path.empty() || s.completed.count(path) > 0 || path == loadedPath) continue;

        s.activePath = path;
        s.active = std::async(std::launch::async, [path]() {
            return PrewarmAudioDecoder(path);
        });
        DIAG_ACTION_FMT("Audio", "DecoderPrewarmStart: path=%s", path.c_str());
        break;
    }
}

}  // namespace

void EnqueueAudioDecoderPrewarmWindow(AppState& state, int anchorIndex, int lookahead) {
    if (state.searchResults.empty()) return;
    const int total = (int)state.searchResults.size();
    if (anchorIndex < 0 || anchorIndex >= total) return;

    lookahead = std::clamp(lookahead, 0, 3);
    for (int offset = 1; offset <= lookahead; ++offset) {
        const int idx = anchorIndex + offset;
        if (idx >= total) break;
        EnqueueAudioDecoderPrewarmCandidate(state.searchResults[(size_t)idx].filePath);
    }
}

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
        state.databaseWindowTitle.request();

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
        state.databaseWindowTitle.request();
        // Refresh can precede the last scan or REAPER import writes to state.
        // Keep the handle for beginNewScanTask() to retire or shutdown to join.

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

std::optional<std::string> ConsumeDatabaseWindowTitle(AppState& state) {
    if (state.dbSwitchInProgress || !state.database.isOpen()) return std::nullopt;
    auto& refresh = state.databaseWindowTitle;
    auto& reader = state.titleStatistics;
    const auto now = DatabaseWindowTitleRefresh::Clock::now();
    refresh.observe(state.database.dataRevision(), state.isScanning.load(),
                    state.needsDatabaseRefresh.load());

    if (refresh.reading()) {
        const auto count = reader->Poll();
        if (!count) return std::nullopt;
        if (refresh.shouldPublish(count->success, count->libraryFileCount, now)) {
            return BuildDatabaseWindowTitleUtf8(state.currentDbPathUtf8, count->libraryFileCount);
        }
    }
    if (refresh.due(now)) {
        if (!reader) {
            reader = std::make_shared<HarkenSearch::LibraryStatisticsWorker>(
                HarkenSearch::QueryLibraryFileCount);
        }
        reader->SetDatabase(state.database.getMainDbPath(), state.backfillDbGeneration);
        if (reader->Request()) refresh.started(now);
    }
    return std::nullopt;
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
    state.previousVisibleFilePaths.swap(state.visibleFilePaths);
    state.visibleFilePaths.clear();

    // 启动暖机：前 3 帧轻量绘制，避免首帧 6s+ 卡顿（列表/封面墙分帧加载）
    static int s_framesSinceMainUi = 0;
    s_framesSinceMainUi++;
    state.warmupFramesRemaining = (s_framesSinceMainUi <= 3) ? (4 - s_framesSinceMainUi) : 0;
    if (state.dbSwitchSettleFramesRemaining > 0) {
        --state.dbSwitchSettleFramesRemaining;
    }
}

bool MarkScanForegroundMiniTerminalForJob(AppState& state,
                                                 const aura::BackfillJob& job,
                                                 bool success,
                                                 const std::string& reason) {
    if (job.scanSessionId <= 0 ||
        job.kind != aura::BackfillJobKind::WaveformL1Overview) {
        return true;
    }
    return state.database.markScanForegroundMiniTerminal(
        job.scanSessionId,
        job.fileId,
        success ? ScanForegroundTerminalState::Cached : ScanForegroundTerminalState::Failed,
        reason);
}

bool StoreMiniWaveform(AppState& state, WaveformResult& result) {
    const auto& path = result.filePath;
    if (state.memoryBudget) {
        auto& budget = *state.memoryBudget;
        using CacheType = MemoryBudget::CacheType;
        const auto size = sizeof(WaveformData) + sizeof(float) *
            (result.waveform.peaks.capacity() + result.waveform.minPeaks.capacity() +
             result.waveform.rms.capacity());
        const auto limits = budget.getBudgetConfig();
        if (size > (std::min)(limits.waveformBudget, limits.totalBudget)) return false;

        // Account for replacements once. Both result pumps share this path;
        // otherwise enabling the budget would leave early results unbounded.
        budget.unregisterEntry(CacheType::Waveform, path);
        if (!budget.canAdd(CacheType::Waveform, size)) {
            const auto usage = budget.getCurrentUsage(CacheType::Waveform);
            for (const auto& entry : budget.evictLRU(CacheType::Waveform,
                                                     usage + size - limits.waveformBudget)) {
                ReleaseWaveformEvictedEntry(state, entry.key,
                    MiniWaveformPresentation::Removal::BudgetEviction);
            }
        }
        if (!budget.registerEntry(CacheType::Waveform, path, size)) {
            ReleaseWaveformEvictedEntry(state, path, MiniWaveformPresentation::Removal::BudgetEviction);
            return false;
        }
        budget.updateUsage(CacheType::Waveform, path);
    } else if (!state.waveformCache.count(path) &&
               state.waveformCache.size() >= AppState::MAX_WAVEFORM_CACHE_SIZE) {
        DIAG_ACTION_FMT("MiniWave", "dataCacheTrim size=%zu limit=%d",
                        state.waveformCache.size(), AppState::MAX_WAVEFORM_CACHE_SIZE);
        aura::waveform::EvictFallbackMiniWaveform(state);
    }
    InvalidateMiniWaveTextureAfterFrame(path);
    state.waveformCache[path] = std::move(result.waveform);
    return true;
}

bool MergeWaveformMeterResult(AppState& state, WaveformResult& res) {
    if (!res.metersOnlyMerge) return false;
    if (res.success) {
        auto cacheIt = state.waveformCache.find(res.filePath);
        if (cacheIt != state.waveformCache.end()) {
            if (res.waveform.hasTrueRms) {
                cacheIt->second.trueRmsDbfs = res.waveform.trueRmsDbfs;
                cacheIt->second.hasTrueRms = true;
            }
            if (res.waveform.hasLoudnessData) {
                cacheIt->second.integratedLUFS = res.waveform.integratedLUFS;
                cacheIt->second.momentaryLUFS = res.waveform.momentaryLUFS;
                cacheIt->second.shortTermLUFS = res.waveform.shortTermLUFS;
                cacheIt->second.truePeakDBTP = res.waveform.truePeakDBTP;
                cacheIt->second.hasLoudnessData = true;
            }
            state.waveformFailed.erase(res.filePath);
        } else if (!res.waveform.peaks.empty() && StoreMiniWaveform(state, res)) {
            state.waveformFailed.erase(res.filePath);
        }
    }
    state.meterFollowupPending.erase(res.filePath);
    return true;
}

void QueueWaveformMeterFollowup(AppState& state, const WaveformResult& res) {
    // Loudness arrived — stop tracking follow-up for this path.
    if (state.waveformCache[res.filePath].hasLoudnessData) {
        state.meterFollowupPending.erase(res.filePath);
    }
    // Mini is displayed but meters were deferred: enqueue one
    // low-priority follow-up while meter columns are on screen.
    if (res.needsMeterFollowup &&
        state.needsMeterDataComputation &&
        !state.waveformCache[res.filePath].hasLoudnessData &&
        state.meterFollowupPending.find(res.filePath) ==
            state.meterFollowupPending.end()) {
        if (state.waveformWorker.submitMeterRequest(res.filePath, res.fileId)) {
            state.meterFollowupPending.insert(res.filePath);
        }
    }
}

static void PumpFrameWaveforms(AppState& state, bool isMouseIdle, WaveformFrameProbe probe) {
    // Ensure waveform worker starts once.
    // Worker 可能已在 Splash Phase 4.8 中启动，start() 内部有幂等检查。
    static bool waveformWorkerStarted = false;
    static bool searchWorkerStarted = false;
    if (!waveformWorkerStarted && !probe.holdWorkerStart) {
        // Browser/direct-file mode can source-decode visible mini waves
        // without an open library. The stable Database object remains
        // available for optional cache reads/writes once it is opened.
        state.waveformWorker.start(&state.database, aura::RecommendedWaveformWorkerThreads());
        waveformWorkerStarted = true;
    }
    if (!searchWorkerStarted && state.database.isOpen()) {
        state.searchWorker.start(&state.database);
        searchWorkerStarted = true;
    }

    // 1) Submit pending waveforms to background worker.
    //    Increased from 10→50: DB-cached reads complete in ~1ms each,
    //    so we can safely queue many more per frame for faster initial display.
    int submitted = 0;
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
    int listSubmitted = 0;
#endif
    // Keep the selected file's main waveform ahead of list mini-waveforms.
    // During rapid scroll/play, bulk list work can otherwise saturate CPU/disk
    // and make long-file main detail miss its user-visible window.
    const bool contextMenuHeavyFreezeForWaveform =
        ImGui::IsPopupOpen("RowContextMenu") ||
        ImGui::IsPopupOpen("##PlaylistSidebarContext");
    BackgroundIoContext miniIo = BuildBackgroundIoContext(
        state, contextMenuHeavyFreezeForWaveform, IsCoverWallPriorityMode(), isMouseIdle);
    if (probe.ignorePlaying) miniIo.playing = false;
    const auto miniDecision = ResolveMiniWaveformWorkerDecision(miniIo);
    static bool s_miniListWasForegroundBlocked = false;
    if (miniDecision.cancelQueuedListWork && !s_miniListWasForegroundBlocked) {
        state.waveformWorker.cancelAllPending();
        // In-flight meterOnly requests get dropped with the worker queue; clear
        // the dedup set so future visible-mini results can re-enqueue meters.
        state.meterFollowupPending.clear();
    }
    s_miniListWasForegroundBlocked = miniDecision.cancelQueuedListWork;
    const bool foregroundWaveformRebuild = state.waveformRebuildActive;
    // Foreground scan completion owns priority-0 mini backfill. If the
    // worker stays throttled here, scan-created jobs can starve forever.
    const bool scanForegroundWaveformDrainActive =
        state.scanCompletionPending.load(std::memory_order_acquire) &&
        state.scanCompletionWaveformsPending.load(std::memory_order_acquire);
    const bool throttleWaveformWorker =
        !scanForegroundWaveformDrainActive &&
        ShouldThrottleWaveformWorker(foregroundWaveformRebuild, miniIo.detailPending,
                                     miniDecision.throttleWorker);
    // List submissions here are stored-mini reads (submitVisibleCacheRequest).
    // A rebuild keeps them going on the worker's lookup lane; a miss
    // then waits for the rebuild instead of decoding.
    int submitBudget = foregroundWaveformRebuild
        ? miniDecision.rebuildStoredLookupBudget
        : miniDecision.submitListBudget;
    if (state.postSearchMiniWaveThrottleFrames > 0 && !scanForegroundWaveformDrainActive) {
        submitBudget = (std::min)(submitBudget, 1);
    }
    state.waveformWorker.setThrottleMode(throttleWaveformWorker);

    const std::string loadedWaveformPath = state.audioEngine.getLoadedFilePath();
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
    if (probe.seedSubmitted && submitBudget > 0 && !*probe.seedSubmitted) {
        for (const auto& record : state.searchResults) {
            if (record.filePath.empty() || record.filePath == loadedWaveformPath) continue;
            state.visibleFilePaths.insert(record.filePath);
            if (state.waveformWorker.submitVisibleRequest(record.filePath)) {
                *probe.seedSubmitted = true;
                ++submitted;
                ++listSubmitted;
                break;
            }
        }
    }
#endif
    if (!foregroundWaveformRebuild &&
        miniDecision.allowCurrentFileFastLane &&
        !loadedWaveformPath.empty() &&
        state.waveformCache.count(loadedWaveformPath) == 0 &&
        state.waveformFailed.count(loadedWaveformPath) == 0) {
        state.visibleFilePaths.insert(loadedWaveformPath);
        if (state.waveformWorker.submitVisibleRequest(loadedWaveformPath)) {
            submitted++;
            DIAG_ACTION_FMT("Waveform", "LoadedFileWaveformFastLane: path=%s",
                            loadedWaveformPath.c_str());
        }
    }

    // Dequeue urgent visible waveforms before normal work and recheck liveness.
    std::string filePath;
    while (submitted < submitBudget &&
           state.popNextPendingWaveform(filePath)) {
        // 1. 基础过滤：已加载或确认失败的跳过
        if (state.waveformCache.count(filePath) > 0) continue;
        if (state.waveformFailed.count(filePath) > 0) continue;

        // 2. 存活校验：如果这个路径不在本帧可见列表里，说明是滚过去的陈旧任务，直接丢弃
        // 这样能瞬间清空几万个积压请求，让真正需要显示的请求直接进入硬件
        // 全库重建自己提交文件，不经过这里；这里只读可见行已存的波形。
        if (state.visibleFilePaths.find(filePath) == state.visibleFilePaths.end()) {
            continue;
        }

        if (state.waveformWorker.submitVisibleCacheRequest(filePath)) {
            submitted++;
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
            listSubmitted++;
#endif
        }
    }

    // Consume at most N completed background results per frame.
    state.waveformWorker.setThrottleMode(throttleWaveformWorker);
    std::vector<WaveformResult> completedResults;
    const auto resultConsumeStart = std::chrono::steady_clock::now();
    int consumed = state.waveformWorker.pollResults(completedResults, AppState::WAVEFORMS_PER_FRAME);
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
    int listSuccessfulConsumed = 0;
#endif
    int diagCacheOnly = 0;
    int diagBackfill = 0;
    int diagTerminal = 0;
    int diagClear = 0;
    int diagDeferred = 0;
    int diagStaleDrop = 0;
    int diagUiDrop = 0;
    int visibleDecodePromotionsThisFrame = 0;
    const int visibleDecodePromotionBudget =
        (state.postSearchMiniWaveThrottleFrames > 0 && !scanForegroundWaveformDrainActive) ? 1 : 4;
    static std::map<std::string, int> s_waveformRetryCount;
    constexpr int kWaveformMaxRetries = 3;
    constexpr size_t kMaxWaveformRetryEntries = 5000;
    if (s_waveformRetryCount.size() > kMaxWaveformRetryEntries) {
        auto half = s_waveformRetryCount.begin();
        std::advance(half, s_waveformRetryCount.size() / 2);
        s_waveformRetryCount.erase(s_waveformRetryCount.begin(), half);
    }

    for (auto& result : completedResults) {
        ObserveWaveformRebuildWorkerResult(state, result);
        if (!result.success && result.fullRebuild) RecordWaveformRebuildFailure(state, result);
        bool isStillVisiblePageItem =
            state.visibleFilePaths.find(result.filePath) !=
            state.visibleFilePaths.end();
        if (!isStillVisiblePageItem) {
            // Keep the existing central-list retention rule for rows
            // that were submitted before the current frame's
            // visibility set was rebuilt (for example during a fast
            // scroll or page transition).
            for (const auto& rec : state.searchResults) {
                if (rec.filePath == result.filePath) {
                    isStillVisiblePageItem = true;
                    break;
                }
            }
        }
        const bool isLoadedFileResult =
            !loadedWaveformPath.empty() && result.filePath == loadedWaveformPath;
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
        const bool isCurrentListPath = isStillVisiblePageItem ||
            state.visibleFilePaths.count(result.filePath) > 0;
#endif
        if (result.hasBackfillJob) {
            ++diagBackfill;
            const bool deferredDbWrite = result.errorCode == "deferred_scan_db_write";
            if (deferredDbWrite) {
                ++diagDeferred;
            }
            const aura::BackfillCompletionOutcome outcome = result.success
                ? aura::BackfillCompletionOutcome::Success
                : (deferredDbWrite
                    ? aura::BackfillCompletionOutcome::TransientFailure
                    : aura::BackfillCompletionOutcome::PermanentFailure);
            state.backfillQueue.reportOutcome(result.backfillJob, outcome);
            if (result.success ||
                state.backfillQueue.itemState(result.backfillJob.fileId, result.backfillJob.kind) ==
                    aura::BackfillItemState::FailedPermanent) {
                const std::string foregroundReason = result.success
                    ? "mini_cached"
                    : (result.errorCode.empty() ? "waveform_backfill_failed" : result.errorCode);
                if (MarkScanForegroundMiniTerminalForJob(
                        state,
                        result.backfillJob,
                        result.success,
                        foregroundReason)) {
                    ++diagTerminal;
                    state.database.clearBackfillPending(
                        result.backfillJob.fileId,
                        static_cast<int>(result.backfillJob.kind));
                    ++diagClear;
                } else {
                    ++diagStaleDrop;
                }
            }
        }
        if (result.cacheOnly) {
            ++diagCacheOnly;
            if (result.success) {
                state.waveformFailed.erase(result.filePath);
            } else if (result.errorCode == "deferred_scan_db_write") {
                ++diagDeferred;
                continue;
            } else if (result.errorCode == "mini_cache_miss_no_decode") {
                if (state.holdVisibleMiniMissForRebuild(result.filePath)) continue;
                state.waveformMiniCacheMiss.erase(result.filePath);
                state.removePendingWaveform(result.filePath);
                if (visibleDecodePromotionsThisFrame < visibleDecodePromotionBudget &&
                    state.waveformWorker.submitVisibleRequest(result.filePath)) {
                    ++visibleDecodePromotionsThisFrame;
                    DIAG_ACTION_FMT("MiniWave",
                                    "VisibleCacheMissPromotedToDecode: path=%s",
                                    result.filePath.c_str());
                } else {
                    state.addPendingWaveform(result.filePath, true);
                }
                continue;
            } else {
                state.waveformFailed.insert(result.filePath);
                state.waveformWorker.enqueueFailurePersistence(result);
            }
            state.removePendingWaveform(result.filePath);
            continue;
        }
        if (MergeWaveformMeterResult(state, result)) continue;
        // Keep rebuild output off the drawing cache unless the row needs it.
        if (result.success && result.fullRebuild &&
            state.visibleFilePaths.count(result.filePath) == 0 &&
            state.waveformCache.count(result.filePath) == 0) {
            InvalidateMiniWaveTextureAfterFrame(result.filePath);
            state.waveformFailed.erase(result.filePath);
            state.waveformMiniCacheMiss.erase(result.filePath);
            state.meterFollowupPending.erase(result.filePath);
            state.removePendingWaveform(result.filePath);
            continue;
        }
        // Drop stale/off-page list waveform results to keep cache/upload work focused
        // on current view state and reduce jitter after rapid filter/page changes.
        if (!state.waveformRebuildActive && !isStillVisiblePageItem && !isLoadedFileResult) {
            ++diagUiDrop;
            continue;
        }

        if (result.success) {
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
            if (isCurrentListPath && !isLoadedFileResult && !result.hasBackfillJob)
                ++listSuccessfulConsumed;
#endif
            s_waveformRetryCount.erase(result.filePath);
            state.waveformFailed.erase(result.filePath);
            state.waveformMiniCacheMiss.erase(result.filePath);
            if (!StoreMiniWaveform(state, result)) continue;
            QueueWaveformMeterFollowup(state, result);
        } else {
            int attempt = 1;
            auto itRetry = s_waveformRetryCount.find(result.filePath);
            if (itRetry == s_waveformRetryCount.end()) {
                s_waveformRetryCount[result.filePath] = 1;
            } else {
                itRetry->second += 1;
                attempt = itRetry->second;
            }

            const char* reason = result.errorCode.empty() ? "unknown" : result.errorCode.c_str();
            if (result.errorCode == "mini_cache_miss_no_decode") {
                s_waveformRetryCount.erase(result.filePath);
                if (state.holdVisibleMiniMissForRebuild(result.filePath)) continue;
                state.waveformMiniCacheMiss.erase(result.filePath);
                state.removePendingWaveform(result.filePath);
                if (visibleDecodePromotionsThisFrame < visibleDecodePromotionBudget &&
                    state.waveformWorker.submitVisibleRequest(result.filePath)) {
                    ++visibleDecodePromotionsThisFrame;
                    DIAG_ACTION_FMT("MiniWave",
                                    "VisibleCacheMissPromotedToDecode: path=%s",
                                    result.filePath.c_str());
                } else {
                    state.addPendingWaveform(result.filePath, true);
                }
                continue;
            }
            DIAG_ACTION_FMT("Waveform", "MiniWaveformLoadFailed: path=%s attempt=%d reason=%s",
                            result.filePath.c_str(), attempt, reason);

            if (attempt < kWaveformMaxRetries) {
                state.addPendingWaveform(result.filePath, true);
                continue;
            }

            DIAG_ACTION_FMT("Waveform", "MiniWaveformPermanentFailure: path=%s reason=%s",
                            result.filePath.c_str(), reason);
            state.waveformFailed.insert(result.filePath);
        }
    }
#if AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
    aura::diagnostics::FrameBudgetDiagnostics::shared().observeMiniActivity(
        listSubmitted, listSuccessfulConsumed);
#endif
    {
        static auto s_lastBackfillResultConsumeLog = std::chrono::steady_clock::now();
        static int s_consumed = 0;
        static int s_cacheOnly = 0;
        static int s_backfill = 0;
        static int s_terminal = 0;
        static int s_clear = 0;
        static int s_deferred = 0;
        static int s_staleDrop = 0;
        static int s_uiDrop = 0;
        static double s_durationMs = 0.0;
        static bool s_wasScanForegroundPending = false;
        const bool scanForegroundPending =
            state.scanCompletionPending.load(std::memory_order_acquire);
        if (scanForegroundPending || s_wasScanForegroundPending) {
            s_wasScanForegroundPending = scanForegroundPending;
            const auto resultConsumeEnd = std::chrono::steady_clock::now();
            s_consumed += consumed;
            s_cacheOnly += diagCacheOnly;
            s_backfill += diagBackfill;
            s_terminal += diagTerminal;
            s_clear += diagClear;
            s_deferred += diagDeferred;
            s_staleDrop += diagStaleDrop;
            s_uiDrop += diagUiDrop;
            s_durationMs += std::chrono::duration<double, std::milli>(
                resultConsumeEnd - resultConsumeStart).count();

            const double elapsedSec =
                std::chrono::duration<double>(resultConsumeEnd - s_lastBackfillResultConsumeLog).count();
            if (elapsedSec >= 1.0 || !scanForegroundPending) {
                char detail[320];
                std::snprintf(
                    detail,
                    sizeof(detail),
                    "BackfillResultConsume: consumed=%d cacheOnly=%d backfill=%d terminal=%d clear=%d deferred=%d staleDrop=%d uiDrop=%d durationMs=%.2f",
                    s_consumed,
                    s_cacheOnly,
                    s_backfill,
                    s_terminal,
                    s_clear,
                    s_deferred,
                    s_staleDrop,
                    s_uiDrop,
                    s_durationMs);
                DIAG_SYSTEM("Waveform", detail);
                s_lastBackfillResultConsumeLog = resultConsumeEnd;
                s_consumed = 0;
                s_cacheOnly = 0;
                s_backfill = 0;
                s_terminal = 0;
                s_clear = 0;
                s_deferred = 0;
                s_staleDrop = 0;
                s_uiDrop = 0;
                s_durationMs = 0.0;
                s_wasScanForegroundPending = scanForegroundPending;
            }
        }
    }
    if (state.postSearchMiniWaveThrottleFrames > 0) {
        --state.postSearchMiniWaveThrottleFrames;
    }
}

void RunBackgroundWorkAfterUi(AppState& state, WaveformFrameProbe probe) {
    UpdateContinuousPlayback(state);

    // Process pending waveform loading
    const auto mouseIdleMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - state.lastMouseMoveTime).count();
    const bool isMouseIdle = mouseIdleMs > 500;

    PumpFrameWaveforms(state, isMouseIdle, probe);

    const bool contextMenuHeavyFreeze =
        ImGui::IsPopupOpen("RowContextMenu") ||
        ImGui::IsPopupOpen("##PlaylistSidebarContext");

    // Progressive cover prefetch (large libraries).
    DevTools_BeginFramePhase("CoverPrefetch");
    if (!contextMenuHeavyFreeze && !state.waveformRebuildActive) {
        BackgroundIoContext coverPrefetchIo = BuildBackgroundIoContext(
            state, contextMenuHeavyFreeze, IsCoverWallPriorityMode(), isMouseIdle);
        PumpCoverPrefetch(state, coverPrefetchIo);
    }
    DevTools_EndFramePhase();

    // Upload decoded cover textures to the GPU on the UI thread each frame.
    // 非封面墙 Tab 时强力收缩预算以降低播放/主波形加载时的主线程压力（第一刀）
    DevTools_BeginFramePhase("CoverUpload");
    {
        static bool s_lastDetailPending = false;
        static double s_lastDetailCompletedTime = 0.0;
        const bool detailPending = state.audioEngine.isWaveformDetailPending();
        if (s_lastDetailPending && !detailPending)
            s_lastDetailCompletedTime = ImGui::GetTime();
        s_lastDetailPending = detailPending;

        BackgroundIoContext bgIo = BuildBackgroundIoContext(
            state, contextMenuHeavyFreeze, IsCoverWallPriorityMode(), isMouseIdle);
        bgIo.detailJustCompleted = s_lastDetailCompletedTime > 0.0 &&
            (ImGui::GetTime() - s_lastDetailCompletedTime) < 0.4;
        const auto coverBudget = ResolveCoverWallBackgroundBudget(bgIo);
#if AURA_BUILD_DIAGNOSTICS
        if (coverBudget.maxTextureUploads == 0 && coverBudget.budgetMicroseconds == 0 &&
            std::string(coverBudget.reason) == "foreground") {
            static double s_lastCoverPauseLogAt = 0.0;
            const double now = ImGui::GetTime();
            if ((now - s_lastCoverPauseLogAt) >= 1.0) {
                s_lastCoverPauseLogAt = now;
                DIAG_ACTION_FMT("CoverWall", "CoverWallPausedByForeground: reason=%s", coverBudget.reason);
            }
        }
#endif
        CoverModule::PumpCoverTextureUploads(coverBudget.maxTextureUploads,
                                             coverBudget.budgetMicroseconds);
    }
    DevTools_EndFramePhase();

    // 播放过的文件：自动缓存主波形+封面
    if (!contextMenuHeavyFreeze &&
        !state.waveformRebuildActive &&
        !state.isScanning.load(std::memory_order_acquire)) {
        PumpPlayedMetadataCache(state, isMouseIdle);
        PumpMainDetailPrewarm(state, isMouseIdle);
        BackgroundIoContext bgIo = BuildBackgroundIoContext(
            state, contextMenuHeavyFreeze, IsCoverWallPriorityMode(), isMouseIdle);
        PumpAudioDecoderPrewarm(state, bgIo);
    }

    // Track mouse movement
    static ImVec2 lastMousePos = ImGui::GetMousePos();
    ImVec2 currentMousePos = ImGui::GetMousePos();
    bool mouseMoved = (fabsf(currentMousePos.x - lastMousePos.x) > 2.0f ||
                      fabsf(currentMousePos.y - lastMousePos.y) > 2.0f);
    if (mouseMoved) {
        state.lastMouseMoveTime = std::chrono::steady_clock::now();
        lastMousePos = currentMousePos;
    }

    // 🚀 现代版：静默后台管理器 (仅保留 UI 状态，不执行全扫)

    // 交互优先：主波形正在解码时，不驱动后台 worker，把 I/O 让给大波形

    {
        bool isMainDecoding = state.audioEngine.isWaveformDetailPending();
        const bool contextMenuHeavyFreezeForBgStatus =
            ImGui::IsPopupOpen("RowContextMenu") ||
            ImGui::IsPopupOpen("##PlaylistSidebarContext");
        BackgroundIoContext bgStatusIo = BuildBackgroundIoContext(
            state, contextMenuHeavyFreezeForBgStatus, IsCoverWallPriorityMode(), isMouseIdle);
        const auto miniStatus = ResolveMiniWaveformWorkerDecision(bgStatusIo);
        if (state.waveformWorker.hasPendingRequests() && !isMainDecoding && !miniStatus.throttleWorker) {
            state.bgCacheRunning = true;
            state.bgCacheProgress = state.waveformWorker.pendingCount();
            state.bgCacheTotal = (int)state.searchResults.size();
        } else {
            state.bgCacheRunning = false;
        }
    }
}

static void WaitForFramePrewarm() {
    auto& detail = GetMainDetailPrewarmState();
    if (detail.active.valid()) detail.active.wait();
    auto& decoder = GetAudioDecoderPrewarmState();
    if (decoder.active.valid()) decoder.active.wait();
}

void ShutdownBackgroundWork(AppState& state, ShutdownTrace trace) {
    trace("BatchFeatureThreadJoinBegin");
    state.batchFeatureCancelRequested.store(true);
    trace("DatabaseSwitchThreadJoinBegin");
    WaitForDatabaseSwitchThread();
    trace("DatabaseSwitchThreadJoinEnd");
    if (state.batchFeatureThread.joinable()) {
        state.batchFeatureThread.join();
    }
    trace("BatchFeatureThreadJoinEnd");
    trace("CleanMissingProbeJoinBegin");
    StopCleanMissingCountProbe(state);
    trace("CleanMissingProbeJoinEnd");
    state.requestCancelScanTask();
    trace("ScanThreadJoinBegin");
    if (state.scanThread.joinable()) {
        state.scanThread.join();
    }
    trace("ScanThreadJoinEnd");
    trace("RetiredScanThreadsJoinBegin");
    state.joinRetiredScanThreads();
    trace("RetiredScanThreadsJoinEnd");
    trace("DawSendThreadJoinBegin");
    if (state.dawSendThread.joinable()) {
        state.dawSendThread.join();
    }
    trace("DawSendThreadJoinEnd");

    // Stop worker threads before releasing shared state.
    state.musicAnalyzer.stop();
    WaitForFramePrewarm();
    ShutdownSelectedWaveformRebuild();
    trace("WaveformWorkerStopBegin");
    state.waveformWorker.stop();
    trace("WaveformWorkerStopEnd");
    trace("SearchWorkerStopBegin");
    state.searchWorker.stop();
    trace("SearchWorkerStopEnd");
    trace("BackfillWorkerPoolStopBegin");
    aura::GlobalBackfillWorkerPool().stop();
    trace("BackfillWorkerPoolStopEnd");
    trace("FileSystemWatcherStopBegin");
    state.database.stopFileSystemWatcher();
    trace("FileSystemWatcherStopEnd");
}

void ShutdownLibraryAndAudio(AppState& state, ShutdownTrace trace, void (*stopQaScan)()) {
    // The audio waveform worker reads the library. Join it while the
    // database connection is still open on both platforms.
    state.audioEngine.stopWaveformWorker();

    trace("CoverWallPrecacheStopBegin");
    CoverModule::ShutdownCoverWallPrecache();
    trace("CoverWallPrecacheStopEnd");

    trace("RelinkWorkflowShutdownBegin");
    aura::ui::ShutdownRelinkWorkflow(state);
    trace("RelinkWorkflowShutdownEnd");

    trace("BackfillQueueClosingBegin");
    state.backfillQueue.onDbClosing(state.backfillDbGeneration);
    trace("BackfillQueueClosingEnd");
    trace("DatabaseCloseBegin");
    if (stopQaScan) stopQaScan();
    state.folderRemoval.Wait();
    if (state.titleStatistics) state.titleStatistics->CancelAndWait();
    // 批量改元数据的后台线程同样拿着这个连接：先叫停再等它退出，然后才关库。
    state.metadataBatch.RequestCancel();
    state.metadataBatch.Join();
    state.database.close();
    trace("DatabaseCloseEnd");
    aura::cover_cache::FlushPersistence();
    trace("AudioEngineShutdownBegin");
    state.audioEngine.shutdown();
    trace("AudioEngineShutdownEnd");

    trace("CoverCacheShutdownBegin");
    CoverModule::ClearAllCoverCaches();
    trace("CoverCacheShutdownEnd");
}

}  // namespace harken::frame
