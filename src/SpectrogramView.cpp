// 频谱图：后台计算、边算边上传、悬停读数，以及 Magic EQ 选中频段的遮罩。
// 函数体从 main.cpp 原样搬来；入口说明见 SpectrogramView.h。

#include "SpectrogramView.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "BuildConfig.h"
#include "CenterSenseDsp.h"
#include "DiagnosticsLogger.h"
#include "MainPathText.h"
#include "SpectrogramColumnRenderer.h"
#include "SpectrogramMath.h"
#include "Theme.h"
#include "platform/audio_data_source.h"
#include "platform/system.h"

#include "imgui.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <future>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

static float SpectrogramFrequencyToScreenY(const ImVec2& rectMin,
                                           const ImVec2& rectMax,
                                           float frequencyHz,
                                           float sampleRate)
{
    const float norm = SpectrogramFrequencyHzToReadableNorm(frequencyHz, sampleRate);
    return rectMax.y - norm * (rectMax.y - rectMin.y);
}

void DrawMagicEQSelectionOverlay(ImDrawList* drawList, const ImVec2& rectMin,
                                        const ImVec2& rectMax, float sampleRate,
                                        const MagicEQSettings& settings) {
    if (!drawList || sampleRate <= 0.0f || rectMax.x <= rectMin.x || rectMax.y <= rectMin.y) return;
    float lowHz = 0.0f, highHz = 0.0f;
    CenterSenseDsp::magicEQEdges(settings.centerFreq, settings.halfWidthPercent, lowHz, highHz);
    float yHigh = SpectrogramFrequencyToScreenY(rectMin, rectMax, highHz, sampleRate);
    float yLow = SpectrogramFrequencyToScreenY(rectMin, rectMax, lowHz, sampleRate);
    yHigh = std::clamp(yHigh, rectMin.y, rectMax.y);
    yLow = std::clamp(yLow, rectMin.y, rectMax.y);
    if (yLow < yHigh) std::swap(yLow, yHigh);

    const ThemeColorScheme& theme = ThemeColors::current();
    const ImVec4& sourceColor = settings.mode == MagicEQMode::Notch
        ? theme.waveformSelectionEdge : theme.controlAccent;
    // A neutral veil communicates the processed range without tinting the sound image.
    // The colored edge remains the mode cue; bypass draws nothing.
    const ImU32 bandColor = IM_COL32(5, 10, 16, 132);
    const ImU32 edgeColor = ImGui::GetColorU32(ImVec4(sourceColor.x, sourceColor.y, sourceColor.z, 0.92f));
    if (!settings.enabled) return;
    if (settings.mode == MagicEQMode::Notch) {
        drawList->AddRectFilled(ImVec2(rectMin.x, yHigh), ImVec2(rectMax.x, yLow), bandColor);
    } else {
        drawList->AddRectFilled(ImVec2(rectMin.x, rectMin.y), ImVec2(rectMax.x, yHigh), bandColor);
        drawList->AddRectFilled(ImVec2(rectMin.x, yLow), ImVec2(rectMax.x, rectMax.y), bandColor);
    }
    drawList->AddLine(ImVec2(rectMin.x, yHigh), ImVec2(rectMax.x, yHigh), edgeColor, 1.5f);
    drawList->AddLine(ImVec2(rectMin.x, yLow), ImVec2(rectMax.x, yLow), edgeColor, 1.5f);
    const float centerY = SpectrogramFrequencyToScreenY(rectMin, rectMax, settings.centerFreq, sampleRate);
    drawList->AddLine(ImVec2(rectMin.x, centerY), ImVec2(rectMax.x, centerY),
                      ImGui::GetColorU32(ImVec4(sourceColor.x, sourceColor.y, sourceColor.z, 0.48f)), 1.0f);
}

