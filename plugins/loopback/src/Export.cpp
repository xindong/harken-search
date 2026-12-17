#include "Export.h"

#define MINIAUDIO_IMPLEMENTATION // here, because only then the WAV writer can be used directly
#include <miniaudio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <fstream>

namespace harken::loopback {
namespace {
constexpr Frame kChunk = 16384;

std::uint64_t ReadWord(const std::uint8_t* bytes, unsigned count) {
    std::uint64_t result = 0;
    for (unsigned index = 0; index < count; ++index)
        result |= static_cast<std::uint64_t>(bytes[index]) << (index * 8);
    return result;
}

bool ValidateFormat(const std::uint8_t* bytes) {
    return ReadWord(bytes, 2) == 1 && ReadWord(bytes + 2, 2) == 2 && ReadWord(bytes + 4, 4) == kExportRate &&
        ReadWord(bytes + 12, 2) == 6 && ReadWord(bytes + 14, 2) == 24;
}

bool ValidateWave64(std::ifstream& input, Frame fileSize, Frame frames) {
    std::array<std::uint8_t, 104> header;
    const Frame used = header.size() + frames * 6;
    return input.read(reinterpret_cast<char*>(header.data()), header.size()) &&
        std::memcmp(header.data(), "riff", 4) == 0 && std::memcmp(header.data() + 24, "wave", 4) == 0 &&
        ReadWord(header.data() + 16, 8) == fileSize && fileSize >= used && fileSize - used < 8 &&
        std::memcmp(header.data() + 40, "fmt ", 4) == 0 && ValidateFormat(header.data() + 64) &&
        std::memcmp(header.data() + 80, "data", 4) == 0 && ReadWord(header.data() + 96, 8) == frames * 6 + 24;
}

bool ValidateWave(const std::filesystem::path& path, Frame frames, bool wave64) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    const auto physicalSize = input.tellg();
    input.seekg(0);
    if (wave64) return ValidateWave64(input, static_cast<Frame>(physicalSize), frames);
    std::array<std::uint8_t, 16> header;
    if (!input.read(reinterpret_cast<char*>(header.data()), 12) ||
        std::memcmp(header.data(), "RIFF", 4) || std::memcmp(header.data() + 8, "WAVE", 4) ||
        static_cast<std::streamoff>(ReadWord(header.data() + 4, 4)) + 8 != physicalSize)
        return false;
    bool format = false;
    for (unsigned chunk = 0; chunk < 8; ++chunk) {
        if (!input.read(reinterpret_cast<char*>(header.data()), 8)) return false;
        const auto bytes = ReadWord(header.data() + 4, 4);
        if (std::memcmp(header.data(), "data", 4) == 0) {
            return format && bytes == frames * 6 &&
                input.tellg() + static_cast<std::streamoff>(frames * 6) == physicalSize;
        }
        if (std::memcmp(header.data(), "fmt ", 4) == 0) {
            if (bytes < 16 || !input.read(reinterpret_cast<char*>(header.data()), 16)) return false;
            format = ValidateFormat(header.data());
            input.seekg(static_cast<std::streamoff>(bytes - 16 + (bytes & 1)), std::ios::cur);
        } else {
            input.seekg(static_cast<std::streamoff>(bytes) + (bytes & 1), std::ios::cur);
        }
    }
    return false;
}

// 32-bit float, stereo, with the steepest filter miniaudio has.
class Resampler {
public:
    ~Resampler() { if (open_) ma_resampler_uninit(&state_, nullptr); }
    bool Open(unsigned from, unsigned to) {
        auto config = ma_resampler_config_init(ma_format_f32, 2, from, to, ma_resample_algorithm_linear);
        config.linear.lpfOrder = MA_MAX_FILTER_ORDER;
        return open_ = ma_resampler_init(&config, nullptr, &state_) == MA_SUCCESS;
    }
    // Takes and gives as many frames as it can, and says how many.
    bool Process(const float* input, ma_uint64& consumed, float* output, ma_uint64& produced) {
        return ma_resampler_process_pcm_frames(&state_, input, &consumed, output, &produced) == MA_SUCCESS &&
               (consumed || produced);
    }

private:
    ma_resampler state_{};
    bool open_ = false;
};

// 24-bit stereo WAV.
class Writer {
public:
    ~Writer() { Close(); }
    bool IsOpen() const { return open_; }
    bool Open(const std::filesystem::path& path, bool wave64) {
        const ma_dr_wav_data_format format{wave64 ? ma_dr_wav_container_w64 : ma_dr_wav_container_riff,
                                           MA_DR_WAVE_FORMAT_PCM, 2, kExportRate, 24};
        return open_ = ma_dr_wav_init_file_write_w(&state_, path.c_str(), &format, nullptr);
    }
    bool Write(const std::uint8_t* samples, Frame frames) { return ma_dr_wav_write_pcm_frames(&state_, frames, samples) == frames; }
    void Close() {
        if (open_) ma_dr_wav_uninit(&state_);
        open_ = false;
    }

private:
    ma_dr_wav state_{};
    bool open_ = false;
};

struct Staging {
    std::filesystem::path directory;
    std::vector<std::filesystem::path> files;
    ~Staging() {
        std::error_code error;
        for (const auto& file : files) std::filesystem::remove(file, error);
        if (!directory.empty()) std::filesystem::remove(directory, error);
    }
};
}

