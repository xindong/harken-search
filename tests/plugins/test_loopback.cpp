// Recording, selecting and exporting in Harken Loopback. With arguments it records a real device.
#include "Analysis.h"
#include "Capture.h"
#include "Export.h"
#include "SpectrogramColumnRenderer.h"
#include "platform/text_encoding.h"
#include "plugins/PluginHost.h"
#include "miniaudio.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <vector>

namespace {
using namespace harken::loopback;

void Check(bool condition, std::string_view message) {
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

AnalysisTile RenderLoopbackTile(const Clip& clip, Frame first, Frame step, Range rendered, bool spectrum, Frame peakStep) {
    static const auto* spectrogram = static_cast<const HkSpectrogram*>(harken::plugins::Capability({}, "harken.spectrogram/1"));
    return harken::loopback::RenderLoopbackTile(*spectrogram, clip, first, step, rendered, spectrum, peakStep);
}

std::vector<float> Samples(const Clip& clip) {
    std::vector<float> result(static_cast<size_t>(clip.Bounds().Size()) * 2);
    Check(clip.Read(clip.Bounds().begin, clip.Bounds().Size(), result.data()), "read clip");
    return result;
}

struct TestDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("harken-loopback-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    TestDirectory() { std::filesystem::create_directory(path); }
    ~TestDirectory() { std::error_code error; std::filesystem::remove_all(path, error); }
};

void CheckRolling(unsigned seconds) {
    History history;
    constexpr unsigned rate = 1000;
    const auto capacity = seconds * rate;
    Check(history.Begin(rate, seconds, {}), "start rolling history");
    std::vector<float> input((capacity + 3600) * 2);
    for (size_t frame = 0; frame < input.size() / 2; ++frame) {
        input[frame * 2] = static_cast<float>(frame) / 160000.0f;
        input[frame * 2 + 1] = -input[frame * 2] * 0.5f;
    }
    Check(history.Append(input.data(), capacity + 1000), "fill and wrap rolling history");
    auto display = history.View();
    Check(display.bounds.begin == 1000 && display.bounds.end == capacity + 1000 &&
          display.capacity == capacity && display.recording, "exact rolling window");
    Check(!display.columns.empty(), "waveform and spectrogram summary");
    Check(!history.Freeze({999, 1200}), "expired range is not padded");
    auto anchor = history.Freeze(display.bounds);
    Check(anchor.has_value(), "pin visible input");
    const auto whole = history.FreezeCurrent();
    Check(whole && whole->Bounds().begin == display.bounds.begin && whole->Bounds().end == display.bounds.end,
          "everything is what has been recorded, no more");
    Check(history.Append(input.data() + (capacity + 1000) * 2, 2600), "overwrite pinned input");
    const auto kept = Samples(*whole);
    Check(std::equal(kept.begin(), kept.end(), input.begin() + 2000), "everything stays in order across the wrap");
    auto selected = anchor->Slice({1250, 4350});
    Check(selected.has_value(), "a pinned range can cross a storage block");
    const auto captured = Samples(*selected);
    Check(std::equal(captured.begin(), captured.end(), input.begin() + 2500),
          "frozen samples survive overwrite without left/right swap");
    Check(history.Append(nullptr, 64), "append real silence to time axis");
    history.Stop();
    display = history.View();
    Check(!display.recording && display.bounds.Size() == capacity, "stop keeps chronological range");
    const auto last = history.Freeze({display.bounds.end - 64, display.bounds.end});
    Check(last && Samples(*last) == std::vector<float>(128, 0.0f), "silence is kept");
    Check(MapRollingSelection(1100, 2000, {1000, capacity + 1000}, capacity).Size() == 900,
          "select from the older side");
    Check(MapRollingSelection(1100, 300, {1000, capacity + 1000}, capacity).begin == 1000,
          "selection never joins newest and oldest across the write head");
    Check(MapRollingSelection(100, 250, {0, 100}, capacity).Size() == 0,
          "unwritten space does not become a clip");
}

void CheckDisk(const std::filesystem::path& root) {
    History history;
    const auto scratch = root / "continuous.pcm";
    Check(!history.Begin(48000, 0, root / "missing" / "continuation.pcm"), "fail closed on unavailable disk");
    Check(!history.Begin(48000, 4, {}) && !history.Begin(48000, 601, {}), "a loop has 5 to 600 seconds");
    Check(history.Begin(1000, 0, scratch), "start continuous history");
    History collision;
    Check(!collision.Begin(1000, 0, scratch), "never reopen an existing PCM file for writing");
    std::vector<float> input(2000, 0.25f);
    for (unsigned second = 0; second < 600; ++second) {
        input[0] = static_cast<float>(second) / 1000.0f;
        Check(history.Append(input.data(), 1000), "write bounded disk blocks");
    }
    const auto live = history.Freeze({1000, 1002});
    Check(live && Samples(*live)[0] == 0.001f, "continuous selection is readable before stopping");
    history.Stop();
    auto display = history.View();
    Check(display.bounds.Size() == 600000 && display.capacity == 0 && display.columns.size() <= 4096,
          "ten minutes, fixed preview memory");
    Check(std::filesystem::file_size(scratch) == 600000 * 2 * sizeof(float), "raw disk size");
    const auto early = history.Freeze({1000, 1002});
    const auto late = history.Freeze({599000, 599002});
    Check(early && Samples(*early)[0] == 0.001f && late && Samples(*late)[0] == 0.599f,
          "read early and late ranges from disk");
    Check(history.Begin(48000, 60, {}), "start another recording after stop");
    Check(Samples(*early)[0] == 0.001f, "reader keeps ownership of stopped capture");
}

uint32_t ReadWord(const std::vector<unsigned char>& bytes, size_t offset, size_t size) {
    uint32_t word = 0;
    for (size_t index = 0; index < size; ++index)
        word |= static_cast<uint32_t>(bytes.at(offset + index)) << (index * 8);
    return word;
}

std::vector<unsigned char> ReadWave(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), {}};
    Check(bytes.size() >= 44 && std::string_view(reinterpret_cast<const char*>(bytes.data()), 4) == "RIFF",
          "real WAV header");
    Check(ReadWord(bytes, 4, 4) + 8 == bytes.size(), "finalized RIFF size");
    Check(ReadWord(bytes, 20, 2) == 1 && ReadWord(bytes, 22, 2) == 2 &&
          ReadWord(bytes, 24, 4) == 48000 && ReadWord(bytes, 34, 2) == 24, "PCM stereo, 48 kHz, 24-bit");
    for (size_t offset = 12; offset + 8 <= bytes.size();) {
        const auto size = ReadWord(bytes, offset + 4, 4);
        if (std::string_view(reinterpret_cast<const char*>(bytes.data() + offset), 4) == "data") {
            Check(size % 6 == 0 && offset + 8 + size == bytes.size(), "data ends on a complete sample frame");
            return {bytes.begin() + offset + 8, bytes.end()};
        }
        offset += 8 + size + (size % 2);
    }
    Check(false, "missing data chunk");
    return {};
}

