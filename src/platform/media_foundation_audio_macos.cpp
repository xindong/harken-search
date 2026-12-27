#include "../MediaFoundationAudioDecoder.h"
#include "../FileReadGuard.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreFoundation/CoreFoundation.h>

#if defined(HARKEN_MAC_AUDIO_STREAM)
#include "../../thirdparty/miniaudio.h"
#include "audio_toolbox_stream.h"
#endif

#include <limits>
#include <new>
#include <utility>

namespace HarkenSearch::MediaFoundationAudio {
namespace {

struct AudioFile {
    ExtAudioFileRef ref = nullptr;

    ~AudioFile() {
        if (ref) ExtAudioFileDispose(ref);
    }
};

bool Fail(std::string* error, const std::string& detail) {
    if (error) *error = detail;
    return false;
}

bool IsDiskReadError(OSStatus status) {
    // AudioToolbox can return the File Manager ioErr or a POSIX I/O error.
    constexpr OSStatus kFileManagerIoError = -36;
    return status == kFileManagerIoError || status == EIO ||
           status == ENXIO || status == ENODEV;
}

bool Open(const std::string& path, AudioFile& file, std::string* error) {
    if (!CanDecodeExtension(path)) {
        return Fail(error, "media_foundation_extension_not_supported");
    }
    if (HasWmaExtension(path)) {
        return Fail(error, "audio_toolbox_wma_unsupported_on_macos");
    }

    if (path.find('\0') != std::string::npos) {
        return Fail(error, "audio_toolbox_invalid_path");
    }

    CFURLRef url = CFURLCreateFromFileSystemRepresentation(
        kCFAllocatorDefault, reinterpret_cast<const UInt8*>(path.data()), path.size(), false);
    if (!url) return Fail(error, "audio_toolbox_invalid_path");

    const OSStatus status = ExtAudioFileOpenURL(url, &file.ref);
    CFRelease(url);
    if (status != noErr) {
        if (IsDiskReadError(status)) FileReadGuard::NoteReadError();
        return Fail(error, "audio_toolbox_open_failed:" + std::to_string(status));
    }
    return true;
}

bool ReadFormat(const AudioFile& file, AudioStreamBasicDescription& format, std::string* error) {
    UInt32 size = sizeof(format);
    const OSStatus status = ExtAudioFileGetProperty(
        file.ref, kExtAudioFileProperty_FileDataFormat, &size, &format);
    if (status != noErr) {
        return Fail(error, "audio_toolbox_format_failed:" + std::to_string(status));
    }
    if (!std::isfinite(format.mSampleRate) || format.mSampleRate < 1 ||
        format.mSampleRate > std::numeric_limits<uint32_t>::max() || format.mChannelsPerFrame == 0) {
        return Fail(error, "audio_toolbox_invalid_format");
    }
    return true;
}

bool IsCancelled(const std::atomic<bool>* cancelFlag) {
    return cancelFlag && cancelFlag->load(std::memory_order_acquire);
}

constexpr UInt32 kFramesPerRead = 4096;

bool ConfigurePcm(const AudioFile& file,
                  const AudioStreamBasicDescription& sourceFormat,
                  AudioStreamBasicDescription& pcm,
                  std::string* error) {
    const UInt32 channels = sourceFormat.mChannelsPerFrame;
    if (channels > std::numeric_limits<UInt32>::max() / (sizeof(float) * kFramesPerRead)) {
        return Fail(error, "audio_toolbox_invalid_channel_count");
    }

    pcm.mSampleRate = sourceFormat.mSampleRate;
    pcm.mFormatID = kAudioFormatLinearPCM;
    pcm.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
    pcm.mBytesPerPacket = channels * sizeof(float);
    pcm.mFramesPerPacket = 1;
    pcm.mBytesPerFrame = pcm.mBytesPerPacket;
    pcm.mChannelsPerFrame = channels;
    pcm.mBitsPerChannel = sizeof(float) * 8;

    const OSStatus status = ExtAudioFileSetProperty(
        file.ref, kExtAudioFileProperty_ClientDataFormat, sizeof(pcm), &pcm);
    if (status != noErr) {
        return Fail(error, "audio_toolbox_pcm_format_failed:" + std::to_string(status));
    }
    return true;
}

OSStatus ReadPcm(const AudioFile& file, const AudioStreamBasicDescription& pcm,
                 UInt32& frames, void* output) {
    AudioBufferList buffers{
        1, {{pcm.mChannelsPerFrame, frames * pcm.mBytesPerFrame, output}}
    };
    const OSStatus status = ExtAudioFileRead(file.ref, &frames, &buffers);
    if (IsDiskReadError(status)) FileReadGuard::NoteReadError();
    else if (status == noErr && frames > 0) FileReadGuard::NoteProgress();
    return status;
}

} // namespace

bool Probe(const std::string& path,
           uint32_t& sampleRate,
           uint32_t& channels,
           uint64_t& totalFrames,
           float& durationSeconds,
           std::string* error) {
    sampleRate = 0;
    channels = 0;
    totalFrames = 0;
    durationSeconds = 0.0f;
    if (error) error->clear();

    AudioFile file;
    AudioStreamBasicDescription format{};
    if (!Open(path, file, error) || !ReadFormat(file, format, error)) return false;

    SInt64 frames = 0;
    UInt32 size = sizeof(frames);
    const OSStatus status = ExtAudioFileGetProperty(
        file.ref, kExtAudioFileProperty_FileLengthFrames, &size, &frames);
    if (status != noErr) {
        return Fail(error, "audio_toolbox_length_failed:" + std::to_string(status));
    }
    if (frames <= 0) return Fail(error, "audio_toolbox_empty_audio");

    sampleRate = static_cast<uint32_t>(format.mSampleRate);
    channels = format.mChannelsPerFrame;
    totalFrames = static_cast<uint64_t>(frames);
    durationSeconds = static_cast<float>(frames / format.mSampleRate);
    return true;
}

bool Decode(const std::string& path,
            DecodedAudioBuffer& out,
            std::string* error,
            const std::atomic<bool>* cancelFlag) {
    out = {};
    if (error) error->clear();
    if (IsCancelled(cancelFlag)) return Fail(error, "cancelled");

    AudioFile file;
    AudioStreamBasicDescription sourceFormat{};
    if (!Open(path, file, error) || !ReadFormat(file, sourceFormat, error)) return false;

    AudioStreamBasicDescription pcm{};
    if (!ConfigurePcm(file, sourceFormat, pcm, error)) return false;
    const UInt32 channels = pcm.mChannelsPerFrame;

    // Playback and spectrograms can stream. Callers of this API require
    // a complete PCM buffer, so bound both its size and allocation growth.
    constexpr size_t maxBufferedSamples = size_t{256} * 1024 * 1024 / sizeof(float);
    const size_t chunkSamples = static_cast<size_t>(kFramesPerRead) * channels;
    if (chunkSamples > maxBufferedSamples) {
        return Fail(error, "audio_toolbox_buffer_limit");
    }
    SInt64 reportedFrames = 0;
    UInt32 lengthSize = sizeof(reportedFrames);
    if (ExtAudioFileGetProperty(file.ref, kExtAudioFileProperty_FileLengthFrames,
                                &lengthSize, &reportedFrames) == noErr &&
        reportedFrames > static_cast<SInt64>(maxBufferedSamples / channels)) {
        return Fail(error, "audio_toolbox_buffer_limit");
    }

    std::vector<float> samples;
    try {
        std::vector<float> buffer(chunkSamples);
        while (!IsCancelled(cancelFlag)) {
            UInt32 frames = kFramesPerRead;
            const OSStatus status = ReadPcm(file, pcm, frames, buffer.data());
            if (status != noErr) {
                return Fail(error, "audio_toolbox_read_failed:" + std::to_string(status));
            }
            if (frames == 0) break;

            const size_t samplesRead = static_cast<size_t>(frames) * channels;
            if (samplesRead > maxBufferedSamples - samples.size()) {
                return Fail(error, "audio_toolbox_buffer_limit");
            }
            const size_t required = samples.size() + samplesRead;
            if (required > samples.capacity()) {
                const size_t growth = std::min(samples.capacity() * 2, maxBufferedSamples);
                samples.reserve(std::max(required, growth));
            }
            samples.insert(samples.end(), buffer.begin(), buffer.begin() + samplesRead);
        }
    } catch (const std::bad_alloc&) {
        return Fail(error, "audio_toolbox_buffer_allocation_failed");
    }
    if (IsCancelled(cancelFlag)) return Fail(error, "cancelled");
    if (samples.empty()) return Fail(error, "audio_toolbox_empty_audio");

    out.sampleRate = static_cast<uint32_t>(sourceFormat.mSampleRate);
    out.channels = channels;
    out.totalFrames = samples.size() / channels;
    out.durationSeconds = static_cast<float>(out.totalFrames / sourceFormat.mSampleRate);
    out.interleaved = std::move(samples);
    return true;
}

} // namespace HarkenSearch::MediaFoundationAudio

