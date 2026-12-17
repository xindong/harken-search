#pragma once

#include "SpectrogramMath.h"
#include "SpectrumFft.h"

#include <complex>
#include <utility>
#include <vector>

class SpectrogramColumnRenderer {
public:
    SpectrogramColumnRenderer(int fftSize, unsigned sampleRate, float durationSeconds, int height)
        : plan_(BuildSpectrogramMultiresFftBank(fftSize, durationSeconds)) {
        for (const int size : {plan_.lowFftSize, plan_.midFftSize, plan_.highFftSize}) {
            if (!banks_.empty() && banks_.back().size == size) continue;
            Bank bank;
            bank.size = size;
            bank.frequencyPerBin = static_cast<float>(sampleRate) / size;
            bank.window.resize(size);
            bank.data.resize(size);
            float sum = 0.0f;
            constexpr float pi = 3.14159265358979f;
            for (int index = 0; index < size; ++index) {
                const float fraction = static_cast<float>(index) / (size - 1);
                bank.window[index] = 0.35875f
                    - 0.48829f * std::cos(2.0f * pi * fraction)
                    + 0.14128f * std::cos(4.0f * pi * fraction)
                    - 0.01168f * std::cos(6.0f * pi * fraction);
                sum += bank.window[index];
            }
            bank.scale = ComputeSpectrogramWindowMagnitudeScale(sum, bank.size);
            banks_.push_back(std::move(bank));
        }
        rows_.reserve(height);
        for (int row = height - 1; row >= 0; --row) {
            const auto frequency = SpectrogramReadableNormToFrequencyHz(
                static_cast<float>(row) / std::max(1, height - 1), static_cast<float>(sampleRate));
            const auto blend = SelectSpectrogramFftBlendForFrequency(plan_, frequency);
            rows_.push_back({MakeTap(blend.primaryFftSize, frequency),
                             MakeTap(blend.secondaryFftSize, frequency), blend.secondaryWeight});
        }
    }

    const SpectrogramMultiresFftBank& Plan() const { return plan_; }

    void Render(const float* samples, size_t count, int64_t center, uint8_t* column, size_t stride) {
        for (auto& bank : banks_) {
            const auto start = center - bank.size / 2;
            for (int index = 0; index < bank.size; ++index) {
                const auto source = start + index;
                const float sample = source >= 0 && static_cast<uint64_t>(source) < count ? samples[source] : 0.0f;
                bank.data[index] = {sample * bank.window[index], 0.0f};
            }
            ForwardSpectrumFft(bank.data);
        }
        for (size_t index = 0; index < rows_.size(); ++index) {
            const auto& row = rows_[index];
            auto* pixel = column + index * stride;
            float magnitude = Magnitude(row.primary);
            if (row.weight > 0.0f && row.primary.bank != row.secondary.bank)
                magnitude = magnitude * (1.0f - row.weight) + Magnitude(row.secondary) * row.weight;
            const auto rgb = MapReadableSpectrogramHeatRgb(NormalizeSpectrogramMagnitudeForReadability(magnitude));
            pixel[0] = rgb.r;
            pixel[1] = rgb.g;
            pixel[2] = rgb.b;
            pixel[3] = 255;
        }
    }

private:
    struct Bank {
        int size = 0;
        float frequencyPerBin = 0.0f;
        float scale = 0.0f;
        std::vector<float> window;
        std::vector<std::complex<float>> data;
    };
    struct Tap { size_t bank; int bin; int next; float fraction; };
    struct Row { Tap primary; Tap secondary; float weight; };

    Tap MakeTap(int size, float frequency) const {
        size_t bank = 0;
        while (bank + 1 < banks_.size() && banks_[bank].size != size) ++bank;
        const auto& runtime = banks_[bank];
        const float bin = frequency / runtime.frequencyPerBin;
        const int first = static_cast<int>(bin);
        return {bank, std::clamp(first, 1, size / 2 - 1), std::clamp(first + 1, 1, size / 2 - 1), bin - first};
    }

    float Magnitude(const Tap& tap) const {
        const auto& bank = banks_[tap.bank];
        return (std::abs(bank.data[tap.bin]) * (1.0f - tap.fraction) +
                std::abs(bank.data[tap.next]) * tap.fraction) * bank.scale;
    }

    SpectrogramMultiresFftBank plan_;
    std::vector<Bank> banks_;
    std::vector<Row> rows_;
};
