#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <vector>

namespace WaveformSpectralColor {

constexpr int kMinimumRange = 5;
constexpr int kMaxPaletteSteps = 16;
constexpr int kFrequencyBands = 25;
constexpr int kConfidenceLevels = 5;
constexpr int kPaletteCodeCount = kFrequencyBands * kConfidenceLevels;
constexpr int kMaxAnalysisColumns = 1400;

inline bool CanPresentMainWaveform(bool geometryReady, bool colorEnabled, bool analysisPending) noexcept
{
    return geometryReady && (!colorEnabled || !analysisPending);
}

struct PaletteRange {
    int start = 0;
    int end = 100;
    int steps = 0;

    bool operator==(const PaletteRange& other) const noexcept
    {
        return start == other.start && end == other.end && steps == other.steps;
    }
};

enum class DragPart { Start, End, Selection };

inline PaletteRange NormalizePalette(PaletteRange range) noexcept
{
    range.start = std::clamp(range.start, 0, 100 - kMinimumRange);
    range.end = std::clamp(range.end, range.start + kMinimumRange, 100);
    range.steps = range.steps < 2 ? 0 : std::min(range.steps, kMaxPaletteSteps);
    return range;
}

inline PaletteRange MovePalette(PaletteRange from, DragPart part, int delta) noexcept
{
    from = NormalizePalette(from);
    delta = std::clamp(delta, -100, 100);
    if (part == DragPart::Start) {
        from.start = std::clamp(from.start + delta, 0, from.end - kMinimumRange);
    } else if (part == DragPart::End) {
        from.end = std::clamp(from.end + delta, from.start + kMinimumRange, 100);
    } else {
        delta = std::clamp(delta, -from.start, 100 - from.end);
        from.start += delta;
        from.end += delta;
    }
    return from;
}

inline uint32_t MixRgb(uint32_t from, uint32_t to, float factor) noexcept
{
    uint32_t color = 0;
    for (int shift = 0; shift <= 16; shift += 8) {
        const float first = static_cast<float>((from >> shift) & 255u);
        const float second = static_cast<float>((to >> shift) & 255u);
        color |= static_cast<uint32_t>(first + (second - first) * factor + 0.5f) << shift;
    }
    return color;
}

inline uint32_t PaletteDataColor(float percent, bool lightSurface) noexcept
{
    constexpr std::array<uint32_t, 6> stops{
        0xE89285, 0xCDB34B, 0x87C265, 0x54C8D2, 0x4DA3E8, 0x5065EC
    };
    const float position = std::clamp(percent, 0.0f, 100.0f) * (stops.size() - 1) / 100.0f;
    const int index = std::min(static_cast<int>(position), static_cast<int>(stops.size()) - 2);
    const uint32_t color = MixRgb(stops[index], stops[index + 1], position - index);
    return lightSurface ? MixRgb(color, 0, 0.31f) : color;
}

using PaletteTable = std::array<uint32_t, kPaletteCodeCount>;

inline float PaletteSamplePosition(PaletteRange range, float amount) noexcept
{
    amount = std::clamp(amount, 0.0f, 1.0f);
    if (range.steps > 1) {
        const int index = std::min(range.steps - 1, static_cast<int>(amount * range.steps));
        amount = static_cast<float>(index) / (range.steps - 1);
    }
    return range.start + (range.end - range.start) * amount;
}

inline PaletteTable BuildPaletteTable(PaletteRange range, uint32_t base, bool lightSurface) noexcept
{
    range = NormalizePalette(range);
    PaletteTable table{};
    for (int band = 0; band < kFrequencyBands; ++band) {
        const float sample = 1.0f - static_cast<float>(band) / (kFrequencyBands - 1);
        const uint32_t color = PaletteDataColor(PaletteSamplePosition(range, sample), lightSurface);
        for (int confidence = 0; confidence < kConfidenceLevels; ++confidence) {
            table[band * kConfidenceLevels + confidence]
                = MixRgb(base, color, static_cast<float>(confidence) / (kConfidenceLevels - 1));
        }
    }
    return table;
}

inline int FftSize(uint32_t sampleRate) noexcept
{
    int size = 512;
    while (size < 8192 && static_cast<double>(size) < sampleRate * 0.04) size *= 2;
    return size;
}

inline int AnalysisColumns(uint64_t frames, uint32_t sampleRate) noexcept
{
    if (frames == 0 || sampleRate == 0) return 0;
    const uint32_t hop = std::max(1u, sampleRate / 90u);
    return static_cast<int>(std::min<uint64_t>(1 + (frames - 1) / hop, kMaxAnalysisColumns));
}

// Onset detection tuning. A broadband transient (kick/snare punch) has no single dominant
// frequency, so the tonal estimate above returns code 0. When the column's total energy spikes
// well above the recent per-channel energy floor, it is treated as a punch and re-marked with the
// strongest band at full confidence (still one of the existing palette colors, no new color).
constexpr float kOnsetEnergyGain = 3.0f;
constexpr float kOnsetFloorSmoothing = 0.8f;

struct FrequencyEstimate {
    uint8_t code = 0;
    float totalEnergy = 0.0f;
    int strongestBand = 0;
    bool audible = false;
};

// Maximum-confidence code for the given band; shared by tonal frames and punch frames so the
// overlay reuses the existing palette instead of introducing a separate color.
inline uint8_t PunchCode(int band) noexcept
{
    return static_cast<uint8_t>(std::clamp(band, 0, kFrequencyBands - 1) * kConfidenceLevels +
                                (kConfidenceLevels - 1));
}

inline FrequencyEstimate EstimateFrequency(const std::vector<std::complex<float>>& spectrum, uint32_t sampleRate) noexcept
{
    FrequencyEstimate result{};
    if (spectrum.size() < 8 || sampleRate == 0) return result;
    const int half = static_cast<int>(spectrum.size() / 2);
    const float bucketHz = static_cast<float>(sampleRate) / spectrum.size();
    const int low = std::max(2, static_cast<int>(std::ceil(55.0f / bucketHz)));
    const int high = std::min(half - 2, static_cast<int>(10500.0f / bucketHz));
    if (low > high) return result;

    float total = 0.0f;
    float strongestEnergy = 0.0f;
    int strongest = low;
    for (int bin = 1; bin < half; ++bin) {
        const float energy = std::norm(spectrum[bin]);
        total += energy;
        if (bin >= low && bin <= high && energy > strongestEnergy) {
            strongestEnergy = energy;
            strongest = bin;
        }
    }
    const float peak = std::sqrt(strongestEnergy);
    if (!std::isfinite(total) || total <= 0.0f || peak <= spectrum.size() * 0.000625f) return result;
    result.totalEnergy = total;
    result.audible = true;
    const float previous = std::norm(spectrum[strongest - 1]);
    const float next = std::norm(spectrum[strongest + 1]);
    const float concentration = (previous + strongestEnergy + next) / total;
    const int confidence = static_cast<int>(std::lround(
        (kConfidenceLevels - 1) * std::clamp((concentration - 0.27f) / 0.34f, 0.0f, 1.0f)));

    const float left = std::sqrt(previous);
    const float right = std::sqrt(next);
    const float curvature = left - 2.0f * peak + right;
    const float offset = curvature < 0.0f ? std::clamp(0.5f * (left - right) / curvature, -0.5f, 0.5f) : 0.0f;
    const float hz = (strongest + offset) * bucketHz;
    const int band = std::clamp(static_cast<int>(std::lround(
        (kFrequencyBands - 1) * std::log2(hz / 70.0f) / std::log2(6800.0f / 70.0f))), 0, kFrequencyBands - 1);
    result.strongestBand = band;
    if (confidence != 0) result.code = static_cast<uint8_t>(band * kConfidenceLevels + confidence);
    return result;
}

inline uint8_t DominantFrequencyCode(const std::vector<std::complex<float>>& spectrum, uint32_t sampleRate) noexcept
{
    return EstimateFrequency(spectrum, sampleRate).code;
}

struct Timeline {
    int channels = 0;
    std::vector<uint8_t> codes;

    uint8_t CodeAt(double normalized, int channel, int drawChannels, bool reversed) const noexcept
    {
        if (channels < 1 || channels != drawChannels || channel < 0 || channel >= channels ||
            codes.size() < static_cast<size_t>(channels) || !std::isfinite(normalized)) return 0;
        const size_t columns = codes.size() / channels;
        const double index = std::clamp(normalized, 0.0, 1.0) * columns;
        const size_t column = std::min(static_cast<size_t>(index), columns - 1);
        return codes[(reversed ? columns - 1 - column : column) * channels + channel];
    }
};

struct Paint {
    const Timeline* timeline = nullptr;
    const PaletteTable* colors = nullptr;
    bool pending = false;
};

}
