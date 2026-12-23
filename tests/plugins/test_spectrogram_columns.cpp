// The shared column renderer has to give exactly the pixels the main spectrogram had before it
// was taken out of main.cpp. The reference below is that earlier code, kept word for word.
#include "SpectrogramColumnRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

namespace {

std::vector<std::uint8_t> Reference(const std::vector<float>& samples, int decodeSR, int fftSize, int texWidth, int texHeight, int timelineFrames) {
    struct SpectrogramBankRuntime {
        int fftSize = 0;
        int numBins = 0;
        float freqPerBin = 0.0f;
        float magnitudeScale = 0.0f;
        std::vector<float> window;
        std::vector<std::complex<float>> fftData;
    };
    auto buildBankRuntime = [&](int bankFftSize) {
        SpectrogramBankRuntime runtime;
        runtime.fftSize = std::clamp(bankFftSize, 512, 16384);
        runtime.numBins = runtime.fftSize / 2;
        runtime.freqPerBin = (float)decodeSR / (float)runtime.fftSize;
        runtime.window.resize((size_t)runtime.fftSize);
        runtime.fftData.resize((size_t)runtime.fftSize);
        const float a0 = 0.35875f, a1 = 0.48829f, a2 = 0.14128f, a3 = 0.01168f;
        const float pi = 3.14159265358979f;
        float windowSum = 0.0f;
        for (int i = 0; i < runtime.fftSize; i++) {
            const float n = (float)i / (float)(runtime.fftSize - 1);
            runtime.window[(size_t)i] = a0 - a1 * cosf(2.0f * pi * n) + a2 * cosf(4.0f * pi * n) - a3 * cosf(6.0f * pi * n);
            windowSum += runtime.window[(size_t)i];
        }
        runtime.magnitudeScale = ComputeSpectrogramWindowMagnitudeScale(windowSum, runtime.fftSize);
        return runtime;
    };
    const float duration = (float)((double)timelineFrames / (double)decodeSR);
    const SpectrogramMultiresFftBank fftBank = BuildSpectrogramMultiresFftBank(fftSize, duration);
    std::vector<SpectrogramBankRuntime> bankRuntimes;
    bankRuntimes.reserve(3);
    auto findBankRuntime = [&](int bankFftSize) -> SpectrogramBankRuntime& {
        for (auto& runtime : bankRuntimes)
            if (runtime.fftSize == bankFftSize) return runtime;
        bankRuntimes.push_back(buildBankRuntime(bankFftSize));
        return bankRuntimes.back();
    };
    findBankRuntime(fftBank.lowFftSize);
    if (fftBank.enabled) {
        findBankRuntime(fftBank.midFftSize);
        findBankRuntime(fftBank.highFftSize);
    }
    auto magnitudeAtFrequency = [&](const SpectrogramBankRuntime& runtime, float freqHz) {
        const float binF = freqHz / runtime.freqPerBin;
        int bin0 = (int)binF;
        int bin1 = bin0 + 1;
        const float frac = binF - (float)bin0;
        bin0 = std::clamp(bin0, 1, runtime.numBins - 1);
        bin1 = std::clamp(bin1, 1, runtime.numBins - 1);
        const float mag0 = std::abs(runtime.fftData[(size_t)bin0]);
        const float mag1 = std::abs(runtime.fftData[(size_t)bin1]);
        return (mag0 * (1.0f - frac) + mag1 * frac) * runtime.magnitudeScale;
    };
    std::vector<std::uint8_t> pixels((size_t)texWidth * texHeight * 4);
    for (int col = 0; col < texWidth; ++col) {
        for (auto& runtime : bankRuntimes) {
            const int samplePos = ComputeSpectrogramWindowStartForColumn(col, texWidth, timelineFrames, runtime.fftSize);
            for (int i = 0; i < runtime.fftSize; i++) {
                const int idx = samplePos + i;
                const float sample = (idx >= 0 && idx < (int)samples.size()) ? samples[(size_t)idx] : 0.0f;
                runtime.fftData[(size_t)i] = std::complex<float>(sample * runtime.window[(size_t)i], 0.0f);
            }
            ForwardSpectrumFft(runtime.fftData);
        }
        for (int row = 0; row < texHeight; row++) {
            float t = (float)row / (texHeight - 1);
            float freqHz = SpectrogramReadableNormToFrequencyHz(t, (float)decodeSR);
            const SpectrogramFftBlend fftBlend = SelectSpectrogramFftBlendForFrequency(fftBank, freqHz);
            float magnitude = magnitudeAtFrequency(findBankRuntime(fftBlend.primaryFftSize), freqHz);
            if (fftBlend.secondaryFftSize != fftBlend.primaryFftSize && fftBlend.secondaryWeight > 0.0f) {
                const float secondaryMagnitude = magnitudeAtFrequency(findBankRuntime(fftBlend.secondaryFftSize), freqHz);
                magnitude = magnitude * (1.0f - fftBlend.secondaryWeight) + secondaryMagnitude * fftBlend.secondaryWeight;
            }
            const SpectrogramRgb color = MapReadableSpectrogramHeatRgb(NormalizeSpectrogramMagnitudeForReadability(magnitude));
            const int pixelIdx = ((texHeight - 1 - row) * texWidth + col) * 4;
            pixels[pixelIdx + 0] = color.r;
            pixels[pixelIdx + 1] = color.g;
            pixels[pixelIdx + 2] = color.b;
            pixels[pixelIdx + 3] = 255;
        }
    }
    return pixels;
}

}

int main() {
    int failures = 0;
    for (const int rate : {22050, 44100, 48000, 96000})
        for (const float seconds : {0.2f, 1.5f, 6.0f, 40.0f}) {
            const int frames = static_cast<int>(rate * seconds);
            std::vector<float> samples(static_cast<size_t>(frames));
            unsigned noise = 1;
            for (int index = 0; index < frames; ++index) {
                noise = noise * 1103515245u + 12345u;
                const float time = static_cast<float>(index) / rate;
                samples[index] = 0.5f * std::sin(6.2831853f * (200.0f + 900.0f * time) * time) + (index % (rate / 4) < 40 ? 0.4f : 0.0f) +
                                 0.02f * (static_cast<float>(noise >> 16 & 0x7FFF) / 16384.0f - 1.0f);
            }
            const int fftSize = ComputeReadableSpectrogramAnalysisFftSize(GetReadableSpectrogramPreset().fftSize, seconds);
            const int width = 96, height = ComputeReadableSpectrogramTextureHeight(fftSize / 2);
            const auto before = Reference(samples, rate, fftSize, width, height, frames);
            std::vector<std::uint8_t> now(before.size());
            SpectrogramColumnRenderer renderer(fftSize, rate, static_cast<float>(static_cast<double>(frames) / rate), height);
            for (int column = 0; column < width; ++column) {
                const auto center = static_cast<std::int64_t>(ComputeSpectrogramWindowStartForColumn(column, width, frames, fftSize)) + fftSize / 2;
                renderer.Render(samples.data(), samples.size(), center, now.data() + column * 4, static_cast<size_t>(width) * 4);
            }
            size_t different = 0;
            int largest = 0;
            for (size_t index = 0; index < now.size(); ++index) {
                different += now[index] != before[index];
                largest = std::max(largest, std::abs(now[index] - before[index]));
            }
            if (different) {
                ++failures;
                std::printf("%d Hz, %.1f s: %zu of %zu bytes differ, by up to %d\n", rate, seconds, different, now.size(), largest);
            }
        }
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