static void FormatSpectrogramFrequencyLabel(float frequencyHz, char* out, size_t outSize)
{
    if (frequencyHz >= 1000.0f) {
        const float khz = frequencyHz / 1000.0f;
        if (khz >= 10.0f || std::abs(khz - std::round(khz)) < 0.05f) {
            snprintf(out, outSize, "%.0f kHz", khz);
        } else {
            snprintf(out, outSize, "%.1f kHz", khz);
        }
    } else {
        snprintf(out, outSize, "%.0f Hz", frequencyHz);
    }
}

void DrawSpectrogramReadoutOverlay(const ImVec2& rectMin,
                                          const ImVec2& rectMax,
                                          float sampleRate)
{
#if ARIS_PREVIEW_ISOLATION
    if(g_appState)g_appState->qaRegions.spectrumDrawFrame=ImGui::GetFrameCount();
#endif
    if (rectMax.x <= rectMin.x + 20.0f || rectMax.y <= rectMin.y + 20.0f) {
        return;
    }

    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (!ImGui::IsMouseHoveringRect(rectMin, rectMax)) {
        return;
    }

    const ImVec2 mouse = ImGui::GetIO().MousePos;
    if (mouse.x < rectMin.x || mouse.x > rectMax.x || mouse.y < rectMin.y || mouse.y > rectMax.y) {
        return;
    }

    const float normFromBottom = std::clamp((rectMax.y - mouse.y) / (rectMax.y - rectMin.y), 0.0f, 1.0f);
    const float hoverHz = SpectrogramReadableNormToFrequencyHz(normFromBottom, sampleRate);
    char hoverLabel[32];
    FormatSpectrogramFrequencyLabel(hoverHz, hoverLabel, sizeof(hoverLabel));

    dl->AddLine(ImVec2(rectMin.x, mouse.y), ImVec2(rectMax.x, mouse.y), IM_COL32(230, 238, 246, 92), 1.0f);
    dl->AddLine(ImVec2(mouse.x, rectMin.y), ImVec2(mouse.x, rectMax.y), IM_COL32(230, 238, 246, 72), 1.0f);

    const ImVec2 labelSize = ImGui::CalcTextSize(hoverLabel);
    ImVec2 labelPos(mouse.x + 10.0f, mouse.y - labelSize.y - 8.0f);
    labelPos.x = std::min(labelPos.x, rectMax.x - labelSize.x - 8.0f);
    labelPos.y = std::max(labelPos.y, rectMin.y + 6.0f);
    dl->AddRectFilled(ImVec2(labelPos.x - 6.0f, labelPos.y - 4.0f),
                      ImVec2(labelPos.x + labelSize.x + 6.0f, labelPos.y + labelSize.y + 4.0f),
                      IM_COL32(8, 12, 18, 230),
                      5.0f);
    dl->AddText(labelPos, IM_COL32(235, 242, 250, 245), hoverLabel);
}

struct SpectrogramPixelsResult {
    bool success = false;
    std::string filePath;
    int fftSize = 0;
    bool split = false;
    bool reversed = false;
    uint64_t token = 0;
    uint64_t timelineFrames = 0;
    uint64_t decodedFrames = 0;
    uint64_t reportedFrames = 0;
    uint32_t sampleRate = 0;
    int texWidth = 0;
    int texHeight = 0;
    std::chrono::steady_clock::time_point requestStartedAt{};
    std::chrono::steady_clock::time_point generateCompletedAt{};
    std::vector<uint8_t> pixels;
};

