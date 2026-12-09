// Regression coverage for main-waveform spectral coloring:
// - OGG reached through a non-ANSI (UTF-8) path decodes in stb_vorbis push mode, which cannot
//   report a length. The analysis must still count frames and color the waveform.
// - ASCII OGG, WAV and mono/solo requests keep their existing colors.
// - Silent material keeps the original waveform color (all codes zero).

#include "WaveformSpectralAnalysis.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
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

int BandAt(const Timeline& timeline, double position, int channel, int drawChannels) {
    return timeline.CodeAt(position, channel, drawChannels, false) / kConfidenceLevels;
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

// Stereo material with distinct lanes so a mono fold or a swapped solo lane is detectable.
std::vector<int16_t> StereoDualTone(uint32_t sampleRate, double seconds,
                                    double leftHz, double rightHz, double amplitude) {
    const size_t frames = static_cast<size_t>(seconds * sampleRate);
    std::vector<int16_t> samples(frames * 2);
    constexpr double twoPi = 6.28318530717958647692;
    for (size_t frame = 0; frame < frames; ++frame) {
        const double t = static_cast<double>(frame) / sampleRate;
        samples[frame * 2] = static_cast<int16_t>(std::sin(twoPi * leftHz * t) * amplitude * 32767.0);
        samples[frame * 2 + 1] = static_cast<int16_t>(std::sin(twoPi * rightHz * t) * amplitude * 32767.0);
    }
    return samples;
}

Timeline Analyze(const fs::path& path, bool mono = false, int channelSolo = 0) {
    std::atomic_bool canceled{false};
    return AnalyzeFile(path.u8string(), mono, channelSolo, canceled);
}

void TestOggWithNonAnsiPathKeepsColor(const fs::path& unicodeRoot) {
    // The shipped library uses Chinese file names; stb_vorbis only opens their ANSI form, so
    // miniaudio falls back to the push-mode VFS decoder with an unknown length.
    const fs::path path = unicodeRoot / fs::u8path(u8"\u8d85\u5927\u95ea\u7535.ogg");
    Check(CopyFixture(path), "non-ANSI OGG fixture is copied");
    const Timeline timeline = Analyze(path);
    Check(timeline.channels == 1, "non-ANSI OGG keeps its channel layout");
    Check(!timeline.codes.empty(), "non-ANSI OGG reports analyzed columns");
    Check(!timeline.codes.empty() && NonZeroCodes(timeline) > 0,
          "non-ANSI OGG keeps its frequency color instead of the plain waveform");
}

void TestOggWithAsciiPathStillColored(const fs::path& asciiRoot) {
    const fs::path path = asciiRoot / "tone.ogg";
    Check(CopyFixture(path), "ASCII OGG fixture is copied");
    const Timeline timeline = Analyze(path);
    Check(!timeline.codes.empty(), "ASCII OGG reports analyzed columns");
    Check(!timeline.codes.empty() && NonZeroCodes(timeline) > 0, "ASCII OGG keeps its frequency color");
}

void TestWavRegression(const fs::path& unicodeRoot, const fs::path& asciiRoot) {
    const fs::path asciiPath = asciiRoot / "stereo_tone.wav";
    WritePcmWav(asciiPath, 48000, 2, StereoDualTone(48000, 1.0, 440.0, 880.0, 0.5));
    const Timeline stereo = Analyze(asciiPath);
    Check(stereo.channels == 2, "WAV keeps its stereo layout");
    Check(!stereo.codes.empty() && NonZeroCodes(stereo) > 0, "WAV keeps its frequency color");

    const int leftBand = BandAt(stereo, 0.5, 0, 2);
    const int rightBand = BandAt(stereo, 0.5, 1, 2);
    Check(leftBand > 0 && rightBand > leftBand, "WAV lanes keep their own frequencies");

    const Timeline soloRight = Analyze(asciiPath, false, 2);
    Check(soloRight.channels == 1, "right-channel solo keeps one lane");
    Check(!soloRight.codes.empty() && NonZeroCodes(soloRight) > 0, "soloed WAV keeps its frequency color");
    Check(BandAt(soloRight, 0.5, 0, 1) == rightBand, "right-channel solo analyzes the right lane");

    const Timeline soloLeft = Analyze(asciiPath, false, 1);
    Check(soloLeft.channels == 1, "left-channel solo keeps one lane");
    Check(BandAt(soloLeft, 0.5, 0, 1) == leftBand, "left-channel solo analyzes the left lane");

    const Timeline mono = Analyze(asciiPath, true);
    Check(mono.channels == 1, "mono request folds WAV to one lane");
    Check(!mono.codes.empty() && NonZeroCodes(mono) > 0, "mono WAV keeps its frequency color");

    const fs::path unicodePath = unicodeRoot / fs::u8path(u8"\u6d4b\u8bd5\u97f3.wav");
    WritePcmWav(unicodePath, 48000, 2, StereoDualTone(48000, 1.0, 440.0, 880.0, 0.5));
    const Timeline unicode = Analyze(unicodePath);
    Check(!unicode.codes.empty() && NonZeroCodes(unicode) > 0, "non-ANSI WAV keeps its frequency color");
}

void TestSilenceKeepsPlainColor(const fs::path& asciiRoot) {
    const fs::path path = asciiRoot / "silence.wav";
    WritePcmWav(path, 48000, 1, std::vector<int16_t>(48000, 0));
    const Timeline timeline = Analyze(path);
    Check(!timeline.codes.empty(), "silent WAV still analyzes its frames");
    Check(NonZeroCodes(timeline) == 0, "silent frames keep the original waveform color");
}

void TestNoisyPunchIsVisible(const fs::path& asciiRoot) {
    // A loud broadband noise burst (kick/snare-like punch) has no dominant frequency, so the
    // tonal estimate alone would leave it uncolored. Onset detection must keep it visible.
    // Use a sustained low-level broadband noise bed (not silence) plus four bursts so the
    // test proves the energy floor tracks the bed and only the burst attacks get colored.
    const fs::path path = asciiRoot / "noisy_punch.wav";
    const uint32_t sampleRate = 48000;
    const size_t total = 2 * sampleRate;  // two seconds
    std::vector<int16_t> samples(total, 0);
    std::mt19937 rng(20261209u);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);
    for (size_t i = 0; i < total; ++i) samples[i] = static_cast<int16_t>(noise(rng) * 0.10f * 32767.0f);
    const double burstAt[4] = {0.35, 0.75, 1.15, 1.55};
    for (double t : burstAt) {
        const size_t start = static_cast<size_t>(t * sampleRate);
        const size_t dur = static_cast<size_t>(0.05 * sampleRate);
        for (size_t j = 0; j < dur && start + j < total; ++j) {
            samples[start + j] = static_cast<int16_t>(noise(rng) * 0.9f * 32767.0f);
        }
    }
    WritePcmWav(path, sampleRate, 1, samples);

    const Timeline timeline = Analyze(path);
    Check(timeline.channels == 1, "noisy punch WAV keeps one lane");
    Check(!timeline.codes.empty(), "noisy punch WAV reports analyzed columns");

    const size_t columns = timeline.codes.size();
    const auto positionOf = [&](size_t column) {
        return columns > 1 ? static_cast<double>(column) / static_cast<double>(columns - 1) : 0.0;
    };
    const auto coloredNear = [&](double t) {
        const double target = t / 2.0;  // normalized over the two-second file
        for (size_t column = 0; column < columns; ++column) {
            if (std::abs(positionOf(column) - target) <= 0.04 && timeline.codes[column] != 0) return true;
        }
        return false;
    };
    Check(coloredNear(0.35), "punch 1 is visible in the spectral color");
    Check(coloredNear(0.75), "punch 2 is visible in the spectral color");
    Check(coloredNear(1.15), "punch 3 is visible in the spectral color");
    Check(coloredNear(1.55), "punch 4 is visible in the spectral color");

    // The sustained noise bed between bursts must stay mostly uncolored: once the floor catches
    // up to the bed energy, no onset fires. Count a pure-bed region (0.10–0.30, before punch 1).
    size_t bedTotal = 0;
    size_t bedColored = 0;
    for (size_t column = 0; column < columns; ++column) {
        const double position = positionOf(column);
        if (position >= 0.05 && position <= 0.15) {
            ++bedTotal;
            if (timeline.codes[column] != 0) ++bedColored;
        }
    }
    Check(bedTotal > 0, "noise-bed region has analysis columns");
    Check(bedColored * 10 <= bedTotal, "sustained noise bed stays mostly uncolored");
}