#if defined(HARKEN_MAC_AUDIO_STREAM)
namespace HarkenSearch::MediaFoundationAudio {
namespace {

struct StreamDecoder {
    ma_data_source_base base{};
    AudioFile file;
    AudioStreamBasicDescription pcm{};
    SInt64 length = 0;
};

StreamDecoder& StreamFromSource(ma_data_source* source) {
    return *reinterpret_cast<StreamDecoder*>(source);
}

ma_result StreamRead(ma_data_source* source, void* output, ma_uint64 count, ma_uint64* framesRead) {
    auto& stream = StreamFromSource(source);
    UInt32 frames = static_cast<UInt32>(std::min<ma_uint64>(count, kFramesPerRead));
    const OSStatus status = ReadPcm(stream.file, stream.pcm, frames, output);
    if (framesRead) *framesRead = status == noErr ? frames : 0;
    if (status != noErr) return MA_ERROR;
    return frames > 0 ? MA_SUCCESS : MA_AT_END;
}

ma_result StreamSeek(ma_data_source* source, ma_uint64 frame) {
    auto& stream = StreamFromSource(source);
    if (frame > static_cast<ma_uint64>(stream.length)) return MA_INVALID_ARGS;
    return ExtAudioFileSeek(stream.file.ref, static_cast<SInt64>(frame)) == noErr
        ? MA_SUCCESS : MA_ERROR;
}

ma_result StreamFormat(ma_data_source* source, ma_format* format, ma_uint32* channels,
                       ma_uint32* sampleRate, ma_channel* map, size_t capacity) {
    const auto& pcm = StreamFromSource(source).pcm;
    if (format) *format = ma_format_f32;
    if (channels) *channels = pcm.mChannelsPerFrame;
    if (sampleRate) *sampleRate = static_cast<ma_uint32>(pcm.mSampleRate);
    if (map) {
        ma_channel_map_init_standard(
            ma_standard_channel_map_default, map, capacity, pcm.mChannelsPerFrame);
    }
    return MA_SUCCESS;
}

ma_result StreamCursor(ma_data_source* source, ma_uint64* cursor) {
    SInt64 position = 0;
    if (ExtAudioFileTell(StreamFromSource(source).file.ref, &position) != noErr || position < 0) {
        return MA_ERROR;
    }
    if (cursor) *cursor = static_cast<ma_uint64>(position);
    return MA_SUCCESS;
}

ma_result StreamLength(ma_data_source* source, ma_uint64* length) {
    if (length) *length = static_cast<ma_uint64>(StreamFromSource(source).length);
    return MA_SUCCESS;
}

const ma_data_source_vtable kStreamVtable{
    StreamRead, StreamSeek, StreamFormat, StreamCursor, StreamLength, nullptr, 0
};

ma_result OpenStream(void*, const char* path, const ma_decoding_backend_config*,
                     const ma_allocation_callbacks*, ma_data_source** backend) {
    auto* stream = new (std::nothrow) StreamDecoder;
    if (!stream) return MA_OUT_OF_MEMORY;

    AudioStreamBasicDescription format{};
    UInt32 lengthSize = sizeof(stream->length);
    if (!Open(path, stream->file, nullptr) || !ReadFormat(stream->file, format, nullptr) ||
        format.mChannelsPerFrame > MA_MAX_CHANNELS ||
        !ConfigurePcm(stream->file, format, stream->pcm, nullptr) ||
        ExtAudioFileGetProperty(stream->file.ref, kExtAudioFileProperty_FileLengthFrames,
                                &lengthSize, &stream->length) != noErr ||
        stream->length <= 0) {
        delete stream;
        return MA_NO_BACKEND;
    }

    ma_data_source_config config = ma_data_source_config_init();
    config.vtable = &kStreamVtable;
    const ma_result result = ma_data_source_init(&config, &stream->base);
    if (result != MA_SUCCESS) {
        delete stream;
        return result;
    }
    *backend = &stream->base;
    return MA_SUCCESS;
}

void CloseStream(void*, ma_data_source* source, const ma_allocation_callbacks*) {
    auto& stream = StreamFromSource(source);
    ma_data_source_uninit(&stream.base);
    delete &stream;
}

ma_decoding_backend_vtable kBackend{nullptr, OpenStream, nullptr, nullptr, CloseStream};
ma_decoding_backend_vtable* kBackends[]{&kBackend};

} // namespace

bool ConfigureAudioToolboxStream(void* decoderConfig, const std::string& path) {
    const std::string ext = LowerExtension(path);
    if (ext != ".m4a" && ext != ".aac" && ext != ".mp4") return false;

    auto& config = *static_cast<ma_decoder_config*>(decoderConfig);
    config.ppCustomBackendVTables = kBackends;
    config.customBackendCount = 1;
    return true;
}

} // namespace HarkenSearch::MediaFoundationAudio
#endif
