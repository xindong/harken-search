#include "platform/database_audio_probe.h"
#if defined(__APPLE__)
#include "platform/audio_data_source.h"
#endif

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Platform::DatabaseAudioProbe::Info;
using Platform::DatabaseAudioProbe::Probe;
using Platform::DatabaseAudioProbe::Status;

namespace {
int failures = 0;

void Check(bool value, const char* message) {
    if (!value) {
        std::printf("FAIL: %s\n", message);
        ++failures;
    }
}

void U16(std::vector<unsigned char>& bytes, uint16_t value) {
    bytes.push_back(static_cast<unsigned char>(value));
    bytes.push_back(static_cast<unsigned char>(value >> 8));
}

void U32(std::vector<unsigned char>& bytes, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        bytes.push_back(static_cast<unsigned char>(value >> shift));
    }
}

void U64(std::vector<unsigned char>& bytes, uint64_t value) {
    for (int shift = 0; shift < 64; shift += 8) {
        bytes.push_back(static_cast<unsigned char>(value >> shift));
    }
}

void Tag(std::vector<unsigned char>& bytes, const char* tag) {
    bytes.insert(bytes.end(), tag, tag + 4);
}

std::vector<unsigned char> WaveBytes(bool rf64) {
    std::vector<unsigned char> bytes;
    Tag(bytes, rf64 ? "RF64" : "RIFF");
    U32(bytes, rf64 ? 0xffffffffu : 44u);
    Tag(bytes, "WAVE");
    if (rf64) {
        Tag(bytes, "ds64");
        U32(bytes, 28);
        U64(bytes, 80);
        U64(bytes, 8);
        U64(bytes, 4);
        U32(bytes, 0);
    }
    Tag(bytes, "fmt ");
    U32(bytes, 16);
    U16(bytes, 1);
    U16(bytes, 1);
    U32(bytes, 22050);
    U32(bytes, 44100);
    U16(bytes, 2);
    U16(bytes, 16);
    Tag(bytes, "data");
    U32(bytes, rf64 ? 0xffffffffu : 8u);
    bytes.insert(bytes.end(), 8, 0);
    return bytes;
}

bool Write(const fs::path& path, const std::vector<unsigned char>& bytes) {
    std::ofstream file(path, std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    return file.good();
}

bool Same(const Info& actual, const Info& expected) {
    return actual.sampleRate == expected.sampleRate &&
           actual.channels == expected.channels &&
           actual.totalFrames == expected.totalFrames &&
           std::fabs(actual.durationSeconds - expected.durationSeconds) < 0.000001f;
}

fs::path UniqueTempDirectory() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    for (int suffix = 0; suffix < 1000; ++suffix) {
        const fs::path candidate = fs::temp_directory_path() /
            ("aris_database_probe_" + std::to_string(stamp) + "_" + std::to_string(suffix));
        std::error_code error;
        if (fs::create_directory(candidate, error)) {
            return candidate;
        }
    }
    return {};
}
} // namespace

