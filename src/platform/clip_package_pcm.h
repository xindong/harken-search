#pragma once

#include "clippackage/Draft.h"
#include "clippackage/PackageWriter.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace harken::clippackage {

struct Decoded {
    uint32_t rate = 0;
    std::vector<float> stereo;
    bool tooLong = false;
};

uint32_t NativeRate(const std::filesystem::path& file);
PackResult ResampleReaperSource(const std::filesystem::path& source,
    const std::filesystem::path& destination, uint32_t rate, DraftTime requiredEnd,
    std::uintmax_t budget, const std::function<bool()>& cancelled);
Decoded DecodeSource(const std::filesystem::path& file, uint32_t rate,
    const std::function<bool()>& cancelled, std::size_t maxFrames);

struct MemoryAudio {
    uint32_t rate = 0;
    uint32_t channels = 0;
    std::vector<float> pcm;
};
MemoryAudio DecodeMemory(const std::vector<uint8_t>& bytes, uint32_t channels);
bool WriteFloatStereoWave(const std::filesystem::path& file, const std::vector<float>& mix, uint32_t rate);

class StereoReader {
public:
    StereoReader();
    ~StereoReader();
    StereoReader(const StereoReader&) = delete;
    StereoReader& operator=(const StereoReader&) = delete;
    bool Open(const std::filesystem::path& file, uint32_t rate);
    bool Seek(std::uint64_t frame);
    std::size_t Read(float* destination, std::size_t frames);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace harken::clippackage
