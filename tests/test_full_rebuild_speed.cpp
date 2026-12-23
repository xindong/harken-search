// BUG-20261221-FULL-REBUILD-SLOW: a full waveform rebuild read every file
// twice (main-view detail, then a second full decode for the list meters), and
// a stopped scan's reader went on reading the same bad file. These cases hold
// the fixes in place.
#include "AudioEngine.h"
#include "Database.h"
#include "FileReadGuard.h"
#include "ScanFileReadSteps.h"
#include "WaveformExtractor.h"
#include "platform/audio_data_source.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace Guard = HarkenSearch::FileReadGuard;
using Clock = std::chrono::steady_clock;

namespace {

int g_failures = 0;

void check(bool condition, const std::string& message) {
    (condition ? std::cout : std::cerr) << (condition ? "PASS: " : "FAIL: ") << message << std::endl;
    if (!condition) ++g_failures;
}

double secondsSince(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

enum class Encoding { Pcm16, Pcm24, Float32 };

// Tone plus noise, so peaks, RMS and loudness all have something to measure.
void writeWav(const fs::path& path, Encoding encoding, uint16_t channels, uint32_t sampleRate,
              uint32_t frames, unsigned seed) {
    const uint16_t bytesPerSample = encoding == Encoding::Pcm16 ? 2 : encoding == Encoding::Pcm24 ? 3 : 4;
    const uint16_t format = encoding == Encoding::Float32 ? 3 : 1;
    const uint32_t dataBytes = frames * channels * bytesPerSample;
    std::ofstream out(path, std::ios::binary);
    const auto put32 = [&](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    const auto put16 = [&](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    out.write("RIFF", 4); put32(36 + dataBytes);
    out.write("WAVEfmt ", 8); put32(16); put16(format); put16(channels);
    put32(sampleRate); put32(sampleRate * channels * bytesPerSample);
    put16(static_cast<uint16_t>(channels * bytesPerSample)); put16(static_cast<uint16_t>(bytesPerSample * 8));
    out.write("data", 4); put32(dataBytes);
    std::mt19937 noise(seed);
    std::uniform_real_distribution<double> jitter(-0.2, 0.2);
    for (uint32_t i = 0; i < frames; ++i) {
        const double envelope = 0.3 + 0.6 * std::fabs(std::sin(i * 3.0 / sampleRate));
        for (uint16_t ch = 0; ch < channels; ++ch) {
            const double value = envelope * (0.7 * std::sin(i * (0.03 + 0.01 * ch)) + jitter(noise));
            if (encoding == Encoding::Pcm16) {
                const int16_t s = static_cast<int16_t>(value * 32000.0);
                out.write(reinterpret_cast<const char*>(&s), 2);
            } else if (encoding == Encoding::Pcm24) {
                const int32_t s = static_cast<int32_t>(value * 8000000.0);
                const char bytes[3] = {static_cast<char>(s & 0xff), static_cast<char>((s >> 8) & 0xff),
                                       static_cast<char>((s >> 16) & 0xff)};
                out.write(bytes, 3);
            } else {
                const float s = static_cast<float>(value);
                out.write(reinterpret_cast<const char*>(&s), 4);
            }
        }
    }
}

fs::path makeRoot() {
    const fs::path root = fs::temp_directory_path() /
        ("harken_full_rebuild_" + std::to_string(Clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    return root;
}

bool sameMeters(const WaveformData& a, const WaveformData& b) {
    return a.hasTrueRms == b.hasTrueRms && a.trueRmsDbfs == b.trueRmsDbfs &&
           a.hasLoudnessData == b.hasLoudnessData && a.integratedLUFS == b.integratedLUFS &&
           a.momentaryLUFS == b.momentaryLUFS && a.shortTermLUFS == b.shortTermLUFS &&
           a.truePeakDBTP == b.truePeakDBTP;
}

bool sameDetail(const WaveformExtractResult& a, const WaveformExtractResult& b) {
    return a.peaks == b.peaks && a.minPeaks == b.minPeaks && a.rms == b.rms && a.channels == b.channels &&
           a.samplesPerPeak == b.samplesPerPeak && a.decodedFrames == b.decodedFrames &&
           a.hasTrueRms == b.hasTrueRms && a.trueRmsDbfs == b.trueRmsDbfs;
}

// b) One decode per file, and the waveform and meters a rebuild stores are
// exactly what the old two-decode path stored.
void testOneDecodeGivesTheSameResults(const fs::path& root) {
    struct Case { const char* name; Encoding encoding; uint16_t channels; uint32_t rate; uint32_t frames; };
    const Case cases[] = {
        {"stereo16.wav", Encoding::Pcm16, 2, 48000, 48000 * 4},
        {"mono24.wav", Encoding::Pcm24, 1, 44100, 44100 * 3},
        {"stereo_float.wav", Encoding::Float32, 2, 96000, 96000 * 2},
        {"six_channels.wav", Encoding::Pcm16, 6, 48000, 48000 * 2},
        {"short.wav", Encoding::Pcm16, 2, 48000, 2400},
    };
    unsigned seed = 7;
    for (const auto& c : cases) {
        const fs::path path = root / c.name;
        writeWav(path, c.encoding, c.channels, c.rate, c.frames, seed++);
        const std::string file = path.u8string();
        constexpr int kDetailPeaks = 4000;

        // Before: the rebuild decoded the file for the detail, then queued a
        // second full decode for the meters.
        const unsigned beforeOld = Platform::AudioDataSource::DecoderOpenCountForTest();
        WaveformExtractResult oldDetail;
        WaveformData oldMeters;
        const bool oldOk = WaveformExtractor::ExtractDetail(file, kDetailPeaks, true, oldDetail) &&
                           AudioEngine::generateWaveformForFile(file, oldMeters, 100, nullptr, false);
        const unsigned oldOpens = Platform::AudioDataSource::DecoderOpenCountForTest() - beforeOld;

        const unsigned beforeNew = Platform::AudioDataSource::DecoderOpenCountForTest();
        WaveformExtractResult newDetail;
        WaveformData newMeters;
        bool metersReady = false;
        const bool newOk = AudioEngine::extractDetailAndMeters(file, kDetailPeaks, newDetail, newMeters, metersReady);
        const unsigned newOpens = Platform::AudioDataSource::DecoderOpenCountForTest() - beforeNew;

        const std::string label = std::string(c.name) + ": ";
        check(oldOk && oldOpens == 2, label + "the old rebuild path opened the file twice (" +
                                          std::to_string(oldOpens) + ")");
        check(newOk && metersReady, label + "detail and meters come back together");
        check(newOpens == 1, label + "the file is decoded once (" + std::to_string(newOpens) + ")");
        check(sameDetail(oldDetail, newDetail), label + "the main-view waveform is unchanged");
        check(newMeters.hasLoudnessData && sameMeters(oldMeters, newMeters),
              label + "true RMS, LUFS and true peak are bit-for-bit unchanged (" +
                  std::to_string(oldMeters.integratedLUFS) + " / " + std::to_string(newMeters.integratedLUFS) + ")");
    }

    // A file nobody can decode fails the same way as before and reports no meters.
    const fs::path junk = root / "not_audio.wav";
    { std::ofstream out(junk, std::ios::binary); out << "this is not a wave file at all"; }
    WaveformExtractResult detail;
    WaveformData meters;
    bool metersReady = true;
    check(!AudioEngine::extractDetailAndMeters(junk.u8string(), 4000, detail, meters, metersReady) && !metersReady,
          "an undecodable file still fails and carries no meters");
}

// Scripted disk for the guarded reads: a file can hang until released.
struct HangingDisk {
    std::mutex mutex;
    std::condition_variable released;
    std::set<std::string> hanging;
    bool release = false;
    std::atomic<int> stuckNow{0};

    bool onRead(const std::string& path) {
        const std::string name = fs::u8path(path).filename().u8string();
        std::unique_lock<std::mutex> lock(mutex);
        if (hanging.count(name) && !release) {
            ++stuckNow;
            released.wait(lock, [&] { return release; });
            --stuckNow;
        }
        return false;
    }
    void releaseAll() {
        { std::lock_guard<std::mutex> lock(mutex); release = true; }
        released.notify_all();
    }
};

HangingDisk* installDisk(int64_t stallLimitMs) {
    auto* disk = new HangingDisk;  // reads left behind may outlive the test case
    Guard::g_testStallLimitMs = stallLimitMs;
    Guard::g_testReadHook = [disk](const std::string& path) { return disk->onRead(path); };
    return disk;
}

void waitForLeftBehindReads() {
    for (int i = 0; i < 500 && Guard::Detail::g_testAbandonedReads.load() > 0; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
}

// c) Pausing a scan while its reader is stuck in the format read: once that
// read finally returns, the reader must not go on to the tag and artwork reads.
void testPausedScanReaderStops(const fs::path& root) {
    const fs::path stuck = root / "scan_stuck.wav";
    writeWav(stuck, Encoding::Pcm16, 2, 48000, 4800, 1);
    auto* disk = installDisk(60000);
    disk->hanging = {"scan_stuck.wav"};

    struct Reads {
        std::atomic<int> tags{0};
        std::atomic<int> art{0};
    };
    auto reads = std::make_shared<Reads>();
    std::atomic<bool> paused{false};
    std::thread pauser([&] {
        for (int i = 0; i < 500 && disk->stuckNow == 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        paused = true;
    });
    const auto start = Clock::now();
    const std::string file = stuck.u8string();
    const auto outcome = Guard::Run<Reads>(
        file, Guard::CancelledBy(&paused), reads,
        [file](Reads& out, const std::atomic<bool>& stop) {
            HarkenSearch::ReadScanFileSteps(
                stop,
                [&] {
                    WaveformExtractResult probe;
                    WaveformExtractor::ExtractDetail(file, 200, false, probe);  // a guarded read
                    return true;
                },
                [&] { ++out.tags; },
                [&] { ++out.art; });
        });
    pauser.join();
    check(outcome == Guard::Outcome::Cancelled, "pausing walks away from the stuck file");
    check(secondsSince(start) < 3.0, "pausing does not wait for the disk");
    disk->releaseAll();
    waitForLeftBehindReads();
    check(Guard::Detail::g_testAbandonedReads.load() == 0, "the reader left behind ends once its read returns");
    check(reads->tags.load() == 0 && reads->art.load() == 0,
          "after a pause the reader does not go on to read tags or artwork (tags=" +
              std::to_string(reads->tags.load()) + ", art=" + std::to_string(reads->art.load()) + ")");

    // Not paused: all three steps run, in order.
    std::atomic<bool> never{false};
    auto full = std::make_shared<Reads>();
    Guard::Run<Reads>(file, Guard::CancelledBy(&never), full,
                      [](Reads& out, const std::atomic<bool>& stop) {
                          HarkenSearch::ReadScanFileSteps(stop, [] { return true; },
                                                          [&] { ++out.tags; }, [&] { ++out.art; });
                      });
    check(full->tags.load() == 1 && full->art.load() == 1, "a scan that keeps going still reads tags and artwork");
    Guard::g_testStallLimitMs = 0;
}

// d) The rebuild runs one file at a time. A file whose read never returns is
// given up and every other file still gets its waveform and meters.
void testStuckFileDoesNotStopTheOthers(const fs::path& root) {
    const fs::path dir = root / "rebuild";
    fs::create_directories(dir);
    const std::vector<std::string> names = {"a.wav", "stuck.wav", "b.wav", "c.wav"};
    unsigned seed = 40;
    for (const auto& name : names) writeWav(dir / name, Encoding::Pcm16, 2, 48000, 48000, seed++);
    auto* disk = installDisk(300);
    disk->hanging = {"stuck.wav"};

    std::atomic<bool> cancel{false};
    int completed = 0;
    std::string stuckError;
    const auto start = Clock::now();
    for (const auto& name : names) {
        WaveformExtractResult detail;
        WaveformData meters;
        bool metersReady = false;
        const bool ok = AudioEngine::extractDetailAndMeters((dir / name).u8string(), 4000, detail, meters,
                                                            metersReady, &cancel);
        if (name == "stuck.wav") {
            stuckError = detail.errorCode;
            check(!ok && !metersReady, "the stuck file fails instead of holding the rebuild");
        } else if (ok && metersReady && !detail.peaks.empty() && meters.hasLoudnessData) {
            ++completed;
        }
    }
    const double elapsed = secondsSince(start);
    check(completed == 3, "every other file gets its waveform and meters (" + std::to_string(completed) + "/3)");
    check(stuckError == Guard::kReadStalledCode, "the stuck file is reported as stalled: " + stuckError);
    check(elapsed < 5.0, "the whole run waits for the stuck file only once: " + std::to_string(elapsed) + " s");

    // Asked again while its read is still out: answered at once, not waited for.
    const auto again = Clock::now();
    WaveformExtractResult detail;
    WaveformData meters;
    bool metersReady = false;
    check(!AudioEngine::extractDetailAndMeters((dir / "stuck.wav").u8string(), 4000, detail, meters, metersReady,
                                               &cancel) &&
              secondsSince(again) < 0.2,
          "a file already given up is skipped without another wait");
    disk->releaseAll();
    waitForLeftBehindReads();
    Guard::g_testStallLimitMs = 0;
}

// Item 4: the rebuild asks the library which files failed before.
void testFailedFilesAreKnown(const fs::path& root) {
    const fs::path media = root / "known_bad";
    fs::create_directories(media);
    writeWav(media / "good.wav", Encoding::Pcm16, 1, 48000, 4800, 3);
    writeWav(media / "bad.wav", Encoding::Pcm16, 1, 48000, 4800, 4);
    Database db;
    if (!db.open((root / "known_bad.db").u8string())) {
        check(false, "open database: " + db.getLastError());
        return;
    }
    db.scanDirectoryEx(media.u8string(), false, false, false, nullptr, nullptr, 1,
                       /*completeImport=*/false, /*enqueueExtraction=*/false);
    const AudioRecord bad = db.getFileByPath((media / "bad.wav").u8string());
    const AudioRecord good = db.getFileByPath((media / "good.wav").u8string());
    check(bad.id > 0 && good.id > 0, "both files are in the library");
    db.upsertWaveformCacheStateByPath(bad.filePath, "failed", Guard::kReadFailedCode, 1, "");
    db.upsertWaveformCacheStateByPath(good.filePath, "done", "", 0, "");
    const auto failed = db.getWaveformFailedFileIds();
    check(failed.count(bad.id) == 1 && failed.count(good.id) == 0, "only the file that failed is held back");
    db.close();
}

}  // namespace

int main() {
    const fs::path root = makeRoot();
    testOneDecodeGivesTheSameResults(root);
    testPausedScanReaderStops(root);
    testStuckFileDoesNotStopTheOthers(root);
    testFailedFilesAreKnown(root);
    Guard::g_testReadHook = nullptr;
    std::error_code ignored;
    fs::remove_all(root, ignored);
    std::cout << (g_failures ? "FAILED " : "ALL PASSED ") << g_failures << std::endl;
    return g_failures ? 1 : 0;
}