void CheckExport(const std::filesystem::path& root) {
    History history;
    Check(history.Begin(48000, 60, {}), "start native-rate source");
    constexpr float input[] = {0.5f, -0.5f, 0.0f, 0.0f, -0.25f, 0.25f, 0.0f, 0.5f, -1.0f, 0.0f};
    Check(history.Append(input, 5), "load stereo samples");
    const auto clip = history.Freeze({0, 5});
    Check(clip.has_value(), "selected input");
    const std::atomic_bool cancelled{true};
    const auto abandoned = ExportWave(*clip, root / "abandoned.wav", kMaxWavFrames, &cancelled);
    Check(abandoned.error == "cancelled" && abandoned.files.empty() &&
          !std::filesystem::exists(root / "abandoned.wav"), "superseded selection publishes no file");
    const auto joined = ExportWave(*clip, root / "capture.wav");
    const auto split = ExportWave(*clip, root / "split.wav", 2);
    Check(joined.files.size() == 1 && split.files.size() == 3, "split only at whole frames");
    const auto bytes = ReadWave(joined.files.front());
    const auto first = ReadWave(split.files[0]);
    const auto second = ReadWave(split.files[1]);
    const auto third = ReadWave(split.files[2]);
    std::vector<unsigned char> all = first;
    all.insert(all.end(), second.begin(), second.end());
    all.insert(all.end(), third.begin(), third.end());
    Check(all == bytes, "split WAVs concatenate byte for byte");

    // For listening it stays in one file, which Harken has to be able to read.
    const auto whole = ExportWave(*clip, root / "whole.wav", 2, nullptr, true);
    Check(whole.files.size() == 1, "one file past the limit: " + whole.error);
    ma_decoder decoder{};
    const auto config = ma_decoder_config_init(ma_format_s24, 2, kExportRate);
    Check(ma_decoder_init_file_w(whole.files.front().c_str(), &config, &decoder) == MA_SUCCESS, "Wave64 opens");
    ma_uint64 length = 0, read = 0;
    std::vector<unsigned char> decoded(bytes.size());
    Check(ma_decoder_get_length_in_pcm_frames(&decoder, &length) == MA_SUCCESS && length == clip->Bounds().Size() &&
          ma_decoder_read_pcm_frames(&decoder, decoded.data(), length, &read) == MA_SUCCESS && read == length &&
          decoded == bytes, "Wave64 holds the same samples as the WAV");
    ma_decoder_uninit(&decoder);
    const auto small = ExportWave(*clip, root / "small.wav", kMaxWavFrames, nullptr, true);
    Check(small.files.size() == 1 && ReadWave(small.files.front()) == bytes, "what fits stays an ordinary WAV");
    Check(bytes.size() == 30 && std::abs(static_cast<int>(ReadWord(bytes, 0, 3)) - 0x400000) <= 1 &&
          std::abs(static_cast<int>(ReadWord(bytes, 3, 3)) - 0xc00000) <= 1 &&
          ReadWord(bytes, 6, 3) == 0, "expected PCM within one LSB, and exact silence");
    Check(ExportWave(*clip, root / "capture.wav").files.empty(), "cannot replace previous sample");
    Check(ReadWave(root / "capture.wav") == bytes, "previous export unchanged");
    Check(ExportWave(*clip, root / "unavailable" / "capture.wav").files.empty(), "invalid output keeps input");
    history.Stop();
    Check(history.Begin(44100, 60, {}), "start native 44.1 kHz source");
    std::vector<float> mono(4410, 0.5f);
    Check(history.Append(mono.data(), mono.size(), 1), "load mono");
    auto converted = ExportWave(*history.Freeze({0, 4410}), root / "converted.wav", 4099);
    Check(converted.files.size() == 2, converted.error);
    const auto convertedFirst = ReadWave(converted.files[0]);
    const auto convertedLast = ReadWave(converted.files[1]);
    Check(convertedFirst.size() + convertedLast.size() == 4800 * 6, "resample once with exact duration");
    for (size_t offset = 0; offset < convertedFirst.size(); offset += 6)
        Check(ReadWord(convertedFirst, offset, 3) == ReadWord(convertedFirst, offset + 3, 3), "mono duplicates to stereo");
}

