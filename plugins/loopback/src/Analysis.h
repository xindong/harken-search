#pragma once

#include "History.h"

#include <harken_plugin.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

namespace harken::loopback {

constexpr int kAnalysisTileColumns = 128;

inline Range IntersectFrames(Range first, Range second) {
    return {std::max(first.begin, second.begin), std::min(first.end, second.end)};
}

inline Range ZoomLoopbackRange(Range view, Frame extent, Frame minimum, double anchor, float wheel) {
    if (!extent || !view.Size() || !wheel) return view;
    anchor = std::clamp(anchor, 0.0, 1.0);
    const double scale = std::pow(1.15, -static_cast<double>(wheel));
    const auto length = static_cast<Frame>(std::clamp(view.Size() * scale,
        static_cast<double>(std::min(extent, std::max<Frame>(1, minimum))), static_cast<double>(extent)));
    const auto begin = static_cast<Frame>(std::clamp(
        static_cast<double>(view.begin) + (static_cast<double>(view.Size()) - length) * anchor,
        0.0, static_cast<double>(extent - length)));
    return {begin, begin + length};
}

inline Frame LoopbackAnalysisStep(Frame frames, float width) {
    const auto desired = static_cast<Frame>(std::max(1.0, static_cast<double>(frames) / std::max(1.0f, width)));
    Frame step = 1;
    while (step < desired && step < (Frame{1} << 40)) step *= 2;
    return step;
}

struct AnalysisTile {
    Frame start = 0;
    Frame step = 1;
    Range rendered;
    int height = 0;
    std::vector<uint8_t> pixels;
    std::vector<Column> peaks;
};

inline AnalysisTile RenderLoopbackTile(const HkSpectrogram& spectrogram, const Clip& clip, Frame first, Frame step,
                                       Range rendered, bool spectrum, bool detail) {
    AnalysisTile tile;
    tile.start = first;
    tile.step = step;
    tile.rendered = IntersectFrames(rendered, clip.Bounds());
    if (!tile.rendered.Size()) return tile;

    constexpr Frame maxCachedFrames = 1 << 19;
    const auto bounds = clip.Bounds();
    std::vector<float> stereo, mono;
    const auto duration = static_cast<float>(static_cast<double>(step * kAnalysisTileColumns) / clip.Rate());
    HkSpectrogramShape shape{sizeof(HkSpectrogramShape)};
    const std::unique_ptr<void, void (*)(void*)> renderer(
        spectrum ? spectrogram.create(clip.Rate(), duration, &shape) : nullptr, spectrogram.destroy);
    if (spectrum) {
        if (!renderer) { tile.rendered = {}; return tile; }
        tile.height = static_cast<int>(shape.height);
        tile.pixels.resize(static_cast<size_t>(kAnalysisTileColumns) * tile.height * 4);
    }
    const auto read = [&](Range range) {
        stereo.resize(static_cast<size_t>(range.Size()) * 2);
        return clip.Read(range.begin, range.Size(), stereo.data());
    };
    const auto mix = [&] {
        mono.resize(stereo.size() / 2);
        for (size_t index = 0; index < mono.size(); ++index)
            mono[index] = (stereo[index * 2] + stereo[index * 2 + 1]) * 0.5f;
    };
    const bool cached = bounds.Size() <= maxCachedFrames;
    if (cached) {
        if (!read(bounds)) { tile.rendered = {}; return tile; }
        if (spectrum) mix();
    }
    for (int column = 0; column < kAnalysisTileColumns; ++column) {
        const auto begin = first + step * column;
        const auto range = IntersectFrames({begin, begin + step}, tile.rendered);
        if (!range.Size()) continue;
        const auto center = range.begin + range.Size() / 2;
        if (renderer) {
            Frame sampleStart = bounds.begin;
            if (!cached) {
                const Frame half = shape.window / 2;
                const auto window = IntersectFrames({center > half ? center - half : 0, center + half + 1}, bounds);
                if (!read(window)) { tile.rendered = {}; return tile; }
                mix();
                sampleStart = window.begin;
            }
            spectrogram.column(renderer.get(), mono.data(), mono.size(), static_cast<int64_t>(center - sampleStart),
                tile.pixels.data() + column * 4, kAnalysisTileColumns * 4);
        }
        if (detail) {
            if (!cached && !read(range)) { tile.rendered = {}; return tile; }
            const float* beginSamples = stereo.data() + (cached ? 2 * (range.begin - bounds.begin) : 0);
            const auto peaks = std::minmax_element(beginSamples, beginSamples + range.Size() * 2);
            tile.peaks.push_back({range, std::min(0.0f, *peaks.first), std::max(0.0f, *peaks.second)});
        }
    }
    return tile;
}

}