// Generate spectrogram pixels from audio file (CPU-only, no OpenGL calls)
// fftSize: 512-16384 (higher = more frequency detail, slower)
// maxTexWidth: texture width limit (higher = more time detail)
static bool GenerateSpectrogramPixels(const std::string& filePath, std::vector<uint8_t>& outPixels, int& outWidth, int& outHeight,
                                      int fftSize = 4096, int maxTexWidth = 8192,
                                      const std::atomic<uint64_t>* activeTokenPtr = nullptr,
                                      uint64_t requestToken = 0,
                                      std::vector<uint8_t>* progressivePixels = nullptr,
                                      std::mutex* progressiveMutex = nullptr,
                                      std::atomic<int>* progressiveReadyCols = nullptr,
                                      std::atomic<int>* progressiveWidth = nullptr,
                                      std::atomic<int>* progressiveHeight = nullptr,
                                      uint32_t engineSampleRate = 0,
                                      uint64_t displayTimelineFrames = 0,
                                      uint64_t* outDecodedFrames = nullptr,
                                      uint64_t* outReportedFrames = nullptr) {
    DIAG_SCOPED_DETAIL("Spectrogram", "generatePixels");
    Platform::WriteDebuggerOutput(("GenerateSpectrogramTexture: " + filePath + " FFT=" + std::to_string(fftSize) + "\n").c_str());
    // Validate FFT size (must be power of 2)
    if (fftSize < 512) fftSize = 512;
    if (fftSize > 16384) fftSize = 16384;
    maxTexWidth = std::clamp(maxTexWidth, 256, 16384);

    // Decode audio file
    // Use the same decoder configuration as AudioEngine waveform extraction.
    //    波形用 (channels=0, sampleRate=engineSR) 解码 — engineSR 通常为 48000。
    //    如果频谱用 native rate (0)，44.1k 文件会产生不同帧数（600k vs 653k），
    //    归一化 [0,1] 映射到不同的绝对时间 → 不同采样率的文件偏移量不同。
    //    解码后手动混缩为 mono 用于 FFT 分析。
    Platform::AudioDataSource::Decoder decoder;
    const uint32_t decodeSR = (engineSampleRate > 0) ? engineSampleRate : 48000;
    const auto initResult = Platform::AudioDataSource::InitializeDecoderFromFileWithFormat(
        decoder, filePath, 0, decodeSR);
    if (!initResult.Succeeded()) {
        Platform::WriteDebuggerOutput("  Failed to decode audio file\n");
        DIAG_ACTION_FMT("Spectrogram", "DecodeInitFailed: file=%s", filePath.c_str());
        return false;
    }

    const auto decoderFormat = Platform::AudioDataSource::QueryDataFormat(
        Platform::AudioDataSource::BorrowDataSource(decoder));
    const uint32_t nCh = decoderFormat.channels > 0 ? decoderFormat.channels : 1;

    const auto totalFrames =
        Platform::AudioDataSource::QueryLength(
            Platform::AudioDataSource::BorrowDataSource(decoder)).frames;
    if (outReportedFrames) {
        *outReportedFrames = totalFrames;
    }

    // 读到 EOF 为止（totalFrames 对 MP3 VBR / WAV FACT chunk 可能不准）。
    // 解码多声道数据，再手动混缩为 mono。
    std::vector<float> samples;  // mono output
    samples.reserve(totalFrames > 0 ? (size_t)totalFrames : 441000);
    const int kDecodeChunkFrames = 16384;
    std::vector<float> decodeChunk((size_t)kDecodeChunkFrames * (size_t)nCh);
    uint64_t framesRead = 0;
    while (true) {
        if (activeTokenPtr &&
            requestToken != activeTokenPtr->load(std::memory_order_acquire)) {
            Platform::AudioDataSource::UninitializeDecoder(decoder);
            DIAG_ACTION_FMT("Spectrogram", "DecodeCancelled: file=%s token=%llu", filePath.c_str(), (unsigned long long)requestToken);
            return false;
        }
        const auto readResult = Platform::AudioDataSource::ReadPcmFrames(
            Platform::AudioDataSource::BorrowDataSource(decoder),
            decodeChunk.data(),
            kDecodeChunkFrames);
        const auto got = readResult.framesRead;
        if (got == 0) break;
        // Downmix to mono: average all channels per frame
        if (nCh == 1) {
            samples.insert(samples.end(), decodeChunk.begin(), decodeChunk.begin() + (ptrdiff_t)got);
        } else {
            const float invCh = 1.0f / (float)nCh;
            for (uint64_t f = 0; f < got; ++f) {
                float sum = 0.0f;
                for (uint32_t c = 0; c < nCh; ++c)
                    sum += decodeChunk[(size_t)(f * nCh + c)];
                samples.push_back(sum * invCh);
            }
        }
        framesRead += got;
    }
    Platform::AudioDataSource::UninitializeDecoder(decoder);
    if (outDecodedFrames) {
        *outDecodedFrames = framesRead;
    }

    // 🔍 诊断：对比频谱解码帧数 vs totalFrames，排查对齐问题
    {
        char diagBuf[512];
        snprintf(diagBuf, sizeof(diagBuf),
            "SPECT_DECODE: file=%s ch=%u decodeSR=%u totalFrames=%llu framesRead=%llu diff=%lld monoSamples=%zu",
            filePath.c_str(), (unsigned)nCh, (unsigned)decodeSR,
            (unsigned long long)totalFrames, (unsigned long long)framesRead,
            (long long)framesRead - (long long)totalFrames,
            samples.size());
        Platform::WriteDebuggerOutput(diagBuf);
        Platform::WriteDebuggerOutput("\n");
        DIAG_ACTION("Spectrogram", diagBuf);
        DIAG_ACTION_FMT("Spectrogram",
            "InputProfile: framesRead=%llu reportedFrames=%llu diff=%lld channels=%u sampleRate=%u durationSec=%.3f file=%s",
            (unsigned long long)framesRead,
            (unsigned long long)totalFrames,
            (long long)framesRead - (long long)totalFrames,
            (unsigned)nCh,
            (unsigned)decodeSR,
            decodeSR > 0 ? (double)framesRead / (double)decodeSR : 0.0,
            PathSuffixForDiag(filePath, 64).c_str());
    }

    const uint64_t timelineFrames = displayTimelineFrames > 0 ? displayTimelineFrames : framesRead;
    const SpectrogramPlan plan = BuildSpectrogramPlan(timelineFrames, fftSize);
    if (!plan.ok) {
        DIAG_ACTION_FMT("Spectrogram", "DecodeNoFrames: file=%s", filePath.c_str());
        return false;
    }
    fftSize = plan.fftSize;

    // FFT parameters: higher overlap gives smoother time resolution.
    const int hopSize = plan.hopSize;
    const int numBins = plan.numBins;
    const int numFrames = plan.numFrames;
    DIAG_ACTION_FMT("Spectrogram",
        "Plan: framesRead=%llu timelineFrames=%llu diff=%lld fft=%d hop=%d numFrames=%d numBins=%d reqTexWidth=%d file=%s",
        (unsigned long long)framesRead,
        (unsigned long long)timelineFrames,
        (long long)timelineFrames - (long long)framesRead,
        fftSize,
        hopSize,
        numFrames,
        numBins,
        maxTexWidth,
        PathSuffixForDiag(filePath, 64).c_str());

    // Generate spectrogram data
    // Higher texture dimensions preserve fine spectrogram detail.
    int texWidth = std::min(numFrames, maxTexWidth);  // Match current viewport demand
    int texHeight = ComputeReadableSpectrogramTextureHeight(numBins);
    std::vector<uint8_t> pixels(texWidth * texHeight * 4);
    int flushedCols = 0;
    if (progressivePixels && progressiveMutex && progressiveReadyCols && progressiveWidth && progressiveHeight) {
        std::lock_guard<std::mutex> lk(*progressiveMutex);
        progressivePixels->assign((size_t)texWidth * (size_t)texHeight * 4, 0u);
        progressiveReadyCols->store(0, std::memory_order_release);
        progressiveWidth->store(texWidth, std::memory_order_release);
        progressiveHeight->store(texHeight, std::memory_order_release);
    }

    auto flushProgressiveCols = [&](int uptoExclusive) {
        if (!progressivePixels || !progressiveMutex || !progressiveReadyCols) return;
        int endCol = std::clamp(uptoExclusive, 0, texWidth);
        int startCol = flushedCols;
        if (endCol <= startCol) return;
        std::lock_guard<std::mutex> lk(*progressiveMutex);
        if ((int)progressivePixels->size() != texWidth * texHeight * 4) return;
        for (int row = 0; row < texHeight; ++row) {
            size_t src = ((size_t)row * (size_t)texWidth + (size_t)startCol) * 4u;
            size_t dst = src;
            size_t bytes = (size_t)(endCol - startCol) * 4u;
            memcpy(progressivePixels->data() + dst, pixels.data() + src, bytes);
        }
        flushedCols = endCol;
        progressiveReadyCols->store(endCol, std::memory_order_release);
    };

    const auto duration = static_cast<float>(static_cast<double>(timelineFrames) / decodeSR);
    SpectrogramColumnRenderer renderer(fftSize, decodeSR, duration, texHeight);
    const auto& fftBank = renderer.Plan();
    DIAG_ACTION_FMT("Spectrogram", "FftBank: enabled=%d low=%d mid=%d high=%d file=%s",
        fftBank.enabled ? 1 : 0, fftBank.lowFftSize, fftBank.midFftSize, fftBank.highFftSize,
        PathSuffixForDiag(filePath, 64).c_str());

    // Process each time frame
    for (int col = 0; col < texWidth; col++) {
        // 用户切歌后尽快中断旧任务，避免长时 FFT 占用后台线程
        if (activeTokenPtr && ((col & 3) == 0)) {
            if (requestToken != activeTokenPtr->load(std::memory_order_acquire)) {
                DIAG_ACTION_FMT("Spectrogram", "FftCancelled: file=%s token=%llu", filePath.c_str(), (unsigned long long)requestToken);
                return false;
            }
        }

        const auto center = static_cast<int64_t>(ComputeSpectrogramWindowStartForColumn(
            col, texWidth, timelineFrames, fftSize)) + fftSize / 2;
        renderer.Render(samples.data(), samples.size(), center,
                        pixels.data() + static_cast<size_t>(col) * 4, static_cast<size_t>(texWidth) * 4);

        // Progressive publish: reveal spectrogram left->right while background FFT is still running.
        if ((col & 63) == 63) {
            flushProgressiveCols(col + 1);
        }
    }
    flushProgressiveCols(texWidth);

    outWidth = texWidth;
    outHeight = texHeight;
    outPixels = std::move(pixels);

    char debugMsg[256];
    snprintf(debugMsg, sizeof(debugMsg), "  Spectrogram generated pixels: %dx%d\n", texWidth, texHeight);
    Platform::WriteDebuggerOutput(debugMsg);

    return true;
}