struct PlaybackFixture {
    unsigned seconds;
    Frame frame = 0;
};

void CheckAnalysis() {
    const Range full{0, 48000};
    const auto zoomed = ZoomLoopbackRange(full, full.end, 12000, 0.5, 3.0f);
    Check(zoomed.Size() < full.Size() && std::abs(static_cast<double>(zoomed.begin + zoomed.end) - 48000.0) <= 2,
          "zoom keeps time under the pointer");
    Check(ZoomLoopbackRange(zoomed, full.end, 12000, 0.5, 32).Size() == 12000, "zoom minimum");
    std::vector<Peak> pixels(100);
    for (int bar = 0; bar < 1000; ++bar)
        MarkPeak(pixels, bar * 0.1f, (bar + 1) * 0.1f, {{}, bar == 509 ? -0.9f : -0.1f, bar == 503 ? 0.8f : 0.1f});
    Check(pixels[50].low == -0.9f && pixels[50].high == 0.8f && pixels[49].high == 0.1f && pixels[51].low == -0.1f &&
          pixels[99].high == 0.1f, "every peak shows, in its own pixel");
    MarkPeak(pixels, -3.0f, 2.0f, {{}, -0.5f, 0.5f});
    MarkPeak(pixels, 98.0f, 120.0f, {{}, -0.5f, 0.5f});
    Check(pixels[1].high == 0.5f && pixels[2].high == 0.1f && pixels[97].high == 0.1f && pixels[99].high == 0.5f, "wide bars fill what they cover");

    History history;
    Check(history.Begin(48000, 60, {}), "start tone analysis");
    std::vector<float> stereo(48000 * 2);
    for (size_t frame = 0; frame < stereo.size() / 2; ++frame)
        stereo[frame * 2] = stereo[frame * 2 + 1] = 0.5f * std::sin(
            6.28318530718 * 900.0 * static_cast<double>(frame) / 48000.0);
    Check(history.Append(stereo.data(), 48000), "append known 900 Hz tone");
    const auto overview = history.View();
    Check(overview.columns.size() == 100 && overview.step == 480 && overview.columns.front().frames.Size() == 480,
          "the overview has a bar for every ten milliseconds");
    const auto snapshot = history.FreezeCurrent();
    Check(snapshot.has_value(), "analysis reads live PCM");
    const auto tile = RenderLoopbackTile(*snapshot, 8192, 128, {8192, 24576}, true, 128);
    Check(tile.height >= 512 && tile.peaks.size() == kAnalysisTileColumns, "native spectrum and waveform tile detail");
    const auto axis = SpectrogramFrequencyHzToReadableNorm(900.0f, 48000.0f);
    const auto row = static_cast<size_t>(std::lround((1.0f - axis) * (tile.height - 1)));
    const auto colored = (row * kAnalysisTileColumns + kAnalysisTileColumns / 2) * 4;
    Check(tile.pixels[colored] > 50 && tile.pixels[colored + 3] == 255, "tone follows the main spectrogram axis");
    const auto wave = RenderLoopbackTile(*snapshot, 8192, 128, {8192, 24576}, false, 128);
    Check(wave.pixels.empty() && wave.peaks.size() == tile.peaks.size(), "wave-only skips spectral work");
    const auto fine = RenderLoopbackTile(*snapshot, 8192, 128, {8200, 24576}, true, 64);
    Check(fine.pixels.size() == tile.pixels.size() && fine.peaks.size() == 2 * kAnalysisTileColumns &&
          fine.peaks.front().frames.begin == 8200 && fine.peaks.front().frames.end == 8256, "bars finer than the spectrogram");
    history.Stop();
    Check(history.Begin(192000, 60, {}), "start a high-rate source");
    stereo.assign(600000 * 2, 0.25f);
    Check(history.Append(stereo.data(), 600000), "more than is kept in memory at once");
    const auto wide = RenderLoopbackTile(*history.FreezeCurrent(), 0, 4096, {0, 4096 * kAnalysisTileColumns}, true, 4096);
    Check(wide.peaks.size() == kAnalysisTileColumns && wide.peaks.back().high == 0.25f, "the waveform is there at any rate");
    history.Stop();
    stereo.assign(600000 * 2, 0.0f);
    stereo[600012] = 0.25f;
    stereo[600021] = -0.75f;
    Check(history.Begin(48000, 60, {}) && history.Append(stereo.data(), 600000), "two clicks close to each other");
    const auto clicks = RenderLoopbackTile(*history.FreezeCurrent(), 300000, 4, {300000, 300512}, false, 4);
    Check(clicks.peaks.size() == kAnalysisTileColumns && clicks.peaks[1].high == 0.25f && clicks.peaks[2].low == -0.75f,
          "each of them has its own bar");
}

