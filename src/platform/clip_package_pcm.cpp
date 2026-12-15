#include "platform/clip_package_pcm.h"

#include "../../thirdparty/miniaudio.h"
#include "platform/audio_decoding_backends.h"

#include <algorithm>
#include <memory>

namespace harken::clippackage {
namespace {

bool OpenSource(const std::filesystem::path& file, uint32_t rate, ma_decoder& decoder, uint32_t channels = 2) {
    auto config = ma_decoder_config_init(ma_format_f32, channels, rate);
    Platform::Audio::ApplyDecodingBackends(&config);
#ifdef _WIN32
    return ma_decoder_init_file_w(file.c_str(), &config, &decoder) == MA_SUCCESS;
#else
    return ma_decoder_init_file(file.c_str(), &config, &decoder) == MA_SUCCESS;
#endif
}

bool Cancelled(const std::function<bool()>& cancelled) { return cancelled && cancelled(); }

}  // namespace

uint32_t NativeRate(const std::filesystem::path& file) {
    ma_decoder decoder{};
    if (!OpenSource(file, 0, decoder)) return 0;
    const uint32_t rate = decoder.outputSampleRate;
    ma_decoder_uninit(&decoder);
    return rate;
}

PackResult ResampleReaperSource(const std::filesystem::path& source, const std::filesystem::path& destination,
                                uint32_t rate, DraftTime requiredEnd, std::uintmax_t budget,
                                const std::function<bool()>& cancelled) {
    ma_decoder decoder{};
    if (!OpenSource(source, rate, decoder, 0)) return PackResult::DecodeFailed;
    const auto closeDecoder = [](ma_decoder* opened) { ma_decoder_uninit(opened); };
    const std::unique_ptr<ma_decoder, decltype(closeDecoder)> input(&decoder, closeDecoder);
    const auto channels = decoder.outputChannels;
    if (!channels || channels > MA_MAX_CHANNELS) return PackResult::DecodeFailed;
    const auto config = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, channels, rate);
    ma_encoder encoder{};
#ifdef _WIN32
    const auto opened = ma_encoder_init_file_w(destination.c_str(), &config, &encoder);
#else
    const auto opened = ma_encoder_init_file(destination.c_str(), &config, &encoder);
#endif
    if (opened != MA_SUCCESS) return PackResult::WriteFailed;
    const auto closeEncoder = [](ma_encoder* stream) { ma_encoder_uninit(stream); };
    const std::unique_ptr<ma_encoder, decltype(closeEncoder)> output(&encoder, closeEncoder);
    constexpr ma_uint64 chunkFrames = 4096;
    std::vector<float> buffer(chunkFrames * channels);
    const auto frameBudget = budget > 128 ? (budget - 128) / (channels * sizeof(float)) : 0;
    ma_uint64 totalFrames = 0;
    for (;;) {
        if (Cancelled(cancelled)) return PackResult::Cancelled;
        ma_uint64 frames = 0, written = 0;
        const auto read = ma_decoder_read_pcm_frames(&decoder, buffer.data(), chunkFrames, &frames);
        if (read != MA_SUCCESS && read != MA_AT_END) return PackResult::DecodeFailed;
        if (frames > frameBudget - totalFrames) return PackResult::TooLong;
        if (frames && (ma_encoder_write_pcm_frames(&encoder, buffer.data(), frames, &written) != MA_SUCCESS ||
                       written != frames))
            return PackResult::WriteFailed;
        totalFrames += frames;
        if (read == MA_AT_END || !frames) break;
    }
    const auto needed = (static_cast<ma_uint64>(requiredEnd) * rate + DraftSecond - 1) / DraftSecond;
    if (!totalFrames || needed > totalFrames + 1) return PackResult::DecodeFailed;
    if (needed > totalFrames) {
        if (totalFrames == frameBudget) return PackResult::TooLong;
        std::fill_n(buffer.data(), channels, 0.0f);
        ma_uint64 written = 0;
        if (ma_encoder_write_pcm_frames(&encoder, buffer.data(), 1, &written) != MA_SUCCESS || written != 1)
            return PackResult::WriteFailed;
    }
    return PackResult::Ok;
}

Decoded DecodeSource(const std::filesystem::path& file, uint32_t rate, const std::function<bool()>& cancelled,
                     std::size_t maxFrames) {
    Decoded out;
    ma_decoder decoder{};
    if (!OpenSource(file, rate, decoder)) return out;
    constexpr size_t kChunk = 16384;
    std::vector<float> chunk(kChunk * 2);
    for (;;) {
        ma_uint64 got = 0;
        ma_decoder_read_pcm_frames(&decoder, chunk.data(), kChunk, &got);
        if (!got || Cancelled(cancelled)) break;
        if (out.stereo.size() / 2 + got > maxFrames) {
            out.tooLong = true;
            break;
        }
        out.stereo.insert(out.stereo.end(), chunk.begin(), chunk.begin() + static_cast<size_t>(got) * 2);
    }
    ma_decoder_uninit(&decoder);
    out.rate = rate;
    return out;
}

