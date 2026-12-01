#include "clippackage/ClipPackage.h"
#include "clippackage/PackageWriter.h"
#include "clippackage/Timeline.h"
#include "platform/audio_decoding_backends.h"
#include <cmath>
#include <iostream>
#include <stdexcept>

using namespace harken::clippackage;
namespace {
void Check(bool condition, const char *message) {
    if (!condition)
        throw std::runtime_error(message);
}
// Opens the path the way playback, probing and waveform extraction do.
ma_result OpenThroughProductDecoder(const std::filesystem::path &path, ma_decoder &decoder) {
    auto config = ma_decoder_config_init(ma_format_f32, 0, 0);
    Platform::Audio::ApplyDecodingBackends(config);
#ifdef _WIN32
    return ma_decoder_init_file_w(path.c_str(), &config, &decoder);
#else
    return ma_decoder_init_file(path.c_str(), &config, &decoder);
#endif
}
void ComparePreview(const std::filesystem::path &path) {
    Archive archive(path);
    std::vector<uint8_t> encoded;
    Check(archive.Read(Preview, MaxResourceBytes, encoded), "Missing reference preview");
    ma_decoder actual{}, expected{};
    auto config = ma_decoder_config_init(ma_format_f32, 0, 0);
    Check(ma_decoder_init_memory(encoded.data(), encoded.size(), &config, &expected) == MA_SUCCESS,
          "Reference decoder failed");
    Check(OpenThroughProductDecoder(path, actual) == MA_SUCCESS, "Package playback backend failed");
    Check(actual.outputChannels == expected.outputChannels &&
              actual.outputSampleRate == expected.outputSampleRate,
          "Different preview format");
    std::vector<float> a(1024 * actual.outputChannels), b(a.size());
    ma_uint64 count = 0;
    for (;;) {
        ma_uint64 na = 0, nb = 0;
        ma_decoder_read_pcm_frames(&actual, a.data(), 1024, &na);
        ma_decoder_read_pcm_frames(&expected, b.data(), 1024, &nb);
        Check(na == nb && std::equal(a.begin(), a.begin() + na * actual.outputChannels, b.begin()),
              "Preview differs from embedded Ogg");
        count += na;
        if (!na)
            break;
    }
    Check(count > 0 && ma_decoder_seek_to_pcm_frame(&actual, count / 2) == MA_SUCCESS, "Preview not seekable");
    ma_decoder_uninit(&actual);
    ma_decoder_uninit(&expected);
    std::cout << "Preview " << count << " frames\n";
}
} // namespace
int main(int argc, char **argv) {
    try {
        if (argc < 3)
            return 2;
        const auto path = std::filesystem::u8path(argv[2]);
        const std::string mode = argv[1];
        if (mode == "invalid") {
            try {
                Archive archive(path);
            } catch (const std::runtime_error &) {
                return 0;
            }
            return 1;
        }
        if (mode == "preview-only") {
            ComparePreview(path);
            return 0;
        }
        if (mode == "unplayable") {
            // The source audio inside the package must never be decoded as if
            // the package itself were an audio stream of another format.
            ma_decoder decoder{};
            Check(OpenThroughProductDecoder(path, decoder) != MA_SUCCESS,
                  "A package without a mix preview must not be playable");
            return 0;
        }
        if (mode == "pack" || mode == "pack-layers") {
            std::vector<std::string> names;
            PackOutcome outcome;
            if (mode == "pack") {
                std::vector<PackSource> sources;
                for (int i = 3; i < argc; ++i) {
                    const auto file = std::filesystem::u8path(argv[i]);
                    sources.push_back({file, file.stem().u8string()});
                    names.push_back(sources.back().name);
                }
                outcome = PackFiles(path, "Packed", sources);
            } else {
                // Two layers share a name and their audio, the third differs.
                std::vector<float> tone(4800 * 2), other(2400 * 2);
                for (size_t i = 0; i < tone.size(); ++i)
                    tone[i] = .5f * std::sin(float(i / 2) * .05f);
                for (size_t i = 0; i < other.size(); ++i)
                    other[i] = .25f * std::sin(float(i / 2) * .2f);
                names = {u8"低音 <1>", u8"低音 <1>", "High"};
                outcome = WritePackage(path, u8"分层 & \"测试\"", 48000,
                                       {{names[0], tone}, {names[1], tone}, {names[2], other}});
            }
            Check(outcome.result == PackResult::Ok, "Packing failed");
            const auto packed = ReadTimeline(path);
            Check(packed.hasPreview && !packed.incomplete && packed.tracks.size() == names.size(),
                  "Packed tracks lost");
            for (size_t i = 0; i < names.size(); ++i) {
                const auto &track = packed.tracks[i];
                Check(track.name == names[i] && track.events.size() == 1, "Packed track differs");
                const auto &event = track.events[0];
                Check(event.start == 0 && event.duration > 0 && event.name == names[i] &&
                          !event.sourceResource.empty() && event.canRender,
                      "Packed event differs");
                std::cout << "Track " << i << " " << event.duration << " " << event.sourceRate << " "
                          << event.sourceStart << "\n";
            }
            ComparePreview(path);
            return 0;
        }
        auto t = ReadTimeline(path);
        if (mode == "solo" && argc == 5) {
            const auto &track = t.tracks.at(std::stoul(argv[3]));
            return !RenderSolo(path, track, t.duration, std::filesystem::u8path(argv[4]));
        }
        if (mode == "drag" && argc == 6) {
            const auto &event = t.tracks.at(std::stoul(argv[3])).events.at(std::stoul(argv[4]));
            return ExtractOriginalWave(path, event.sourceResource, std::filesystem::u8path(argv[5])).empty();
        }
        if (mode == "layout-only")
            Check(!t.hasPreview, "Unexpected preview");
        else
            ComparePreview(path);
        Check(t.tracks.size() == 2 && t.tracks[0].name == "Layer A" && t.tracks[1].events.empty(),
              "Track order or empty track lost");
        const auto &e = t.tracks[0].events.at(0);
        const auto &wave = e.waveform;
        Check(std::abs(e.start - .125) < 1e-8 && std::abs(e.duration - .1) < 1e-8 && wave.ok &&
                  wave.decodedFrames == 1600 && wave.sampleRate == 16000 &&
                  wave.minPeaks.size() == wave.peaks.size(),
              "Incorrect source envelope or timing");
        Check(wave.minPeaks.front() < -.4f && wave.peaks.front() > .4f, "Envelope lost polarity");
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