void TestMissingFileYieldsNoTimeline(const fs::path& asciiRoot) {
    const Timeline timeline = Analyze(asciiRoot / "missing.ogg");
    Check(timeline.codes.empty(), "missing files produce no color timeline");
}

fs::path MakeRunRoot() {
    std::random_device random;
    const std::string suffix = std::to_string(random()) + "-" + std::to_string(random());
    return fs::temp_directory_path() / fs::u8path("harken-spectral-ogg-" + suffix);
}

} // namespace

int main() {
    if (!fs::is_regular_file(FixturePath())) {
        std::cerr << "FAIL: synthetic Vorbis fixture is missing: " << FixturePath().u8string() << '\n';
        return 1;
    }
    const fs::path root = MakeRunRoot();
    const fs::path asciiRoot = root / "ascii";
    const fs::path unicodeRoot = root / fs::u8path(u8"\u97f3\u9891\u7d20\u6750");
    std::error_code ec;
    fs::create_directories(asciiRoot, ec);
    fs::create_directories(unicodeRoot, ec);

    TestOggWithNonAnsiPathKeepsColor(unicodeRoot);
    TestOggWithAsciiPathStillColored(asciiRoot);
    TestWavRegression(unicodeRoot, asciiRoot);
    TestSilenceKeepsPlainColor(asciiRoot);
    TestNoisyPunchIsVisible(asciiRoot);
    TestMissingFileYieldsNoTimeline(asciiRoot);

    fs::remove_all(root, ec);
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "PASS: waveform spectral OGG coverage\n";
    return 0;
}
