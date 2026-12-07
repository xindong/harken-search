#include "clippackage/ClipPackage.h"
#include "clippackage/PackageWriter.h"
#include "clippackage/Timeline.h"
#include "platform/audio_decoding_backends.h"
#include <cmath>
#include <fstream>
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
void WriteSilentWave(const std::filesystem::path &path, uint32_t rate, uint64_t frames) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    Check(out.good(), "Could not create the test wave");
    const uint32_t dataBytes = static_cast<uint32_t>(frames * 2 * 2);
    const uint16_t channels = 2, bits = 16, blockAlign = channels * bits / 8;
    out.write("RIFF", 4);
    const uint32_t riffSize = 36 + dataBytes;
    out.write(reinterpret_cast<const char *>(&riffSize), 4);
    out.write("WAVEfmt ", 8);
    const uint32_t fmtSize = 16;
    const uint16_t format = 1;
    out.write(reinterpret_cast<const char *>(&fmtSize), 4);
    out.write(reinterpret_cast<const char *>(&format), 2);
    out.write(reinterpret_cast<const char *>(&channels), 2);
    out.write(reinterpret_cast<const char *>(&rate), 4);
    const uint32_t byteRate = rate * blockAlign;
    out.write(reinterpret_cast<const char *>(&byteRate), 4);
    out.write(reinterpret_cast<const char *>(&blockAlign), 2);
    out.write(reinterpret_cast<const char *>(&bits), 2);
    out.write("data", 4);
    out.write(reinterpret_cast<const char *>(&dataBytes), 4);
    std::vector<char> silence(static_cast<size_t>(dataBytes), 0);
    out.write(silence.data(), static_cast<std::streamsize>(silence.size()));
    out.close();
    Check(!out.fail(), "Could not write the test wave");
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
        if (mode == "pack-arranged") {
            const std::vector<float> sound(4800 * 2, .125f);
            const std::vector<PackTrack> tracks{
                {"Attack", {{"Hit", sound}, {"Second", sound, 24000}}},
                {"Tail", {{"Tail", sound, 15360}}}
            };
            Check(WriteArrangement(path, "Arrangement", 48000, tracks).result == PackResult::Ok,
                  "Arranged package failed");
            Check(WriteArrangement(path, "Another", 48000, tracks).result == PackResult::DestinationExists,
                  "Existing arrangement was overwritten");
            const auto packed = ReadTimeline(path);
            Check(packed.hasPreview && !packed.incomplete && packed.tracks.size() == 2,
                  "Arranged track count differs");
            Check(packed.tracks[0].events.size() == 2 && packed.tracks[1].events.size() == 1,
                  "Multiple clips per track were not kept");
            Check(std::abs(packed.tracks[0].events[1].start - .5) < 1e-8 &&
                  std::abs(packed.tracks[1].events[0].start - .32) < 1e-8 &&
                  std::abs(packed.duration - .6) < 1e-7, "Timeline positions or total length differ");
            ComparePreview(path);
            return 0;
        }
        if (mode == "pack-draft-fixture" && argc == 6) {
            DraftContent draft{u8"打击音", {
                {"Attack", {{1, argv[3], "Attack", 0, 0, 420000, 540000, 5000, 40000, 0}}},
                {"Body", {{2, argv[4], "Body", 120000, 65000, 380000, 565000, 15000, 60000, -3}}},
                {"Tail", {{3, argv[5], "Tail", 320000, 80000, 780000, 980000, 20000, 180000, -6}}}
            }};
            Check(PackDraft(path, draft).result == PackResult::Ok, "Draft export failed");
            const auto packed = ReadTimeline(path);
            Check(packed.tracks.size() == 3 && !packed.incomplete && packed.hasPreview,
                  "Incomplete exported draft");
            for (size_t track = 0; track < draft.tracks.size(); ++track) {
                Check(packed.tracks[track].events.size() == 1, "Lost a clip");
                const auto& actual = packed.tracks[track].events[0];
                const auto& expected = draft.tracks[track].clips[0];
                Check(std::abs(actual.start - double(expected.start) / DraftSecond) < 1.0 / 48000 &&
                      std::abs(actual.duration - double(expected.length) / DraftSecond) < 1.0 / 48000,
                      "Wrong source length or timeline placement");
            }
            Check(std::abs(packed.duration - 1.10) < 1.0 / 48000, "Wrong total duration");
            auto mix = path;
            mix.replace_extension(".mix.wav");
            auto solo = path;
            solo.replace_extension(".solo.wav");
            Check(WriteDraftPreview(mix, draft), "Mix audition failed");
            draft.tracks[2].solo = true;
            Check(WriteDraftPreview(solo, draft), "Solo audition failed");
            draft.tracks[2].muted = true;
            auto silence = path;
            silence.replace_extension(".muted.wav");
            Check(WriteDraftPreview(silence, draft), "Muted audition failed");
            auto secondExport = path;
            secondExport.replace_extension(".fixed.clippackage");
            Check(PackDraft(secondExport, draft, {}, 48000).result == PackResult::Ok, "Muted track export failed");
            Check(ReadTimeline(secondExport).tracks.size() == 3, "Audition switches affected export");
            // Folders flatten into the package: the empty folder adds no track,
            // and a muted folder still exports its branch.
            auto foldered = draft;
            for (auto& track : foldered.tracks) {
                track.depth = 1;
                track.solo = track.muted = false;
            }
            foldered.tracks[2].clips[0].fadeOutShape = FadeShape::SCurve;
            foldered.tracks[0].clips[0].fadeInShape = FadeShape::Exponential;
            DraftTrack folder{u8"素材组", {}};
            folder.muted = true;
            foldered.tracks.insert(foldered.tracks.begin(), folder);
            Check(DraftAudibleTracks(foldered) == std::vector<bool>({false, false, false, false}),
                  "Muted folder left a child audible");
            auto folderExport = path;
            folderExport.replace_extension(".folder.clippackage");
            Check(PackDraft(folderExport, foldered, {}, 48000).result == PackResult::Ok, "Folder export failed");
            const auto flattened = ReadTimeline(folderExport);
            Check(flattened.tracks.size() == 3 && flattened.tracks[0].name == "Attack" &&
                  flattened.tracks[2].name == "Tail", "Folder export lost or added tracks");
            Check(std::abs(flattened.duration - 1.10) < 1.0 / 48000, "Folder export moved clips");
            ComparePreview(path);
            return 0;
        }
        if (mode == "adjacent-split") {
            // Two halves of one clip must round to touching boundaries, not to
            // overlapping ones (481 frames followed by a start at frame 480).
            std::filesystem::remove(path);
            auto source = path;
            source += ".source.wav";
            WriteSilentWave(source, 48000, 48000);
            DraftContent draft{u8"相邻片段", {{u8"分割", {
                {1, source.u8string(), "A", 0, 10010, 10010, 48000, 0, 0, 0},
                {2, source.u8string(), "B", 10010, 10010, 10010, 48000, 0, 0, 0}
            }}}};
            const auto outcome = PackDraft(path, draft);
            Check(outcome.result == PackResult::Ok, "Adjacent clips failed to export");
            const auto packed = ReadTimeline(path);
            Check(!packed.incomplete && packed.tracks.size() == 1 &&
                      packed.tracks[0].events.size() == 2, "Adjacent split lost a clip");
            const auto &first = packed.tracks[0].events[0];
            const auto &second = packed.tracks[0].events[1];
            Check(std::abs((first.start + first.duration) - second.start) <= 1.0 / 48000,
                  "Split halves are not adjacent");
            std::filesystem::remove(source);
            std::cout << "Adjacent split " << first.duration << " + " << second.duration << "\n";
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
