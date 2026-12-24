#include "../MediaFoundationAudioDecoder.h"

#include <AudioToolbox/AudioToolbox.h>
#include <CoreFoundation/CoreFoundation.h>

#include <limits>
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

    constexpr UInt32 framesPerRead = 4096;
    const UInt32 channels = sourceFormat.mChannelsPerFrame;
    if (channels > std::numeric_limits<UInt32>::max() / (sizeof(float) * framesPerRead)) {
        return Fail(error, "audio_toolbox_invalid_channel_count");
    }

    AudioStreamBasicDescription pcm{};
    pcm.mSampleRate = sourceFormat.mSampleRate;
    pcm.mFormatID = kAudioFormatLinearPCM;
    pcm.mFormatFlags = kAudioFormatFlagsNativeFloatPacked;
    pcm.mBytesPerPacket = channels * sizeof(float);
    pcm.mFramesPerPacket = 1;
    pcm.mBytesPerFrame = pcm.mBytesPerPacket;
    pcm.mChannelsPerFrame = channels;
    pcm.mBitsPerChannel = sizeof(float) * 8;

    OSStatus status = ExtAudioFileSetProperty(
        file.ref, kExtAudioFileProperty_ClientDataFormat, sizeof(pcm), &pcm);
    if (status != noErr) {
        return Fail(error, "audio_toolbox_pcm_format_failed:" + std::to_string(status));
    }

    std::vector<float> samples;
    std::vector<float> buffer(static_cast<size_t>(framesPerRead) * channels);
    while (!IsCancelled(cancelFlag)) {
        UInt32 frames = framesPerRead;
        AudioBufferList buffers{1, {{channels, framesPerRead * pcm.mBytesPerFrame, buffer.data()}}};
        status = ExtAudioFileRead(file.ref, &frames, &buffers);
        if (status != noErr) {
            return Fail(error, "audio_toolbox_read_failed:" + std::to_string(status));
        }
        if (frames == 0) break;
        samples.insert(samples.end(), buffer.begin(),
                       buffer.begin() + static_cast<size_t>(frames) * channels);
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
