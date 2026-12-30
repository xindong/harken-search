// 音频加载完成后的处理：对上当前文件、跳过开头无声、按响度调整播放音量。
// 函数体从 main.cpp 原样搬来；OnAudioLoadPumped、MaybeSkipLeadingSilence 声明在 WindowsMain.h。

#include "WindowsMain.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "RelinkWorkflow.h"
#include "platform/audio_data_source.h"
#include "../thirdparty/miniaudio.h"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// 跳过开头无声部分 - 分析波形数据找到第一个非静音位置

// Gate for deferred silence-skip: avoid seeking backward when the play cursor
// has already reached/passed the first non-silent peak. Seeking in that case
// would rewind and replay the attack — the "head plays twice" bug.
// Inputs are normalized positions in [0,1] matching AudioEngine::getPlaybackPosition.
// Returns true → safe to seek; false → skip the seek.
// Backward-compatible defaults: durationSec<=0 or negative position → allow seek.
static bool ShouldApplySilenceSkip(float currentPos, float targetPos,
                                   float durationSec, float toleranceMs = 50.0f) {
    if (durationSec <= 0.0f) return true;
    if (currentPos < 0.0f || targetPos < 0.0f) return true;
    const float toleranceNorm = (toleranceMs / 1000.0f) / durationSec;
    return currentPos + toleranceNorm < targetPos;
}

// 跳过开头无声部分 - 直接扫描波形缓存或现有数据（每帧调用以便波形就绪后仍能跳过）
static float ApplySilenceSkipPreroll(float firstSoundNorm,
                                     float durationSec,
                                     float prerollMs) {
    if (firstSoundNorm < 0.0f) return -1.0f;
    if (durationSec <= 0.0f || prerollMs <= 0.0f) {
        return std::clamp(firstSoundNorm, 0.0f, 1.0f);
    }
    const float prerollNorm = (prerollMs / 1000.0f) / durationSec;
    return std::clamp(firstSoundNorm - prerollNorm, 0.0f, 1.0f);
}

static bool DetectLeadingSilenceFromSourceFile(const std::string& filePath,
                                               float durationSec,
                                               float thresholdDb,
                                               float prerollMs,
                                               float& outNormalizedPos) {
    outNormalizedPos = -1.0f;
    if (filePath.empty() || durationSec <= 0.0f) return false;

    Platform::AudioDataSource::Decoder decoder;
    const auto initResult = Platform::AudioDataSource::InitializeDecoderFromFile(
        decoder, filePath);
    if (!initResult.Succeeded()) return false;

    const auto format = Platform::AudioDataSource::QueryDataFormat(
        Platform::AudioDataSource::BorrowDecoder(decoder));
    const uint32_t channels = format.channels;
    const uint32_t sampleRate = format.sampleRate;
    if (channels == 0 || sampleRate == 0) {
        Platform::AudioDataSource::UninitializeDecoder(decoder);
        return false;
    }

    const float thresholdLinear = std::pow(10.0f, thresholdDb / 20.0f);
    constexpr double kMaxScanSeconds = 120.0;
    const uint64_t maxScanFrames = static_cast<uint64_t>(std::max(
        1.0, std::min<double>(durationSec, kMaxScanSeconds) * sampleRate));
    constexpr uint64_t kChunkFrames = 8192;
    std::vector<float> buffer((size_t)kChunkFrames * (size_t)channels);
    uint64_t framesScanned = 0;

    while (framesScanned < maxScanFrames) {
        const uint64_t framesToRead = std::min<uint64_t>(kChunkFrames, maxScanFrames - framesScanned);
        const auto readResult = Platform::AudioDataSource::ReadPcmFrames(
            Platform::AudioDataSource::BorrowDataSource(decoder),
            buffer.data(),
            framesToRead);
        const auto framesRead = readResult.framesRead;
        if (readResult.backendCode != MA_SUCCESS ||
            framesRead == 0) {
            break;
        }

        for (uint64_t frame = 0; frame < framesRead; ++frame) {
            float peak = 0.0f;
            const size_t base = (size_t)frame * (size_t)channels;
            for (uint32_t ch = 0; ch < channels; ++ch) {
                peak = std::max(peak, std::abs(buffer[base + ch]));
            }
            if (peak > thresholdLinear) {
                const float firstSoundSec = (float)((double)(framesScanned + frame) / (double)sampleRate);
                const float firstSoundNorm = std::clamp(firstSoundSec / durationSec, 0.0f, 1.0f);
                outNormalizedPos = ApplySilenceSkipPreroll(firstSoundNorm, durationSec, prerollMs);
                Platform::AudioDataSource::UninitializeDecoder(decoder);
                return true;
            }
        }
        framesScanned += framesRead;
    }

    Platform::AudioDataSource::UninitializeDecoder(decoder);
    return false;
}

