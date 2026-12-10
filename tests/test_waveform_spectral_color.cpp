#include "WaveformSpectralColor.h"
#include "SpectrumFft.h"

#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <vector>

using namespace WaveformSpectralColor;

static int failures = 0;

static void Check(bool condition, const char* message)
{
    if (!condition) {
        std::fprintf(stderr, "%s\n", message);
        ++failures;
    }
}

static uint8_t AnalyzeTone(float frequency, float amplitude, uint32_t sampleRate)
{
    const int size = FftSize(sampleRate);
    std::vector<std::complex<float>> spectrum(size);
    for (int sample = 0; sample < size; ++sample) {
        spectrum[sample] = amplitude * std::sin(6.283185307f * frequency * sample / sampleRate)
            * HannWindow(sample, size);
    }
    ForwardSpectrumFft(spectrum);
    return DominantFrequencyCode(spectrum, sampleRate);
}

static FrequencyEstimate AnalyzeBroadband(float magnitude, uint32_t sampleRate)
{
    const int size = FftSize(sampleRate);
    std::vector<std::complex<float>> spectrum(size);
    for (int bin = 1; bin < size / 2; ++bin) spectrum[bin] = {magnitude, 0.0f};
    return EstimateFrequency(spectrum, sampleRate);
}

int main()
{
    Check(!CanPresentMainWaveform(false, false, false), "no geometry means no waveform");
    Check(CanPresentMainWaveform(true, false, true), "prewarming never delays the original mode");
    Check(!CanPresentMainWaveform(true, true, true),
          "a color request with no ready analysis must not flash original peaks");
    Check(CanPresentMainWaveform(true, true, false),
          "a completed or unsupported analysis does not keep the waveform hidden");

    Check(NormalizePalette({99, 0, 17}) == PaletteRange{95, 100, 16}, "clamp invalid stored palette");
    Check(NormalizePalette({-5, -1, 1}) == PaletteRange{0, 5, 0}, "retain a draggable minimum range");
    const PaletteRange middle{25, 47, 3};
    Check(MovePalette(middle, DragPart::Start, 99) == PaletteRange{42, 47, 3}, "start cannot cross end");
    Check(MovePalette(middle, DragPart::End, -99) == PaletteRange{25, 30, 3}, "end cannot cross start");
    Check(MovePalette(middle, DragPart::Selection, 100) == PaletteRange{78, 100, 3}, "move keeps range width");
    Check(MovePalette(middle, DragPart::Selection, -100) == PaletteRange{0, 22, 3}, "move clamps at the other edge");
    Check(PaletteSamplePosition({20, 50, 3}, 0.12f) == 20.0f &&
          PaletteSamplePosition({20, 50, 3}, 0.50f) == 35.0f &&
          PaletteSamplePosition({20, 50, 3}, 0.99f) == 50.0f,
          "the color strip and waveform use the same discrete samples");
    Check(PaletteSamplePosition({20, 50, 0}, 0.25f) == 27.5f,
          "the smooth strip keeps in-between colors");

    const auto warm = PaletteDataColor(70, false);
    const auto cold = PaletteDataColor(10, false);
    Check((warm & 255u) > ((warm >> 16) & 255u), "upper palette range is warm");
    Check((cold & 255u) < ((cold >> 16) & 255u), "lower palette range is cold");
    const auto darkTheme = BuildPaletteTable({0, 100, 0}, 0x332211, false);
    Check(darkTheme[0] == 0x332211, "unvoiced frame uses original color");
    Check(darkTheme[4] == PaletteDataColor(100, false), "lower frequencies start at warm end");
    Check(darkTheme[kPaletteCodeCount - 1] == PaletteDataColor(0, false), "higher frequencies end at cold end");
    const auto twoTone = BuildPaletteTable({25, 75, 2}, 0x332211, false);
    Check(twoTone[4] == twoTone[9] && twoTone[4] != twoTone[kPaletteCodeCount - 1],
          "two steps produce distinct discrete colors");
    Check(darkTheme[4] != darkTheme[9], "smooth mode uses interpolated colors");
    Check(BuildPaletteTable({0, 100, 0}, 0x332211, true)[4] != darkTheme[4],
          "data colors adapt to the light waveform surface");

    Check(AnalysisColumns(24, 48000) == 1, "short transients get one analysis frame");
    Check(AnalysisColumns(48000, 48000) > 20 &&
          AnalysisColumns(48000ull * 60 * 60, 48000) <= kMaxAnalysisColumns,
          "analysis resolution increases but work stays bounded");
    const auto low = AnalyzeTone(110.0f, 0.5f, 48000);
    const auto high = AnalyzeTone(2200.0f, 0.5f, 48000);
    Check(low > 0 && high >= low + 20, "measures actual frequency, not waveform amplitude");
    Check(AnalyzeTone(2200.0f, 0.0f, 48000) == 0, "silent frames have no color");
    Check(AnalyzeTone(2200.0f, 0.0001f, 48000) == 0, "very quiet frames retain original color");
    const auto lowerRate = AnalyzeTone(2200.0f, 0.5f, 44100);
    Check(std::abs(int(lowerRate) - int(high)) <= 5, "frequency mapping is independent of sample rate");

    // A broadband transient (punch) has no single dominant frequency, so the tonal estimate
    // reports no code; the punch overlay reuses the strongest band at full confidence.
    const auto broadband = AnalyzeBroadband(2.0f, 48000);
    Check(broadband.code == 0, "flat broadband noise has no dominant frequency code");
    Check(broadband.audible && broadband.totalEnergy > 0.0f, "broadband noise is audible and loud");
    Check(PunchCode(broadband.strongestBand) ==
          static_cast<uint8_t>(broadband.strongestBand * kConfidenceLevels + (kConfidenceLevels - 1)),
          "punch code reuses the strongest band at full confidence");
    Check(PunchCode(0) == 4 && PunchCode(kFrequencyBands - 1) == kPaletteCodeCount - 1,
          "punch codes stay inside the existing palette");
    Check(EstimateFrequency(std::vector<std::complex<float>>(8), 48000).code == 0,
          "an empty spectrum has no estimate");

    const Timeline timeline{2, {low, high, 0, high, high, low}};
    Check(timeline.CodeAt(0.0, 0, 2, false) == low &&
          timeline.CodeAt(0.0, 1, 2, false) == high, "channel lanes are not mixed");
    Check(timeline.CodeAt(0.0, 0, 2, true) == high &&
          timeline.CodeAt(1.0, 1, 2, true) == high, "reverse playback reverses only color time");
    Check(timeline.CodeAt(0.5, 0, 1, false) == 0 &&
          timeline.CodeAt(0.0, 2, 2, false) == 0, "mismatching or stale lanes do not contribute color");

    return failures == 0 ? 0 : 1;
}
