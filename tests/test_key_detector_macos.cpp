#include "KeyDetector.h"
#include "MusicAnalyzer.h"
#include <chrono>
#include <thread>

#include "miniaudio.h"

#include <cmath>
#include <filesystem>
#include <iostream>
#include <vector>

namespace {
constexpr int kSampleRate = 48000;
constexpr int kChannels = 2;
constexpr int kSegmentFrames = 2 * kSampleRate;
constexpr double kPi = 3.14159265358979323846;

void WriteTriad(float* pcm, int rootMidi, int thirdSemitones) {
    const auto frequency = [](int midi) {
        return 440.0 * std::exp2((midi - 69) / 12.0);
    };
    const double root = frequency(rootMidi);
    const double third = frequency(rootMidi + thirdSemitones);
    const double fifth = frequency(rootMidi + 7);
    for (int frame = 0; frame < kSegmentFrames; ++frame) {
        const double angle = 2.0 * kPi * frame / kSampleRate;
        pcm[frame * kChannels] =
            static_cast<float>(0.45 * std::sin(angle * root) + 0.35 * std::sin(angle * third));
        pcm[frame * kChannels + 1] =
            static_cast<float>(0.45 * std::sin(angle * root) + 0.40 * std::sin(angle * fifth));
    }
}

bool CheckKey(const KeyResult& result, const char* label, const char* key,
              const char* camelot, bool minor) {
    const bool matches = result.ok && result.key == key && result.camelot == camelot &&
                         result.isMinor == minor && result.confidence > 0.0f &&
                         result.confidence <= 1.0f;
    std::cout << (matches ? "PASS: " : "FAIL: ") << label << " expected " << key
              << "/" << camelot << ", got " << result.key << "/" << result.camelot
              << " (ok=" << result.ok << ", minor=" << result.isMinor
              << ", confidence=" << result.confidence << ")\n";
    return matches;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Expected a path for the generated WAV fixture\n";
        return 1;
    }

    // The silent interval must stop before the last chord, even when maxSec is long.
    constexpr int kFileFrames = 4 * kSegmentFrames;
    std::vector<float> stereo(kFileFrames * kChannels, 0.0f);
    WriteTriad(stereo.data(), 72, 4);
    WriteTriad(stereo.data() + kSegmentFrames * kChannels, 69, 3);
    WriteTriad(stereo.data() + 3 * kSegmentFrames * kChannels, 72, 4);

    const auto config = ma_encoder_config_init(
        ma_encoding_format_wav, ma_format_s16, kChannels, kSampleRate);
    ma_encoder encoder;
    if (ma_encoder_init_file(argv[1], &config, &encoder) != MA_SUCCESS) {
        std::cerr << "Could not create the WAV fixture\n";
        return 1;
    }
    ma_uint64 framesWritten = 0;
    std::vector<ma_int16> pcm16(stereo.size());
    ma_pcm_f32_to_s16(pcm16.data(), stereo.data(), stereo.size(), ma_dither_mode_none);
    const auto writeStatus = ma_encoder_write_pcm_frames(
        &encoder, pcm16.data(), kFileFrames, &framesWritten);
    ma_encoder_uninit(&encoder);
    if (writeStatus != MA_SUCCESS || framesWritten != kFileFrames) {
        std::cerr << "Could not write all frames of the WAV fixture\n";
        std::filesystem::remove(argv[1]);
        return 1;
    }

    const bool pcmMajor = CheckKey(
        KeyDetector::detect(stereo.data(), kSegmentFrames, kChannels, kSampleRate),
        "Stereo PCM", "C", "8B", false);
    const bool fileMajor = CheckKey(KeyDetector::detectFile(argv[1], 0.0, -1.0, 2.0),
                                    "WAV capped at two seconds", "C", "8B", false);
    const bool fileMinor = CheckKey(KeyDetector::detectFile(argv[1], 2.0, 4.0),
                                    "WAV second segment", "Am", "8A", true);
    const bool fileSilent = !KeyDetector::detectFile(argv[1], 4.0, 6.0).ok;
    const bool unbounded = CheckKey(KeyDetector::detectFile(argv[1], 4.0, -1.0),
                                    "WAV past silent interval", "C", "8B", false);
    std::cout << (fileSilent ? "PASS: " : "FAIL: ") << "WAV silent segment returns no key\n";
    // Exercise the product queue with the public build's no-aubio BPM stub.
    MusicAnalyzer analyzer;
    StartDesktopMusicAnalysis(analyzer);
    MusicAnalysisRequest request;
    request.fileId = 42;
    request.filePath = argv[1];
    request.priority = AnalysisPriority::P0;
    request.generation = 7;
    request.startSec = 2.0;
    request.endSec = 4.0;
    analyzer.submit(request);
    std::vector<MusicAnalysisResult> results;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!analyzer.pollResults(results) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    analyzer.stop();
    const bool worker = results.size() == 1 && results.front().ok && !results.front().bpm.ok &&
        results.front().fileId == request.fileId && results.front().generation == request.generation &&
        CheckKey(results.front().key, "MusicAnalyzer without BPM", "Am", "8A", true);
    std::filesystem::remove(argv[1]);
    return pcmMajor && fileMajor && fileMinor && fileSilent && unbounded && worker ? 0 : 1;
}
