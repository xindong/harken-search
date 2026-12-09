// Regression coverage for main-waveform spectral coloring:
// - OGG reached through a non-ANSI (UTF-8) path decodes in stb_vorbis push mode, which cannot
//   report a length. The analysis must still count frames and color the waveform.
// - ASCII OGG, WAV and mono requests keep their existing colors.
// - Silent material keeps the original waveform color (all codes zero).

#include "WaveformSpectralAnalysis.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace WaveformSpectralColor;

namespace {

int g_failures = 0;

void Check(bool condition, const char* message) {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    ++g_failures;
}

size_t NonZeroCodes(const Timeline& timeline) {
    return static_cast<size_t>(std::count_if(
        timeline.codes.begin(), timeline.codes.end(), [](uint8_t code) { return code != 0; }));
}

fs::path FixturePath() {
    return fs::path(__FILE__).parent_path() / "fixtures" / "synthetic-vorbis.ogg";
}

bool CopyFixture(const fs::path& destination) {
    std::error_code ec;
    fs::create_directories(destination.parent_path(), ec);
    fs::copy_file(FixturePath(), destination, fs::copy_options::overwrite_existing, ec);
    return !ec && fs::is_regular_file(destination);
}

void WritePcmWav(const fs::path& path, uint32_t sampleRate, uint16_t channels,
                 const std::vector<int16_t>& samples) {
    constexpr uint16_t bitsPerSample = 16;
    const uint32_t dataBytes = static_cast<uint32_t>(samples.size() * sizeof(int16_t));
    const uint32_t riffSize = 36 + dataBytes;
    const uint32_t fmtSize = 16;
    const uint16_t audioFormat = 1;
    const uint32_t byteRate = sampleRate * channels * bitsPerSample / 8;
    const uint16_t blockAlign = static_cast<uint16_t>(channels * bitsPerSample / 8);
    std::ofstream out(path, std::ios::binary);
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riffSize), 4);
    out.write("WAVE", 4);
    out.write("fmt ", 4);
    out.write(reinterpret_cast<const char*>(&fmtSize), 4);
    out.write(reinterpret_cast<const char*>(&audioFormat), 2);
    out.write(reinterpret_cast<const char*>(&channels), 2);
    out.write(reinterpret_cast<const char*>(&sampleRate), 4);
    out.write(reinterpret_cast<const char*>(&byteRate), 4);
    out.write(reinterpret_cast<const char*>(&blockAlign), 2);
    out.write(reinterpret_cast<const char*>(&bitsPerSample), 2);
    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&dataBytes), 4);
    if (!samples.empty()) out.write(reinterpret_cast<const char*>(samples.data()), dataBytes);
}

std::vector<int16_t> Tone(uint32_t sampleRate, uint16_t channels, double seconds,
                          double frequency, double amplitude) {
    const size_t frames = static_cast<size_t>(seconds * sampleRate);
    std::vector<int16_t> samples(frames * channels);
    constexpr double twoPi = 6.28318530717958647692;
    for (size_t frame = 0; frame < frames; ++frame) {
        const auto value = static_cast<int16_t>(
            std::sin(twoPi * frequency * static_cast<double>(frame) / sampleRate) * amplitude * 32767.0);
        for (uint16_t channel = 0; channel < channels; ++channel)
            samples[frame * channels + channel] = value;
    }
    return samples;
}

Timeline Analyze(const fs::path& path, bool mono = false, int channelSolo = 0) {
    std::atomic_bool canceled{false};
    return AnalyzeFile(path.u8string(), mono, channelSolo, canceled);
}

void TestOggWithNonAnsiPathKeepsColor(const fs::path& root) {
    // The shipped library uses Chinese file names; stb_vorbis only opens their ANSI form, so
    // miniaudio falls back to the push-mode VFS decoder with an unknown length.
    const fs::path path = root / fs::u8path(u8"\u8d85\u5927\u95ea\u7535.ogg");
    Check(CopyFixture(path), "non-ANSI OGG fixture is copied");
    const Timeline timeline = Analyze(path);
    Check(timeline.channels == 1, "non-ANSI OGG keeps its channel layout");
    Check(!timeline.codes.empty(), "non-ANSI OGG reports analyzed columns");
    Check(!timeline.codes.empty() && NonZeroCodes(timeline) > 0,
          "non-ANSI OGG keeps its frequency color instead of the plain waveform");
}

void TestOggWithAsciiPathStillColored(const fs::path& root) {
    const fs::path path = root / "tone.ogg";
    Check(CopyFixture(path), "ASCII OGG fixture is copied");
    const Timeline timeline = Analyze(path);
    Check(!timeline.codes.empty(), "ASCII OGG reports analyzed columns");
    Check(!timeline.codes.empty() && NonZeroCodes(timeline) > 0, "ASCII OGG keeps its frequency color");
}

void TestWavRegression(const fs::path& root) {
    const fs::path path = root / fs::u8path(u8"\u6d4b\u8bd5\u97f3.wav");
    WritePcmWav(path, 48000, 2, Tone(48000, 2, 1.0, 440.0, 0.5));
    const Timeline stereo = Analyze(path);
    Check(stereo.channels == 2, "WAV keeps its stereo layout");
    Check(!stereo.codes.empty() && NonZeroCodes(stereo) > 0, "WAV keeps its frequency color");

    const Timeline mono = Analyze(path, true);
    Check(mono.channels == 1, "mono request folds WAV to one lane");
    Check(!mono.codes.empty() && NonZeroCodes(mono) > 0, "mono WAV keeps its frequency color");

    const Timeline solo = Analyze(path, false, 2);
    Check(solo.channels == 1, "right-channel solo keeps one lane");
    Check(!solo.codes.empty() && NonZeroCodes(solo) > 0, "soloed WAV keeps its frequency color");
}

void TestSilenceKeepsPlainColor(const fs::path& root) {
    const fs::path path = root / "silence.wav";
    WritePcmWav(path, 48000, 1, std::vector<int16_t>(48000, 0));
    const Timeline timeline = Analyze(path);
    Check(!timeline.codes.empty(), "silent WAV still analyzes its frames");
    Check(NonZeroCodes(timeline) == 0, "silent frames keep the original waveform color");
}

void TestMissingFileYieldsNoTimeline(const fs::path& root) {
    const Timeline timeline = Analyze(root / "missing.ogg");
    Check(timeline.codes.empty(), "missing files produce no color timeline");
}

} // namespace

int main() {
    if (!fs::is_regular_file(FixturePath())) {
        std::cerr << "FAIL: synthetic Vorbis fixture is missing: " << FixturePath().u8string() << '\n';
        return 1;
    }
    const fs::path root = fs::temp_directory_path() /
        fs::u8path(u8"harken-spectral-ogg-") / fs::u8path(u8"\u97f3\u9891\u7d20\u6750");
    std::error_code ec;
    fs::create_directories(root, ec);

    TestOggWithNonAnsiPathKeepsColor(root);
    TestOggWithAsciiPathStillColored(root);
    TestWavRegression(root);
    TestSilenceKeepsPlainColor(root);
    TestMissingFileYieldsNoTimeline(root);

    fs::remove_all(root.parent_path(), ec);
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "PASS: waveform spectral OGG coverage\n";
    return 0;
}
