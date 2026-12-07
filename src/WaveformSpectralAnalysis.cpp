#include "WaveformSpectralAnalysis.h"

#include "AudioEngine.h"
#include "DiagnosticsLogger.h"
#include "SpectrumFft.h"
#include "platform/audio_data_source.h"
#include "platform/system.h"

#include <chrono>
#include <cstring>

namespace WaveformSpectralColor {
namespace {

Timeline Analyze(const std::string& path, uint64_t totalFrames, uint32_t sampleRate,
                 bool mono, int channelSolo, const std::atomic_bool& canceled)
{
#ifdef _WIN32
    Platform::SetThreadBackgroundMode(true);
#endif
    namespace Reader = Platform::AudioDataSource;
    Reader::Decoder decoder;
    const uint32_t requestedChannels = (mono || channelSolo != 0) ? 1u : 0u;
    if (!Reader::InitializeDecoderFromFileWithFormatAndChannelMap(
            decoder, path, requestedChannels, sampleRate, channelSolo).Succeeded()) return {};
    const auto source = Reader::BorrowDataSource(decoder);
    const auto format = Reader::QueryDataFormat(source);
    if (!format.Succeeded() || format.channels < 1 || format.channels > 64 ||
        format.sampleRate != sampleRate) return {};

    const int channels = static_cast<int>(format.channels);
    const int fftSize = FftSize(sampleRate);
    const int half = fftSize / 2;
    const int columns = std::min(AnalysisColumns(totalFrames, sampleRate), 4200 / channels);
    Timeline output{channels, std::vector<uint8_t>(static_cast<size_t>(columns) * channels)};
    std::vector<float> interleaved(static_cast<size_t>(fftSize) * channels);
    std::vector<float> window(fftSize);
    std::vector<std::complex<float>> spectrum(fftSize);
    for (int sample = 0; sample < fftSize; ++sample) window[sample] = HannWindow(sample, fftSize);

    uint64_t decoderPosition = 0;
    uint64_t bufferStart = 0;
    for (int column = 0; column < columns; ++column) {
        if (canceled.load(std::memory_order_relaxed)) return {};
        const uint64_t center = static_cast<uint64_t>((column + 0.5) * (static_cast<double>(totalFrames) / columns));
        const uint64_t start = center < static_cast<uint64_t>(half) ? 0 : center - half;
        const int padding = center < static_cast<uint64_t>(half) ? half - static_cast<int>(center) : 0;
        const int requested = static_cast<int>(std::min<uint64_t>(fftSize - padding, totalFrames - start));
        int retained = 0;
        if (start < decoderPosition) {
            retained = static_cast<int>(decoderPosition - start);
            const size_t offset = static_cast<size_t>(start - bufferStart) * channels;
            std::memmove(interleaved.data(), interleaved.data() + offset,
                         static_cast<size_t>(retained) * channels * sizeof(float));
        } else if (start > decoderPosition) {
            if (!Reader::SeekPcmFrame(source, start).Succeeded()) return {};
            decoderPosition = start;
        }
        bufferStart = start;
        if (requested > retained) {
            const auto got = Reader::ReadPcmFrames(
                source, interleaved.data() + static_cast<size_t>(retained) * channels,
                requested - retained).framesRead;
            decoderPosition += got;
            retained += static_cast<int>(got);
        }
        if (retained == 0) break;

        for (int channel = 0; channel < channels; ++channel) {
            if (canceled.load(std::memory_order_relaxed)) return {};
            float peak = 0.0f;
            std::fill(spectrum.begin(), spectrum.begin() + padding, std::complex<float>{});
            for (int sample = 0; sample < retained; ++sample) {
                const float value = interleaved[static_cast<size_t>(sample) * channels + channel];
                peak = std::max(peak, std::abs(value));
                spectrum[padding + sample] = value * window[padding + sample];
            }
            if (peak <= 0.001f) continue;
            std::fill(spectrum.begin() + padding + retained, spectrum.end(), std::complex<float>{});
            ForwardSpectrumFft(spectrum);
            output.codes[static_cast<size_t>(column) * channels + channel] = DominantFrequencyCode(spectrum, sampleRate);
        }
    }
    return output;
}

}

const Timeline* AnalysisCache::Update(const AudioFileInfo* file, uint64_t loadGeneration,
                                    bool mono, int channelSolo, bool enabled, bool waveformReady)
{
    const bool changed = file
        ? path_ != file->filePath || loadGeneration_ != loadGeneration || totalFrames_ != file->totalFrames ||
          sampleRate_ != file->sampleRate || mono_ != mono || channelSolo_ != channelSolo
        : !path_.empty();
    if (changed) {
        cancel_.store(true, std::memory_order_relaxed);
        timeline_ = {};
        attempted_ = false;
        path_ = file ? file->filePath : std::string{};
        loadGeneration_ = loadGeneration;
        totalFrames_ = file ? file->totalFrames : 0;
        sampleRate_ = file ? file->sampleRate : 0;
        mono_ = mono;
        channelSolo_ = channelSolo;
    }
    if (future_.valid() && future_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        try {
            auto ready = future_.get();
            if (!cancel_.load(std::memory_order_relaxed)) timeline_ = std::move(ready);
        } catch (...) {
            timeline_ = {};
        }
    }
    if (enabled && waveformReady && !attempted_ && !future_.valid() &&
        !path_.empty() && totalFrames_ > 0 && sampleRate_ > 0) {
        attempted_ = true;
        cancel_.store(false, std::memory_order_relaxed);
        DIAG_ACTION_FMT("WaveformSpectralColor", "Request generation=%llu frames=%llu rate=%u",
            static_cast<unsigned long long>(loadGeneration_), static_cast<unsigned long long>(totalFrames_), sampleRate_);
        try {
            future_ = std::async(std::launch::async,
                [path = path_, frames = totalFrames_, rate = sampleRate_, mono, channelSolo, cancel = &cancel_] {
                    return Analyze(path, frames, rate, mono, channelSolo, *cancel);
                });
        } catch (...) {
            timeline_ = {};
        }
    }
    return enabled && !timeline_.codes.empty() ? &timeline_ : nullptr;
}

const PaletteTable& AnalysisCache::Colors(PaletteRange range, uint32_t baseColor, bool lightSurface) noexcept
{
    if (!hasTable_ || !(range_ == range) || baseColor_ != baseColor || lightSurface_ != lightSurface) {
        colors_ = BuildPaletteTable(range, baseColor, lightSurface);
        range_ = range;
        baseColor_ = baseColor;
        lightSurface_ = lightSurface;
        hasTable_ = true;
    }
    return colors_;
}

}