void PumpSpectrogramAsync(AppState& state, const AudioFileInfo& fileInfo, bool allowLaunch) {
    static std::future<SpectrogramPixelsResult> s_future;
    static bool s_inFlight = false;
    static std::atomic<uint64_t> s_tokenCounter{0};
    static std::atomic<uint64_t> s_activeToken{0};
    static std::string s_requestedPath;
    static int s_requestedFft = 0;
    static bool s_requestedSplit = false;
    static int s_requestedTexWidth = 0;
    static uint64_t s_requestedTimelineFrames = 0;
    static uint32_t s_requestedSampleRate = 0;
    static std::vector<uint8_t> s_progressivePixels;
    static std::mutex s_progressiveMutex;
    static std::atomic<int> s_progressiveReadyCols{0};
    static std::atomic<int> s_progressiveWidth{0};
    static std::atomic<int> s_progressiveHeight{0};
    static uint64_t s_progressiveToken = 0;
    static int s_lastUploadedProgressCols = 0;
    static uint64_t s_lastProgressUploadTick = 0;
    static std::chrono::steady_clock::time_point s_requestStartedAt{};
    static bool s_loggedFirstUsableReady = false;
    // T-298: spectrogram is rendered as a single full-resolution pass and
    // streamed strictly left-to-right via progressive uploads. The previous
    // low-width preview + promotion-to-full-width path has been removed
    // because it produced the "rough then refine" two-stage flicker users
    // explicitly rejected.

    auto clearProgressiveState = [&]() {
        s_lastUploadedProgressCols = 0;
        s_lastProgressUploadTick = 0;
        s_progressiveReadyCols.store(0, std::memory_order_release);
        s_progressiveWidth.store(0, std::memory_order_release);
        s_progressiveHeight.store(0, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lk(s_progressiveMutex);
            std::vector<uint8_t>().swap(s_progressivePixels);
        }
    };

    // 0) Progressive upload while background job is still running.
    if (s_inFlight) {
        int pw = s_progressiveWidth.load(std::memory_order_acquire);
        int ph = s_progressiveHeight.load(std::memory_order_acquire);
        int readyCols = s_progressiveReadyCols.load(std::memory_order_acquire);
        uint64_t nowTick = Platform::MonotonicMilliseconds();
        bool canUpload = (readyCols > s_lastUploadedProgressCols) &&
                         (pw > 0 && ph > 0) &&
                         (s_progressiveToken == s_activeToken.load(std::memory_order_acquire)) &&
                         ((nowTick - s_lastProgressUploadTick >= 80) || readyCols == pw);
        if (canUpload) {
            std::vector<uint8_t> snapshot;
            {
                std::lock_guard<std::mutex> lk(s_progressiveMutex);
                snapshot = s_progressivePixels;
            }
            if (!snapshot.empty()) {
                UploadSpectrogramTexture(state.spectrogramTexture, state.spectrogramWidth, state.spectrogramHeight,
                                         snapshot, pw, ph);
                s_lastUploadedProgressCols = readyCols;
                s_lastProgressUploadTick = nowTick;
                const int firstUsableCols = std::clamp(pw / 8, 48, 160);
                if (!s_loggedFirstUsableReady &&
                    readyCols >= firstUsableCols &&
                    s_requestStartedAt.time_since_epoch().count() != 0) {
                    const double readyMs = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - s_requestStartedAt).count();
                    DiagnosticsLogger::instance().logPerformance("Spectrogram", "firstUsableReady", readyMs);
                    s_loggedFirstUsableReady = true;
                }
            }
        }
    }

    const int effectiveSpectrogramFft = ComputeReadableSpectrogramAnalysisFftSize(
        state.spectrogramFFTSize, fileInfo.durationSeconds);

    // 1) Harvest finished background result and upload on main thread.
    if (s_inFlight && s_future.valid() &&
        s_future.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready) {
        SpectrogramPixelsResult r = s_future.get();
        s_inFlight = false;
        if (r.success && r.token == s_activeToken.load(std::memory_order_acquire) &&
            r.filePath == fileInfo.filePath &&
            r.fftSize == effectiveSpectrogramFft &&
            r.split == state.spectrogramSplit &&
            r.timelineFrames == fileInfo.totalFrames &&
            r.sampleRate == fileInfo.sampleRate) {
            if (r.requestStartedAt.time_since_epoch().count() != 0) {
                const auto now = std::chrono::steady_clock::now();
                const double totalMs = std::chrono::duration<double, std::milli>(now - r.requestStartedAt).count();
                DiagnosticsLogger::instance().logPerformance("Spectrogram", "asyncTotal", totalMs);
                if (r.generateCompletedAt.time_since_epoch().count() != 0) {
                    const double queueReadyMs =
                        std::chrono::duration<double, std::milli>(r.generateCompletedAt - r.requestStartedAt).count();
                    DiagnosticsLogger::instance().logPerformance("Spectrogram", "generateToReady", queueReadyMs);
                }
            }
            if (!s_loggedFirstUsableReady && r.requestStartedAt.time_since_epoch().count() != 0) {
                const double readyMs = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - r.requestStartedAt).count();
                DiagnosticsLogger::instance().logPerformance("Spectrogram", "firstUsableReady", readyMs);
                s_loggedFirstUsableReady = true;
            }
            UploadSpectrogramTexture(state.spectrogramTexture, state.spectrogramWidth, state.spectrogramHeight,
                                     r.pixels, r.texWidth, r.texHeight);
            state.spectrogramNeedsUpdate = false;
            state.lastSpectrogramFFTSize = effectiveSpectrogramFft;
            state.spectrogramFilePath = fileInfo.filePath;
            state.spectrogramTimelineFrames = r.timelineFrames;
            state.spectrogramSampleRate = r.sampleRate;
            DIAG_ACTION_FMT("Spectrogram",
                "UploadReady: decodedFrames=%llu reportedFrames=%llu timelineFrames=%llu fileInfoFrames=%llu diffTimelineDecoded=%lld diffFileTimeline=%lld sampleRate=%u tex=%dx%d file=%s",
                (unsigned long long)r.decodedFrames,
                (unsigned long long)r.reportedFrames,
                (unsigned long long)r.timelineFrames,
                (unsigned long long)fileInfo.totalFrames,
                (long long)r.timelineFrames - (long long)r.decodedFrames,
                (long long)fileInfo.totalFrames - (long long)r.timelineFrames,
                (unsigned)r.sampleRate,
                r.texWidth,
                r.texHeight,
                PathSuffixForDiag(r.filePath, 64).c_str());
            clearProgressiveState();
        } else if (!r.success) {
            DIAG_ACTION_FMT("Spectrogram", "AsyncFailed: file=%s fft=%d split=%d token=%llu", r.filePath.c_str(), r.fftSize, (int)r.split, (unsigned long long)r.token);
            clearProgressiveState();
        } else {
            DIAG_ACTION_FMT("Spectrogram",
                "AsyncDiscarded: file=%s success=%d tokenMatch=%d pathMatch=%d fftMatch=%d splitMatch=%d timelineMatch=%d sampleRateMatch=%d",
                r.filePath.c_str(),
                (int)r.success,
                (int)(r.token == s_activeToken.load(std::memory_order_acquire)),
                (int)(r.filePath == fileInfo.filePath),
                (int)(r.fftSize == effectiveSpectrogramFft),
                (int)(r.split == state.spectrogramSplit),
                (int)(r.timelineFrames == fileInfo.totalFrames),
                (int)(r.sampleRate == fileInfo.sampleRate));
            clearProgressiveState();
        }
    }

    if (!state.showSpectrogram || !state.audioEngine.isLoaded() || fileInfo.filePath.empty()) return;

    const int fullTexWidth = std::clamp(state.spectrogramTexWidth, 384, 4096);

    bool settingsChanged = (state.lastSpectrogramFFTSize != effectiveSpectrogramFft);
    bool requestIdentityChanged = (s_requestedPath != fileInfo.filePath) ||
                                  (s_requestedFft != effectiveSpectrogramFft) ||
                                  (s_requestedSplit != state.spectrogramSplit) ||
                                  (s_requestedTimelineFrames != fileInfo.totalFrames) ||
                                  (s_requestedSampleRate != fileInfo.sampleRate);
    // Request the full current panel width. Progressive FFT upload fills columns
    // left to right, so the first visible result keeps target resolution.

    // Width changes trigger a request even when file identity is unchanged.
    // The in-flight identity gate below decides whether to cancel or retain work.

    int desiredTexWidth = std::clamp(fullTexWidth, 384, 4096);

    bool needNewRequest = state.spectrogramNeedsUpdate ||
                          state.spectrogramFilePath != fileInfo.filePath ||
                          state.spectrogramTimelineFrames != fileInfo.totalFrames ||
                          state.spectrogramSampleRate != fileInfo.sampleRate ||
                          settingsChanged ||
                          requestIdentityChanged ||
                          (s_requestedTexWidth != desiredTexWidth);

    // 2) Launch background compute when needed (single in-flight job).
    // Only cancel in-flight work when request parameters actually changed.
    // Do not cancel just because current texture is still from previous file.
    if (s_inFlight && requestIdentityChanged) {
        uint64_t newToken = s_tokenCounter.fetch_add(1, std::memory_order_acq_rel) + 1;
        s_activeToken.store(newToken, std::memory_order_release);
        clearProgressiveState();
    }

    if (!allowLaunch) return;

    if (!s_inFlight && needNewRequest) {
        uint64_t newToken = s_tokenCounter.fetch_add(1, std::memory_order_acq_rel) + 1;
        s_activeToken.store(newToken, std::memory_order_release);
        s_requestedPath = fileInfo.filePath;
        s_requestedFft = effectiveSpectrogramFft;
        s_requestedSplit = state.spectrogramSplit;
        s_requestedTexWidth = desiredTexWidth;
        s_requestedTimelineFrames = fileInfo.totalFrames;
        s_requestedSampleRate = fileInfo.sampleRate;
        // T-298: promotion path removed — always single full-resolution pass.
        state.spectrogramNeedsUpdate = false;
        s_progressiveToken = newToken;
        s_requestStartedAt = std::chrono::steady_clock::now();
        s_loggedFirstUsableReady = false;
        clearProgressiveState();

        const std::string reqPath = s_requestedPath;
        const int reqFft = s_requestedFft;
        const bool reqSplit = s_requestedSplit;
        const uint64_t reqToken = s_activeToken.load(std::memory_order_acquire);
        const int reqTexWidth = s_requestedTexWidth;
        const uint64_t reqTimelineFrames = s_requestedTimelineFrames;
        const uint32_t reqSampleRate = s_requestedSampleRate;
        const std::atomic<uint64_t>* activeTokenPtr = &s_activeToken;
        // Decode at the same sample rate used by the waveform worker.
        const uint32_t reqEngineSR = state.audioEngine.getEngineSampleRate();
        DIAG_ACTION_FMT("Spectrogram",
            "Request: timelineFrames=%llu sampleRate=%u fft=%d texWidth=%d split=%d file=%s",
            (unsigned long long)reqTimelineFrames,
            (unsigned)reqSampleRate,
            reqFft,
            reqTexWidth,
            reqSplit ? 1 : 0,
            PathSuffixForDiag(reqPath, 64).c_str());
        DiagnosticsLogger::instance().logMetric("Spectrogram", "RequestedColumns", (double)reqTexWidth);

        s_future = std::async(std::launch::async, [reqPath, reqFft, reqSplit, reqToken, reqTexWidth, reqTimelineFrames, reqSampleRate, activeTokenPtr, reqEngineSR]() {
            SpectrogramPixelsResult r;
            r.filePath = reqPath;
            r.fftSize = reqFft;
            r.split = reqSplit;
            r.token = reqToken;
            r.timelineFrames = reqTimelineFrames;
            r.sampleRate = reqSampleRate;
            r.requestStartedAt = std::chrono::steady_clock::now();
            r.success = GenerateSpectrogramPixels(reqPath, r.pixels, r.texWidth, r.texHeight,
                                                   reqFft, reqTexWidth, activeTokenPtr, reqToken,
                                                   &s_progressivePixels, &s_progressiveMutex,
                                                   &s_progressiveReadyCols, &s_progressiveWidth, &s_progressiveHeight,
                                                   reqEngineSR, reqTimelineFrames,
                                                   &r.decodedFrames, &r.reportedFrames);
            r.generateCompletedAt = std::chrono::steady_clock::now();
            return r;
        });
        s_inFlight = true;
    }
}
