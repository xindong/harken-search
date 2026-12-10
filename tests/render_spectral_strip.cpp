// Local evidence tool: renders the main-waveform spectral color timeline for a WAV as a
// horizontal strip (one pixel column per analysis column), in both light and dark surfaces.
// Non-zero codes use the real palette table; code 0 (no dominant frequency / no punch) uses the
// neutral base color. Used to show "before" (punch columns uncolored) versus "after"
// (punch columns colored) without launching the GUI.
//
// Usage: render_spectral_strip <input.wav> <output-prefix>
//   Writes <output-prefix>-light.ppm and <output-prefix>-dark.ppm.

#include "WaveformSpectralAnalysis.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace {
using namespace WaveformSpectralColor;

bool WritePpm(const std::string& path, int width, int height, const std::vector<uint8_t>& rgb) {
    std::ofstream out(path, std::ios::binary);
    if (!out) {
        std::fprintf(stderr, "cannot open %s\n", path.c_str());
        return false;
    }
    out << "P6\n" << width << ' ' << height << "\n255\n";
    out.write(reinterpret_cast<const char*>(rgb.data()), static_cast<std::streamsize>(rgb.size()));
    if (!out) {
        std::fprintf(stderr, "write failed %s\n", path.c_str());
        return false;
    }
    return true;
}

bool Render(const std::string& wavPath, const std::string& prefix, bool lightSurface) {
    std::atomic_bool canceled{false};
    const Timeline timeline = AnalyzeFile(wavPath, false, 0, canceled);
    if (timeline.codes.empty() || timeline.channels < 1) {
        std::fprintf(stderr, "no timeline for %s\n", wavPath.c_str());
        return false;
    }
    const size_t columns = timeline.codes.size() / static_cast<size_t>(timeline.channels);
    const uint32_t base = lightSurface ? 0x303030u : 0xC8C8C8u;
    const PaletteTable table = BuildPaletteTable({0, 100, 0}, base, lightSurface);

    const int scaleX = 2;
    const int height = 64;
    const int width = static_cast<int>(columns) * scaleX;
    std::vector<uint8_t> rgb(static_cast<size_t>(width) * height * 3);

    for (int x = 0; x < width; ++x) {
        const size_t column = static_cast<size_t>(x / scaleX);
        // Fold multi-channel codes to the first colored lane for a compact strip.
        uint8_t code = 0;
        for (int channel = 0; channel < timeline.channels; ++channel) {
            if (timeline.codes[column * static_cast<size_t>(timeline.channels) + channel] != 0) {
                code = timeline.codes[column * static_cast<size_t>(timeline.channels) + channel];
                break;
            }
        }
        const uint32_t color = code == 0 ? base : table[code];
        const uint8_t r = static_cast<uint8_t>(color & 255u);
        const uint8_t g = static_cast<uint8_t>((color >> 8) & 255u);
        const uint8_t b = static_cast<uint8_t>((color >> 16) & 255u);
        for (int y = 0; y < height; ++y) {
            uint8_t* px = rgb.data() + (static_cast<size_t>(y) * width + x) * 3;
            px[0] = r;
            px[1] = g;
            px[2] = b;
        }
    }
    const std::string outPath = prefix + (lightSurface ? "-light.ppm" : "-dark.ppm");
    if (!WritePpm(outPath, width, height, rgb)) return false;
    std::printf("wrote %s (%dx%d, %zu columns)\n", outPath.c_str(), width, height, columns);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: render_spectral_strip <input.wav> <output-prefix>\n");
        return 2;
    }
    const std::string wav = argv[1];
    const std::string prefix = argv[2];
    bool ok = Render(wav, prefix, false);
    ok = Render(wav, prefix, true) && ok;
    return ok ? 0 : 1;
}
