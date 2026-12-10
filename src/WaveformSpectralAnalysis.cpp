#include "WaveformSpectralAnalysis.h"

#include "DiagnosticsLogger.h"
#include "MediaFoundationAudioDecoder.h"
#include "SpectrumFft.h"
#include "platform/audio_data_source.h"
#include "platform/system.h"

#include <chrono>
#include <cstring>

namespace WaveformSpectralColor {
namespace {

// Analyzes one FFT window per channel and stores the dominant-frequency code. A broadband
// transient (punch) has no single dominant frequency, so when the tonal estimate yields no code
// but the column's energy spikes above the recent per-channel floor, the column is re-marked with
// the strongest band at full confidence so the punch stays visible in the spectral color.
void AnalyzeColumn(const std::vector<float>& interleaved, int channels, int fftSize, uint32_t sampleRate,
                   int padding, int retained, const std::vector<float>& window,
                   std::vector<std::complex<float>>& spectrum, std::vector<float>& energyFloor,
                   Timeline& output, int column,
                   const std::atomic_bool& canceled)
{
    for (int channel = 0; channel < channels; ++channel) {
        if (canceled.load(std::memory_order_relaxed)) return;
        float peak = 0.0f;
        std::fill(spectrum.begin(), spectrum.begin() + padding, std::complex<float>{});
        for (int sample = 0; sample < retained; ++sample) {
            const float value = interleaved[static_cast<size_t>(sample) * channels + channel];
            peak = std::max(peak, std::abs(value));
            spectrum[padding + sample] = value * window[padding + sample];
        }
        if (peak <= 0.001f) {
            energyFloor[channel] *= kOnsetFloorSmoothing;
            continue;
        }
        std::fill(spectrum.begin() + padding + retained, spectrum.end(), std::complex<float>{});
        ForwardSpectrumFft(spectrum);
        const FrequencyEstimate estimate = EstimateFrequency(spectrum, sampleRate);
        uint8_t code = estimate.code;
        if (code == 0 && estimate.audible &&
            estimate.totalEnergy > kOnsetEnergyGain * energyFloor[channel]) {
            code = PunchCode(estimate.strongestBand);
        }
        output.codes[static_cast<size_t>(column) * channels + channel] = code;
        energyFloor[channel] = energyFloor[channel] * kOnsetFloorSmoothing +
                               estimate.totalEnergy * (1.0f - kOnsetFloorSmoothing);
    }
}

// Formats that only Media Foundation can decode (WMA, M4A, AAC, ...): analyze the same decoded
// PCM the player uses, with the same mono / single-channel rules as the waveform.
Timeline AnalyzeDecoded(const std::string& path, bool mono, int channelSolo, const std::atomic_bool& canceled)
{
    HarkenSearch::MediaFoundationAudio::DecodedAudioBuffer decoded;
    std::string error;
    if (!HarkenSearch::MediaFoundationAudio::Decode(path, decoded, &error, &canceled)) return {};
    if (canceled.load(std::memory_order_relaxed)) return {};
    const int sourceChannels = static_cast<int>(decoded.channels);
    const uint32_t sampleRate = decoded.sampleRate;
    if (sourceChannels < 1 || sourceChannels > 64 || sampleRate < 8000 ||
        decoded.interleaved.size() < static_cast<size_t>(decoded.totalFrames) * sourceChannels) return {};

    const uint64_t totalFrames = decoded.totalFrames;
    std::vector<float> reduced;
    const std::vector<float>* pcm = &decoded.interleaved;
    int channels = sourceChannels;
    if ((mono || channelSolo != 0) && sourceChannels > 1) {
        channels = 1;
        reduced.resize(static_cast<size_t>(totalFrames));
        const bool solo = channelSolo > 0 && channelSolo <= sourceChannels;
        for (uint64_t frame = 0; frame < totalFrames; ++frame) {
            const float* in = decoded.interleaved.data() + frame * sourceChannels;
            float value = 0.0f;
            if (solo) value = in[channelSolo - 1];
            else {
                for (int channel = 0; channel < sourceChannels; ++channel) value += in[channel];
                value /= static_cast<float>(sourceChannels);
            }
            reduced[static_cast<size_t>(frame)] = value;
        }
        pcm = &reduced;
    }

    const int fftSize = FftSize(sampleRate);
    const int half = fftSize / 2;
    const int columns = std::min(AnalysisColumns(totalFrames, sampleRate), 4200 / channels);
    Timeline output{channels, std::vector<uint8_t>(static_cast<size_t>(columns) * channels)};
    std::vector<float> window(fftSize);
    std::vector<float> chunk(static_cast<size_t>(fftSize) * channels);
    std::vector<std::complex<float>> spectrum(fftSize);
    std::vector<float> energyFloor(channels, 0.0f);
    for (int sample = 0; sample < fftSize; ++sample) window[sample] = HannWindow(sample, fftSize);

    for (int column = 0; column < columns; ++column) {
        if (canceled.load(std::memory_order_relaxed)) return {};
        const uint64_t center = static_cast<uint64_t>((column + 0.5) * (static_cast<double>(totalFrames) / columns));
        const uint64_t start = center < static_cast<uint64_t>(half) ? 0 : center - half;
        const int padding = center < static_cast<uint64_t>(half) ? half - static_cast<int>(center) : 0;
        const int retained = static_cast<int>(std::min<uint64_t>(fftSize - padding, totalFrames - start));
        if (retained <= 0) break;
        std::memcpy(chunk.data(), pcm->data() + start * channels,
                    static_cast<size_t>(retained) * channels * sizeof(float));
        AnalyzeColumn(chunk, channels, fftSize, sampleRate, padding, retained, window, spectrum, energyFloor, output, column, canceled);
    }
    return canceled.load(std::memory_order_relaxed) ? Timeline{} : output;
}

} // namespace

Timeline AnalyzeFile(const std::string& path, bool mono, int channelSolo, const std::atomic_bool& canceled)
{
    if (canceled.load(std::memory_order_relaxed)) return {};
    constexpr uint32_t sampleRate = 24000;
    namespace Reader = Platform::AudioDataSource;
    Reader::Decoder decoder;
    const uint32_t requestedChannels = (mono || channelSolo != 0) ? 1u : 0u;
    if (!Reader::InitializeDecoderFromFileWithFormatAndChannelMap(
            decoder, path, requestedChannels, sampleRate, channelSolo).Succeeded()) {
        return HarkenSearch::MediaFoundationAudio::CanDecodeExtension(path)
            ? AnalyzeDecoded(path, mono, channelSolo, canceled) : Timeline{};
    }
    const auto source = Reader::BorrowDataSource(decoder);
    const auto format = Reader::QueryDataFormat(source);
    if (!format.Succeeded() || format.channels < 1 || format.channels > 64 ||
        format.sampleRate != sampleRate) return {};
    const auto length = Reader::QueryLength(source);
    uint64_t totalFrames = length.Succeeded() ? length.frames : 0;
    const int channels = static_cast<int>(format.channels);
    const int fftSize = FftSize(sampleRate);
    const int half = fftSize / 2;
    if (totalFrames == 0) {
        // Vorbis files opened through miniaudio's fallback VFS (the pulling stb_vorbis
        // path only accepts an ANSI path) report no length and decode in push mode.
        // Count the frames once, then rewind for the column pass instead of dropping
        // the color analysis for the whole file.
        std::vector<float> scratch(static_cast<size_t>(fftSize) * channels);
        for (;;) {
            if (canceled.load(std::memory_order_relaxed)) return {};
            const auto got = Reader::ReadPcmFrames(source, scratch.data(), fftSize).framesRead;
            if (got == 0) break;
            totalFrames += got;
        }
        if (totalFrames == 0) return {};
        if (!Reader::SeekPcmFrame(source, 0).Succeeded()) return {};
    }

    const int columns = std::min(AnalysisColumns(totalFrames, sampleRate), 4200 / channels);
    Timeline output{channels, std::vector<uint8_t>(static_cast<size_t>(columns) * channels)};
    std::vector<float> interleaved(static_cast<size_t>(fftSize) * channels);
    std::vector<float> window(fftSize);
    std::vector<std::complex<float>> spectrum(fftSize);
    std::vector<float> energyFloor(channels, 0.0f);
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

        AnalyzeColumn(interleaved, channels, fftSize, sampleRate, padding, retained, window, spectrum, energyFloor, output, column, canceled);
        if (canceled.load(std::memory_order_relaxed)) return {};
    }
    return output;
}

const Timeline* AnalysisCache::Update(const std::string& path, uint64_t loadGeneration, bool mono, int channelSolo)
{
    const bool changed = path_ != path || loadGeneration_ != loadGeneration ||
                         mono_ != mono || channelSolo_ != channelSolo;
    if (changed) {
        cancel_.store(true, std::memory_order_relaxed);
        timeline_ = {};
        attempted_ = false;
        path_ = path;
        loadGeneration_ = loadGeneration;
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
    if (!attempted_ && !future_.valid() && !path_.empty()) {
        attempted_ = true;
        cancel_.store(false, std::memory_order_relaxed);
        DIAG_ACTION_FMT("WaveformSpectralColor", "Request generation=%llu",
            static_cast<unsigned long long>(loadGeneration_));
        try {
            future_ = std::async(std::launch::async,
                [path = path_, mono, channelSolo, cancel = &cancel_] {
                    return AnalyzeFile(path, mono, channelSolo, *cancel);
                });
        } catch (...) {
            timeline_ = {};
        }
    }
    return timeline_.codes.empty() ? nullptr : &timeline_;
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
