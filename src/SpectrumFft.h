#pragma once

#include <cmath>
#include <complex>
#include <utility>
#include <vector>

inline float HannWindow(int sample, int size)
{
    return size > 1 ? 0.5f - 0.5f * std::cos(6.28318530718f * sample / (size - 1)) : 1.0f;
}

inline void ForwardSpectrumFft(std::vector<std::complex<float>>& spectrum)
{
    const auto size = spectrum.size();
    if (size <= 1 || (size & (size - 1)) != 0) return;

    for (size_t index = 1, reversed = 0; index < size; ++index) {
        size_t bit = size >> 1;
        for (; reversed & bit; bit >>= 1) reversed ^= bit;
        reversed ^= bit;
        if (index < reversed) std::swap(spectrum[index], spectrum[reversed]);
    }

    for (size_t block = 2; block <= size; block <<= 1) {
        const float angle = -6.28318530718f / static_cast<float>(block);
        const std::complex<float> stride(std::cos(angle), std::sin(angle));
        const size_t half = block / 2;
        for (size_t offset = 0; offset < size; offset += block) {
            std::complex<float> weight(1.0f, 0.0f);
            for (size_t index = 0; index < half; ++index) {
                const auto front = spectrum[offset + index];
                const auto back = weight * spectrum[offset + index + half];
                spectrum[offset + index] = front + back;
                spectrum[offset + index + half] = front - back;
                weight *= stride;
            }
        }
    }
}