void PlayTones(ma_device* device, void* output, const void*, ma_uint32 frames) {
    auto& fixture = *static_cast<PlaybackFixture*>(device->pUserData);
    auto* samples = static_cast<float*>(output);
    for (size_t index = 0; index < frames; ++index) {
        const double time = static_cast<double>(fixture.frame++) / device->sampleRate;
        const bool active = (time >= 0.8 && time < 2.8) ||
            (fixture.seconds > 4 && time >= fixture.seconds - 3.1 && time < fixture.seconds - 0.8);
        samples[index * 2] = active ? 0.06f * std::sin(6.28318530718 * 503.0 * time) : 0.0f;
        samples[index * 2 + 1] = active ? 0.06f * std::sin(6.28318530718 * 901.0 * time) : 0.0f;
    }
}

double ToneLevel(const std::vector<float>& samples, unsigned rate, unsigned channel, double frequency) {
    double real = 0;
    double imaginary = 0;
    for (size_t index = 0; index < samples.size() / 2; ++index) {
        const auto phase = 6.28318530718 * frequency * index / rate;
        real += samples[index * 2 + channel] * std::cos(phase);
        imaginary += samples[index * 2 + channel] * std::sin(phase);
    }
    return 4.0 * std::hypot(real, imaginary) / samples.size();
}

void CheckTone(const History& history, unsigned rate, unsigned seconds, const std::filesystem::path& root) {
    const Frame start = static_cast<Frame>(rate) * seconds;
    const auto clip = history.Freeze({start, start + rate / 2});
    Check(clip.has_value(), "select half a second of actual loopback");
    const auto samples = Samples(*clip);
    const auto left = ToneLevel(samples, rate, 0, 503.0);
    const auto right = ToneLevel(samples, rate, 1, 901.0);
    const auto cross = ToneLevel(samples, rate, 1, 503.0);
    std::cout << "offset=" << seconds << ", left503=" << left << ", right901=" << right
              << ", right503=" << cross << std::endl;
    Check(left > 0.002 && right > 0.002 && cross < left * 0.2, "real stereo loopback matches the fixture");
    const auto wav = ExportWave(*clip, root / ("probe-" + std::to_string(seconds) + ".wav"));
    Check(wav.files.size() == 1 && ReadWave(wav.files.front()).size() == 144000,
          "actual capture exports a finalized half-second WAV");
}