int main([[maybe_unused]] int argc, [[maybe_unused]] char** argv) {
    const fs::path base = UniqueTempDirectory();
    Check(!base.empty(), "unique temporary directory created");
    if (base.empty()) {
        return 1;
    }

    const auto riffBytes = WaveBytes(false);
    const auto rf64Bytes = WaveBytes(true);
    Check(riffBytes.size() == 52 && riffBytes[4] == 44 &&
          riffBytes[5] == 0 && riffBytes[6] == 0 && riffBytes[7] == 0,
          "PCM fixture has exact RIFF size 44 and 52 bytes");

    const fs::path riff = base / "valid.wav";
    const fs::path rf64 = base / "valid.wave";
    const fs::path malformed = base / "malformed.wav";
    const fs::path unicode = base / fs::u8path(u8"音频.wav");
    const fs::path disguised = base / "content.probe-audio";
    Check(Write(riff, riffBytes), "write RIFF fixture");
    Check(Write(rf64, rf64Bytes), "write RF64 fixture");
    Check(Write(unicode, riffBytes), "write Unicode fixture");
    Check(Write(disguised, riffBytes), "write disguised WAV fixture");
    Check(Write(malformed, {'b', 'a', 'd'}), "write malformed fixture");

    const Info expected{22050, 1, 4, 4.0f / 22050.0f};
    for (const auto& path : {riff, rf64, unicode}) {
        Info out{};
        Check(Probe(path, out), "generated WAV fast path succeeds");
        Check(Same(out, expected), "generated WAV reports exact info");
    }
    Info malformedInfo{9, 9, 9, 9.0f};
    Check(!Probe(malformed, malformedInfo), "malformed WAV fails all probes");
    Check(malformedInfo.status == Status::Failure, "malformed WAV reports Failure status");
    Info disguisedInfo{};
    Check(Probe(disguised, disguisedInfo), "disguised WAV content is detected");
    Check(disguisedInfo.status == Status::Success, "disguised WAV reports Success status");
    Check(Same(disguisedInfo, expected), "disguised WAV reports 22050/1/4");

#ifdef __APPLE__
    Check(argc == 4, "M4A, ADTS AAC and MP4 fixtures supplied");
    for (int i = 1; i < argc; ++i) {
        Info compressed{};
        Check(Probe(fs::u8path(argv[i]), compressed) &&
                  compressed.status == Status::Success &&
                  compressed.sampleRate > 0 && compressed.channels > 0 &&
                  compressed.totalFrames > 0 && compressed.durationSeconds > 0,
              "database import probe reads compressed audio metadata");

        namespace AudioDataSource = Platform::AudioDataSource;
        AudioDataSource::Decoder decoder;
        const auto init = AudioDataSource::InitializeDecoderFromFileWithFormat(
            decoder, argv[i], 1, 48000);
        Check(init.Succeeded(), "spectrogram streaming decoder opens compressed audio");
        if (!init.Succeeded()) continue;

        const auto source = AudioDataSource::BorrowDataSource(decoder);
        const auto format = AudioDataSource::QueryDataFormat(source);
        Check(format.Succeeded() && format.channels == 1 && format.sampleRate == 48000,
              "streaming decoder supplies mono at the requested sample rate");
        std::vector<float> pcm(8192);
        const auto read = AudioDataSource::ReadPcmFrames(source, pcm.data(), pcm.size());
        Check(read.framesRead == pcm.size(), "streaming decoder fills a multi-chunk read");
        Check(AudioDataSource::SeekPcmFrame(source, 0).Succeeded(),
              "streaming decoder seeks to the start");
        std::vector<float> replay(pcm.size());
        const auto reread = AudioDataSource::ReadPcmFrames(source, replay.data(), replay.size());
        Check(reread.framesRead == read.framesRead && replay == pcm,
              "streaming decoder repeats the same frames after seek");
        std::size_t frameCount = static_cast<std::size_t>(reread.framesRead);
        while (true) {
            const auto chunk = AudioDataSource::ReadPcmFrames(source, pcm.data(), pcm.size());
            if (chunk.framesRead == 0) break;
            frameCount += static_cast<std::size_t>(chunk.framesRead);
        }
        Check(frameCount > replay.size(), "streaming decoder reads past the first chunk to EOF");
    }
    const auto wma = base / "unsupported.wma";
    Check(Write(wma, {'a', 's', 'f'}), "write unsupported WMA fixture");
    Info unsupported{};
    Check(!Probe(wma, unsupported) && unsupported.status == Status::Unsupported,
          "database import probe marks WMA unsupported on macOS");
#endif

    std::error_code cleanupError;
    fs::remove_all(base, cleanupError);
    Check(!cleanupError && !fs::exists(base), "temporary fixtures removed");
    return failures == 0 ? 0 : 1;
}