ExportResult ExportWave(const Clip& clip, const std::filesystem::path& destination, Frame maxPartFrames,
                        const std::atomic_bool* cancelled, bool whole) {
    const auto isCancelled = [&] { return cancelled && cancelled->load(std::memory_order_relaxed); };
    if (isCancelled()) return {{}, "cancelled"};
    const auto bounds = clip.Bounds();
    const auto rate = clip.Rate();
    maxPartFrames = std::min(maxPartFrames, kMaxWavFrames);
    if (!rate || !bounds.Size() || !maxPartFrames || destination.filename().empty())
        return {{}, "empty"};
    const Frame outputFrames = std::max<Frame>(1, (bounds.Size() / rate) * kExportRate +
        ((bounds.Size() % rate) * kExportRate + rate / 2) / rate);
    const bool tooLong = outputFrames > maxPartFrames, wave64 = tooLong && whole, split = tooLong && !whole;
    if (wave64) maxPartFrames = outputFrames;
    std::error_code error;
    Staging staging;
    static std::atomic_uint64_t counter{0};
    const auto temporary = destination.parent_path() /
        (".harken-loopback-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
         "-" + std::to_string(++counter));
    if (!std::filesystem::create_directory(temporary, error)) return {{}, "destination"};
    staging.directory = temporary;

    Resampler resampler;
    const bool convertRate = rate != kExportRate;
    if (convertRate && !resampler.Open(rate, kExportRate)) return {{}, "resampler"};
    Writer writer;
    std::vector<float> source(kChunk * 2);
    std::vector<float> converted(kChunk * 2);
    std::vector<std::uint8_t> packed(kChunk * 6);
    std::vector<std::filesystem::path> targets;
    Frame total = 0;
    Frame partFrames = 0;
    std::string failure = "write";
    const auto write = [&](const float* samples, Frame frames) {
        frames = std::min(frames, outputFrames - total);
        while (frames) {
            if (!writer.IsOpen()) {
                auto name = destination.stem();
                if (split) {
                    const auto index = std::to_string(targets.size() + 1);
                    name += "-" + std::string(index.size() < 3 ? 3 - index.size() : 0, '0') + index;
                }
                name += ".wav";
                targets.push_back(destination.parent_path() / name);
                if (std::filesystem::exists(targets.back(), error) || error) {
                    failure = "exists";
                    return false;
                }
                staging.files.push_back(staging.directory / name);
                if (!writer.Open(staging.files.back(), wave64)) return false;
            }
            const Frame amount = std::min(frames, maxPartFrames - partFrames);
            ma_pcm_f32_to_s24(packed.data(), samples, amount * 2, ma_dither_mode_none);
            if (!writer.Write(packed.data(), amount)) return false;
            frames -= amount;
            samples += amount * 2;
            total += amount;
            partFrames += amount;
            if (partFrames == maxPartFrames || total == outputFrames) {
                writer.Close();
                if (!ValidateWave(staging.files.back(), partFrames, wave64)) {
                    failure = "invalid-wav";
                    return false;
                }
                partFrames = 0;
            }
        }
        return true;
    };

    std::array<float, 2> tail{};
    for (Frame start = bounds.begin; start < bounds.end && total < outputFrames;) {
        if (isCancelled()) return {{}, "cancelled"};
        const auto frames = std::min(bounds.end - start, kChunk);
        if (!clip.Read(start, frames, source.data())) return {{}, "read"};
        start += frames;
        tail = {source[(frames - 1) * 2], source[(frames - 1) * 2 + 1]};
        if (!convertRate) {
            if (!write(source.data(), frames)) return {{}, failure};
            continue;
        }
        Frame consumed = 0;
        while (consumed < frames && total < outputFrames) {
            ma_uint64 taken = frames - consumed, given = kChunk;
            if (!resampler.Process(source.data() + consumed * 2, taken, converted.data(), given))
                return {{}, "resampler"};
            consumed += taken;
            if (!write(converted.data(), given)) return {{}, failure};
        }
    }
    if (convertRate && total < outputFrames) {
        for (size_t index = 0; index < 64; ++index) {
            source[index * 2] = tail[0];
            source[index * 2 + 1] = tail[1];
        }
        ma_uint64 taken = 64, given = kChunk;
        if (!resampler.Process(source.data(), taken, converted.data(), given) || !write(converted.data(), given))
            return {{}, failure};
    }
    if (isCancelled()) return {{}, "cancelled"};
    if (total != outputFrames) return {{}, "incomplete"};
    for (size_t index = 0; index < targets.size(); ++index) {
        std::filesystem::rename(staging.files[index], targets[index], error);
        if (error) {
            for (size_t published = 0; published < index; ++published)
                std::filesystem::remove(targets[published], error);
            return {{}, "publish"};
        }
    }
    return {std::move(targets), {}};
}

}