void MaybeSkipLeadingSilence(AppState& state) {
    if (!state.settings.skipLeadingSilence) return;
    if (!state.audioEngine.isLoaded()) return;

    const auto& info = state.audioEngine.getFileInfo();
    if (info.durationSeconds <= 0.5f) return;
    if (info.filePath.empty()) return;

    struct SilenceSkipCacheEntry {
        std::string filePath;
        float thresholdDb = 0.0f;
        float normalizedPos = -1.0f;
        uint64_t peakCount = 0;
        bool skipApplied = false;
        bool sourceDetectionAttempted = false;
        double loadTimeStamp = 0.0;
    };
    static SilenceSkipCacheEntry s_cache;

    if (s_cache.filePath != info.filePath) {
        s_cache.filePath = info.filePath;
        s_cache.normalizedPos = -1.0f;
        s_cache.peakCount = 0;
        s_cache.skipApplied = false;
        s_cache.sourceDetectionAttempted = false;
        s_cache.loadTimeStamp = ImGui::GetTime();
    }

    if (state.uiState.miniWaveSeekApplied) {
        const bool targetReached = state.uiState.miniWaveSeekTargetPath.empty() ||
                                   state.uiState.miniWaveSeekTargetPath == info.filePath;
        if (targetReached) {
            s_cache.skipApplied = true;
            state.uiState.miniWaveSeekApplied = false;
            state.uiState.miniWaveSeekTargetPath.clear();
        }
        return;
    }

    if (s_cache.skipApplied) return;

    if (!s_cache.sourceDetectionAttempted) {
        s_cache.sourceDetectionAttempted = true;
        float sourceNormalizedPos = -1.0f;
        if (DetectLeadingSilenceFromSourceFile(info.filePath,
                                               info.durationSeconds,
                                               state.settings.silenceThresholdDb,
                                               state.settings.silencePrerollMs,
                                               sourceNormalizedPos)) {
            s_cache.thresholdDb = state.settings.silenceThresholdDb;
            s_cache.normalizedPos = sourceNormalizedPos;
            s_cache.peakCount = 0;
            if (sourceNormalizedPos >= 0.02f) {
                const float cur = state.audioEngine.getPlaybackPosition();
                if (ShouldApplySilenceSkip(cur, sourceNormalizedPos, info.durationSeconds)) {
                    state.audioEngine.seekToPosition(sourceNormalizedPos);
                } else {
                    DIAG_ACTION_FMT("Audio",
                        "SilenceSkipRewindAvoided: cur=%.3f target=%.3f dur=%.2f",
                        cur, sourceNormalizedPos, info.durationSeconds);
                }
            }
            s_cache.skipApplied = true;
            return;
        }
    }

    // Bug #93/#91 fix: do not apply silence-skip more than 1.5s after the file was loaded.
    // Late silence-skip causes a visible/audible playhead jump that feels like a glitch.
    // If waveform data wasn't available within this window, give up rather than jarring the user.
    const double elapsed = ImGui::GetTime() - s_cache.loadTimeStamp;
    if (elapsed > 1.5) {
        s_cache.skipApplied = true;
        return;
    }

    auto wf = state.audioEngine.getWaveformData();
    if (!wf || wf->peaks.empty()) {
        auto it = state.waveformCache.find(info.filePath);
        if (it != state.waveformCache.end() && !it->second.peaks.empty()) {
            const auto& cached = it->second;
            const uint64_t peakCount = (uint64_t)cached.peaks.size();

            if (s_cache.filePath == info.filePath &&
                s_cache.thresholdDb == state.settings.silenceThresholdDb &&
                s_cache.peakCount == peakCount) {
                if (!s_cache.skipApplied && s_cache.normalizedPos >= 0.02f) {
                    const float cur = state.audioEngine.getPlaybackPosition();
                    if (ShouldApplySilenceSkip(cur, s_cache.normalizedPos, info.durationSeconds)) {
                        state.audioEngine.seekToPosition(s_cache.normalizedPos);
                    } else {
                        DIAG_ACTION_FMT("Audio",
                            "SilenceSkipRewindAvoided: cur=%.3f target=%.3f dur=%.2f",
                            cur, s_cache.normalizedPos, info.durationSeconds);
                    }
                    s_cache.skipApplied = true;
                }
                return;
            }

            float thresholdLinear = std::pow(10.0f, state.settings.silenceThresholdDb / 20.0f);
            int firstSoundIdx = -1;
            for (int i = 0; i < (int)cached.peaks.size(); ++i) {
                if (std::abs(cached.peaks[i]) > thresholdLinear) {
                    firstSoundIdx = i;
                    break;
                }
            }

            float normalizedPos = -1.0f;
            if (firstSoundIdx > 1) {
                const float firstSoundNorm = (float)firstSoundIdx / (float)cached.peaks.size();
                normalizedPos = ApplySilenceSkipPreroll(firstSoundNorm,
                                                        info.durationSeconds,
                                                        state.settings.silencePrerollMs);
            }

            s_cache.filePath = info.filePath;
            s_cache.thresholdDb = state.settings.silenceThresholdDb;
            s_cache.normalizedPos = normalizedPos;
            s_cache.peakCount = peakCount;
            s_cache.skipApplied = false;

            if (normalizedPos >= 0.02f) {
                const float cur = state.audioEngine.getPlaybackPosition();
                if (ShouldApplySilenceSkip(cur, normalizedPos, info.durationSeconds)) {
                    state.audioEngine.seekToPosition(normalizedPos);
                } else {
                    DIAG_ACTION_FMT("Audio",
                        "SilenceSkipRewindAvoided: cur=%.3f target=%.3f dur=%.2f",
                        cur, normalizedPos, info.durationSeconds);
                }
                s_cache.skipApplied = true;
            }
            return;
        }
    }

    if (!wf || wf->peaks.empty()) return;

    const uint64_t peakCount = (uint64_t)wf->peaks.size();
    if (s_cache.filePath == info.filePath &&
        s_cache.thresholdDb == state.settings.silenceThresholdDb &&
        s_cache.peakCount == peakCount) {
        if (!s_cache.skipApplied && s_cache.normalizedPos >= 0.02f) {
            const float cur = state.audioEngine.getPlaybackPosition();
            if (ShouldApplySilenceSkip(cur, s_cache.normalizedPos, info.durationSeconds)) {
                state.audioEngine.seekToPosition(s_cache.normalizedPos);
            } else {
                DIAG_ACTION_FMT("Audio",
                    "SilenceSkipRewindAvoided: cur=%.3f target=%.3f dur=%.2f",
                    cur, s_cache.normalizedPos, info.durationSeconds);
            }
            s_cache.skipApplied = true;
        }
        return;
    }

    float thresholdLinear = std::pow(10.0f, state.settings.silenceThresholdDb / 20.0f);
    int firstSoundIdx = -1;
    for (int i = 0; i < (int)wf->peaks.size(); ++i) {
        if (std::abs(wf->peaks[i]) > thresholdLinear) {
            firstSoundIdx = i;
            break;
        }
    }

    float normalizedPos = -1.0f;
    if (firstSoundIdx > 1) {
        const float firstSoundNorm = (float)firstSoundIdx / (float)wf->peaks.size();
        normalizedPos = ApplySilenceSkipPreroll(firstSoundNorm,
                                                info.durationSeconds,
                                                state.settings.silencePrerollMs);
    }

    s_cache.filePath = info.filePath;
    s_cache.thresholdDb = state.settings.silenceThresholdDb;
    s_cache.normalizedPos = normalizedPos;
    s_cache.peakCount = peakCount;
    s_cache.skipApplied = false;

    if (normalizedPos >= 0.02f) {
        const float cur = state.audioEngine.getPlaybackPosition();
        if (ShouldApplySilenceSkip(cur, normalizedPos, info.durationSeconds)) {
            state.audioEngine.seekToPosition(normalizedPos);
        } else {
            DIAG_ACTION_FMT("Audio",
                "SilenceSkipRewindAvoided: cur=%.3f target=%.3f dur=%.2f",
                cur, normalizedPos, info.durationSeconds);
        }
        s_cache.skipApplied = true;
    }
}