void CheckWasapi(const std::string& endpoint, unsigned seconds, const std::filesystem::path& root) {
    using namespace std::chrono_literals;
    PlaybackFixture fixture{seconds};
    auto config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = 48000;
    config.pUserData = &fixture;
    config.dataCallback = PlayTones;
    config.wasapi.noAutoStreamRouting = MA_TRUE;
    ma_device_id id{};
    if (!endpoint.empty()) {
        const auto wide = Platform::TextEncoding::Utf8ToWideStrict(endpoint);
        Check(wide.size() < std::size(id.wasapi), "valid endpoint id");
        std::copy(wide.begin(), wide.end(), id.wasapi);
        config.playback.pDeviceID = &id;
    }
    constexpr auto backend = ma_backend_wasapi;
    ma_context context{};
    Check(ma_context_init(&backend, 1, nullptr, &context) == MA_SUCCESS, "open WASAPI context");
    ma_device playback{};
    Check(ma_device_init(&context, &config, &playback) == MA_SUCCESS, "open stereo fixture output");
    std::cout << "output=" << playback.playback.name << ", seconds=" << seconds << std::endl;
    Capture capture;
    Check(capture.Start({endpoint, seconds >= 120 ? 0u : 60u, root / "device.pcm"}), "start capture thread");
    for (unsigned attempt = 0; attempt < 200 && capture.Busy() && !capture.Audio().View().recording; ++attempt)
        std::this_thread::sleep_for(10ms);
    if (!capture.Audio().View().recording)
        std::cerr << "error=" << static_cast<int>(capture.Error()) << ", HRESULT=0x" << std::hex << capture.StatusCode() << '\n';
    Check(capture.Audio().View().recording, "capture endpoint is live");
    Check(ma_device_start(&playback) == MA_SUCCESS, "play the stereo fixture");
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    ma_device_stop(&playback);
    capture.Stop();
    for (unsigned attempt = 0; attempt < 100 && capture.Busy(); ++attempt) std::this_thread::sleep_for(10ms);
    ma_device_uninit(&playback);
    ma_context_uninit(&context);
    Check(!capture.Busy() && capture.Error() == CaptureError::None, "capture stopped cleanly");
    const auto timeline = capture.Audio().View();
    Check(timeline.bounds.Size() >= (seconds - 1) * timeline.rate &&
          timeline.bounds.Size() <= (seconds + 1) * timeline.rate, "duration includes silence");
    CheckTone(capture.Audio(), timeline.rate, 1, root);
    if (seconds > 4) CheckTone(capture.Audio(), timeline.rate, seconds - 2, root);
    std::cout << "WASAPI passed: source=" << (endpoint.empty() ? "default" : "explicit")
              << ", frames=" << timeline.bounds.Size() << ", rate=" << timeline.rate << '\n';
}
}

int main(int argc, char** argv) {
    if (argc > 1) {
        const auto endpoints = Capture::Endpoints();
        if (std::string_view(argv[1]) == "--devices") {
            for (size_t index = 0; index < endpoints.size(); ++index)
                std::cout << index << ": " << endpoints[index].name << '\n';
            return 0;
        }
        if (std::string_view(argv[1]) == "--capture" && argc == 4) {
            const bool defaultOutput = std::string_view(argv[2]) == "default";
            const auto index = defaultOutput ? 0UL : std::stoul(argv[2]);
            const auto seconds = std::stoul(argv[3]);
            Check((defaultOutput || index < endpoints.size()) && (seconds == 4 || seconds == 600),
                  "probe expects an endpoint and 4 or 600 seconds");
            TestDirectory fixture;
            CheckWasapi(defaultOutput ? std::string{} : endpoints[index].id, seconds, fixture.path);
            return 0;
        }
        return 2;
    }
    TestDirectory directory;
    CheckRolling(5);
    CheckRolling(60);
    CheckRolling(120);
    CheckDisk(directory.path);
    CheckExport(directory.path);
    CheckAnalysis();
    std::cout << "Loopback: 60/120s, frozen selections, 600s disk timeline, PCM24 and split WAVs passed\n";
}