DraftTime ProbeDraftSource(const std::filesystem::path& source) {
    ma_decoder decoder{};
    if (!OpenSource(source, 0, decoder)) return 0;
    const auto closeDecoder = [](ma_decoder* opened) { ma_decoder_uninit(opened); };
    const std::unique_ptr<ma_decoder, decltype(closeDecoder)> guard(&decoder, closeDecoder);
    const auto rate = decoder.outputSampleRate;
    if (!rate) return 0;
    const auto maxFrames = static_cast<ma_uint64>(DraftTimeLimit / DraftSecond) * rate;
    ma_uint64 length = 0;
    const auto result = ma_decoder_get_length_in_pcm_frames(&decoder, &length);
    if (result != MA_SUCCESS && result != MA_NOT_IMPLEMENTED) return 0;
    if (length == 0) {
        constexpr ma_uint64 chunkFrames = 4096;
        float samples[chunkFrames * 2];
        for (;;) {
            ma_uint64 got = 0;
            const auto read = ma_decoder_read_pcm_frames(&decoder, samples, chunkFrames, &got);
            if ((read != MA_SUCCESS && read != MA_AT_END) || got > maxFrames - length) return 0;
            length += got;
            if (read == MA_AT_END || got == 0) break;
        }
    }
    if (length > maxFrames) return 0;
    return static_cast<DraftTime>(length * DraftSecond / rate);
}

MemoryAudio DecodeMemory(const std::vector<uint8_t>& bytes, uint32_t channels) {
    MemoryAudio out;
    if (bytes.empty()) return out;
    ma_decoder decoder{};
    auto config = ma_decoder_config_init(ma_format_f32, channels, 0);
    if (ma_decoder_init_memory(bytes.data(), bytes.size(), &config, &decoder) != MA_SUCCESS) return out;
    struct Guard {
        ma_decoder* decoder;
        ~Guard() { ma_decoder_uninit(decoder); }
    } guard{&decoder};
    out.rate = decoder.outputSampleRate;
    out.channels = decoder.outputChannels;
    if (!out.channels || out.channels > 32 || !out.rate) return {};
    ma_uint64 frames = 0;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &frames) != MA_SUCCESS || !frames ||
        frames > 16000000 / out.channels)
        return {};
    out.pcm.resize(static_cast<size_t>(frames) * out.channels);
    ma_uint64 got = 0;
    ma_decoder_read_pcm_frames(&decoder, out.pcm.data(), frames, &got);
    out.pcm.resize(static_cast<size_t>(got) * out.channels);
    return out;
}

bool WriteFloatStereoWave(const std::filesystem::path& file, const std::vector<float>& mix, uint32_t rate) {
    ma_encoder encoder{};
    auto config = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, 2, rate);
#ifdef _WIN32
    auto result = ma_encoder_init_file_w(file.c_str(), &config, &encoder);
#else
    auto result = ma_encoder_init_file(file.c_str(), &config, &encoder);
#endif
    if (result != MA_SUCCESS) return false;
    ma_uint64 written = 0;
    result = ma_encoder_write_pcm_frames(&encoder, mix.data(), mix.size() / 2, &written);
    ma_encoder_uninit(&encoder);
    return result == MA_SUCCESS && written == mix.size() / 2;
}

struct StereoReader::Impl {
    ma_decoder decoder{};
    bool open = false;
};

StereoReader::StereoReader() : impl_(std::make_unique<Impl>()) {}
StereoReader::~StereoReader() {
    if (impl_ && impl_->open) ma_decoder_uninit(&impl_->decoder);
}
bool StereoReader::Open(const std::filesystem::path& file, uint32_t rate) {
    if (impl_->open) {
        ma_decoder_uninit(&impl_->decoder);
        impl_->open = false;
    }
    if (!OpenSource(file, rate, impl_->decoder)) return false;
    impl_->open = true;
    return true;
}
bool StereoReader::Seek(std::uint64_t frame) {
    return impl_->open && ma_decoder_seek_to_pcm_frame(&impl_->decoder, frame) == MA_SUCCESS;
}
std::size_t StereoReader::Read(float* destination, std::size_t frames) {
    if (!impl_->open) return 0;
    ma_uint64 got = 0;
    ma_decoder_read_pcm_frames(&impl_->decoder, destination, frames, &got);
    return static_cast<std::size_t>(got);
}

}  // namespace harken::clippackage