static void SyncCurrentFileIdToLoadedAudio(AppState& state) {
    const std::string loadedPath = state.audioEngine.getLoadedFilePath();
    if (loadedPath.empty()) {
        state.currentFileId = -1;
        state.clearPendingAudioTarget();
        return;
    }

    if (aura::ui::IsRelinkAudition(state)) {
        state.currentFileId = -1;
        state.clearPendingAudioTarget();
        return;
    }
    if (state.viewMode == ViewMode::Browser) {
        state.currentFileId = -1;
        state.clearPendingAudioTarget();
        return;
    }

    AudioRecord record = state.database.getFileByPath(loadedPath);
    state.currentFileId = (record.id > 0) ? record.id : -1;
    state.clearPendingAudioTarget();
}

// 加载完成后应用 Mini 波形预设跳转点并执行跳过开头无声（由 WindowsMain 在 pumpLoadFileIfPending 为 true 时调用）
void OnAudioLoadPumped(AppState& state) {
    SyncCurrentFileIdToLoadedAudio(state);

    // seek / autoplay 已经由 AudioEngine 内部处理：
    // 1) m_pendingNormalizedSeek
    // 2) m_loadAsyncPlayWhenReady
    // 这里不要再重复 seek / play，否则会在加载完成瞬间造成二次控制。
    state.uiState.pendingMiniWaveSeekPos = -1.0f;

    // 跳过开头无声：加载完成后若开启则根据波形/缓存找到首个有音位置并 seek（此前未调用导致功能失效）
    MaybeSkipLeadingSilence(state);

    // F-030: Loudness normalization — adjust playback gain based on LUFS
    // Only modify volume when normalization is enabled; otherwise preserve user's current volume
    if (state.settings.loudnessNormEnabled && state.currentFileId > 0) {
        float integrated = 0, momentary = 0, shortTerm = 0, truePeak = 0;
        std::string loadedPath = state.audioEngine.getLoadedFilePath();
        if (state.database.getLoudnessByPath(loadedPath, integrated, momentary, shortTerm, truePeak) && integrated > -70.0f) {
            float gainDb = state.settings.loudnessNormTargetLUFS - integrated;
            if (gainDb < -20.0f) gainDb = -20.0f;
            if (gainDb >  20.0f) gainDb =  20.0f;
            float linearGain = std::pow(10.0f, gainDb / 20.0f);
            state.audioEngine.setVolume(state.settings.defaultVolume * linearGain);
        }
        // If no LUFS data and normalization is on, don't reset — keep current volume
    }
}
