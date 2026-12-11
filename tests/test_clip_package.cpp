#include "clippackage/ClipPackage.h"
#include "clippackage/PackageWriter.h"
#include "clippackage/Timeline.h"
#include "clippackage/Draft.h"
#include "platform/audio_decoding_backends.h"
#include <cmath>
#include <fstream>
#include <iostream>
#include <iterator>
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
        if (mode == "reaper-media-rates") {
            const auto source = path / "source-44.wav";
            const auto high = path / "source-96.wav";
            std::filesystem::create_directories(path);
            WriteSilentWave(source, 44100, 44100);
            WriteSilentWave(high, 96000, 96000);
            DraftContent original{"Rates", {
                {"Attack", {{1, source.u8string(), "A", 200000, 100000, 450000, 1000000, 20000, 30000, -3}}},
                {"Body", {{2, source.u8string(), "B", 0, 0, 1000000, 1000000},
                          {3, high.u8string(), "C", 1100000, 0, 1000000, 1000000}}}
            }};
            for (const auto rate : {48000u, 0u}) {
                auto content = original;
                const auto dest = path / (rate ? "fixed" : "highest");
                std::filesystem::create_directories(dest);
                std::vector<std::filesystem::path> media;
                Check(PrepareReaperMedia(content, dest, media, {}, rate).result == PackResult::Ok,
                      "Could not prepare REAPER source files");
                for (const auto& track : content.tracks)
                    for (const auto& clip : track.clips) {
                        ma_decoder decoder{};
                        Check(OpenThroughProductDecoder(std::filesystem::u8path(clip.path), decoder) == MA_SUCCESS,
                              "Prepared source cannot be decoded");
                        ma_uint64 frames = 0;
                        const auto actualRate = decoder.outputSampleRate;
                        const auto channels = decoder.outputChannels;
                        ma_decoder_get_length_in_pcm_frames(&decoder, &frames);
                        ma_decoder_uninit(&decoder);
                        Check(actualRate == (rate ? rate : 96000u) && channels == 2 &&
                                  frames == actualRate, "Prepared media rate, channels or full length differs");
                    }
                const auto& clip = content.tracks[0].clips[0];
                Check(clip.path == content.tracks[1].clips[0].path && clip.start == 200000 &&
                          clip.sourceIn == 100000 && clip.length == 450000 && clip.fadeIn == 20000 &&
                          clip.fadeOut == 30000 && clip.gainDb == -3, "Preparation changed editable properties");
                Check(media.size() == (rate ? 2u : 1u), "Shared or same-rate media was unnecessarily converted");
                Check(SaveDraft(dest / "arrangement.harkenreaper", content), "Could not save REAPER transfer");
                const auto reopened = LoadDraft(dest / "arrangement.harkenreaper");
                Check(reopened && reopened->tracks[0].clips[0].path == clip.path, "Transfer lost converted path");
            }
            Check(ProbeDraftSource(source) == 1000000 && ProbeDraftSource(high) == 1000000,
                  "Preparation modified a source file");
            std::cout << "REAPER media: 48000 and 96000 Hz\n";
            return 0;
        }
        if (mode == "vorbis-draft" && argc == 4) {
            const auto source = std::filesystem::u8path(argv[3]);
            const auto length = ProbeDraftSource(source);
            Check(length > 0, "Playable Vorbis source rejected during placement");
            Draft draft;
            Check(draft.AddTrack("First") && draft.AddTrack("Destination"), "Could not create tracks");
            constexpr DraftTime start = 250000;
            Check(draft.Add({{source.u8string(), "Vorbis", length}}, start, 1),
                  "Could not place Vorbis at the drop time");
            auto clip = draft.Content().tracks.at(1).clips.at(0);
            Check(clip.length == length, "Vorbis clip length differs from probe");
            auto preview = path;
            preview += ".wav";
            std::filesystem::remove(preview);
            Check(WriteDraftPreview(preview, draft.Content()), "Full Vorbis clip could not be auditioned");
            clip.sourceIn = length / 4;
            clip.length = length / 2;
            Check(draft.Replace(clip.id, clip), "Could not trim Vorbis clip");
            std::filesystem::remove(path);
            Check(PackDraft(path, draft.Content()).result == PackResult::Ok,
                  "Trimmed Vorbis clip could not be exported");
            const auto packed = ReadTimeline(path);
            Check(!packed.incomplete && packed.tracks.size() == 1 && packed.tracks[0].events.size() == 1 &&
                      std::abs(packed.tracks[0].events[0].start - double(start) / DraftSecond) < 1e-4 &&
                      std::abs(packed.tracks[0].events[0].duration - double(clip.length) / DraftSecond) < 1e-4,
                  "Exported Vorbis clip timing differs from placement");
            std::cout << "Vorbis source length: " << length << " us\n";
            return 0;
        }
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
        if (mode == "package-roundtrip") {
            // A package stays a plain clip package: reopening it restores the
            // tracks, positions and audio from its own arrangement, with no
            // extra Harken member inside.
            std::filesystem::remove(path);
            auto media = path;
            media += ".media";
            std::error_code ignored;
            std::filesystem::remove_all(media, ignored);
            auto sourceA = path;
            sourceA += ".a.wav";
            auto sourceB = path;
            sourceB += ".b.wav";
            WriteSilentWave(sourceA, 48000, 48000);
            WriteSilentWave(sourceB, 48000, 48000);

            DraftContent draft{u8"往返", {}};
            DraftTrack lane{u8"打击", {}};
            DraftClip first;
            first.id = 1;
            first.path = sourceA.u8string();
            first.name = "Attack";
            first.start = 0;
            first.sourceIn = 4800;
            first.length = 14400;
            first.sourceLength = 48000;
            first.fadeIn = 960;
            first.fadeOut = 1920;
            first.gainDb = -3.5;
            lane.clips.push_back(first);
            draft.tracks.push_back(lane);

            DraftTrack other{u8"主体", {}};
            DraftClip second = first;
            second.id = 2;
            second.path = sourceB.u8string();
            second.name = "Body";
            second.start = 7200;
            second.sourceIn = 0;
            second.length = 9600;
            second.fadeIn = 0;
            second.fadeOut = 0;
            other.clips.push_back(second);
            draft.tracks.push_back(other);

            Check(PackDraft(path, draft).result == PackResult::Ok, "Package export failed");
            std::ifstream raw(path, std::ios::binary);
            const std::string bytes((std::istreambuf_iterator<char>(raw)), std::istreambuf_iterator<char>());
            Check(bytes.find("Harken/draft") == std::string::npos,
                  "Package must not carry a Harken-only member");

            std::string error;
            const auto reopened = ReadDraftFromPackage(path, media, &error);
            Check(reopened.has_value(), ("Cannot reopen the package: " + error).c_str());
            Check(reopened->tracks.size() == 2, "Track count changed on reopen");
            const auto& clip = reopened->tracks[0].clips.at(0);
            Check(clip.name == "Attack", "Clip name lost on reopen");
            // Positions are stored as sample frames, so they come back within a
            // frame or two of the draft's microsecond values.
            Check(clip.start == 0 && std::abs(clip.length - 14400) <= 480,
                  "Clip position or length changed on reopen");
            Check(clip.sourceIn == 0 && clip.fadeIn == 0 && clip.fadeOut == 0,
                  "Baked fades must not be reapplied on reopen");
            Check(clip.sourceLength > 0 &&
                      std::filesystem::is_regular_file(std::filesystem::u8path(clip.path)),
                  "Reopened clip has no playable audio");
            Check(std::abs(reopened->tracks[1].clips.at(0).start - 7200) <= 100,
                  "Second track moved on reopen");

            auto again = path;
            again += ".again.clippackage";
            std::filesystem::remove(again);
            Check(PackDraft(again, *reopened).result == PackResult::Ok,
                  "Re-export of a reopened package failed");
            Check(std::filesystem::file_size(again) > 0, "Re-exported package is empty");
            std::cout << "Round trip " << clip.length << " frames\n";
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
        if (mode == "write-back") {
            // A new export still refuses an existing file. Writing the open
            // package back is allowed, and reopening that same file shows the edit.
            auto source = path;
            source += ".source.wav";
            WriteSilentWave(source, 48000, 48000);
            DraftContent draft{"Write back", {{"Lane", {
                {1, source.u8string(), "Before", 0, 0, 24000, 48000, 0, 0, 0}
            }}}};
            std::filesystem::remove(path);
            Check(PackDraft(path, draft).result == PackResult::Ok, "First package failed");
            const auto opened = ReadPackageStamp(path);
            Check(opened.has_value(), "Could not identify the open package");
            draft.tracks[0].clips[0].name = "After";
            draft.tracks[0].clips[0].length = 12000;
            draft.tracks[0].clips[0].sourceIn = 4000;
            draft.tracks[0].clips[0].fadeIn = 2000;
            draft.tracks[0].clips[0].gainDb = -3;
            draft.tracks[0].color = 0xa06020;
            Check(PackDraft(path, draft).result == PackResult::DestinationExists,
                  "A new export replaced an existing package");
            auto missingPackage = path;
            missingPackage += ".missing.clippackage";
            std::filesystem::remove(missingPackage);
            Check(PackDraft(missingPackage, draft, {}, 0, opened).result == PackResult::WriteFailed &&
                      !std::filesystem::exists(missingPackage),
                  "Write-back recreated a package that no longer exists");
            auto directoryAtPackagePath = path;
            directoryAtPackagePath += ".directory.clippackage";
            std::filesystem::create_directory(directoryAtPackagePath);
            Check(PackDraft(directoryAtPackagePath, draft, {}, 0, opened).result == PackResult::WriteFailed &&
                      std::filesystem::is_directory(directoryAtPackagePath),
                  "Write-back moved a directory out of the package path");
            std::filesystem::remove(directoryAtPackagePath);
            auto stale = opened;
            ++stale->bytes;
            Check(PackDraft(path, draft, {}, 0, stale).result == PackResult::WriteFailed &&
                      ReadPackageStamp(path) == opened,
                  "Write-back replaced a package that changed after opening");
            Check(PackDraft(path, draft, [] { return true; }, 0, opened).result == PackResult::Cancelled &&
                      ReadPackageStamp(path) == opened,
                  "Cancelled write-back changed the open package");
            const auto saved = PackDraft(path, draft, {}, 0, opened);
            Check(saved.result == PackResult::Ok && saved.writtenStamp &&
                      saved.writtenStamp == ReadPackageStamp(path),
                  "Writing the open package back failed");
            auto media = path;
            media += ".media";
            std::filesystem::remove_all(media);
            std::filesystem::remove(source);
            const auto reopened = ReadDraftFromPackage(path, media);
            Check(reopened && reopened->tracks.size() == 1 && reopened->tracks[0].color == 0xa06020 &&
                      reopened->tracks[0].clips.at(0).name == "After" &&
                      reopened->tracks[0].clips[0].length == 12000 &&
                      reopened->tracks[0].clips[0].sourceIn == 4000 &&
                      reopened->tracks[0].clips[0].sourceLength == 48000 &&
                      reopened->tracks[0].clips[0].fadeIn == 2000 &&
                      reopened->tracks[0].clips[0].gainDb == -3,
                  "Reopening the same package lost the editable arrangement");
            const auto layout = ReadTimeline(path);
            Check(layout.hasPreview && !layout.incomplete && layout.tracks.size() == 1 &&
                      layout.tracks[0].events.at(0).name == "After",
                  "Writing back the editor state changed the standard preview or DAW layout");
            ma_decoder decoder{};
            Check(OpenThroughProductDecoder(path, decoder) == MA_SUCCESS,
                  "Write-back package could not be opened by the playback decoder");
            ma_uint64 previewFrames = 0;
            ma_decoder_get_length_in_pcm_frames(&decoder, &previewFrames);
            ma_decoder_uninit(&decoder);
            Check(previewFrames > 0, "Write-back package had no playback frames");
            DraftContent empty{"Empty", {{"Lane", {}}}};
            Check(PackDraft(path, empty, {}, 0, saved.writtenStamp).result == PackResult::Ok &&
                      PackDraft(missingPackage, empty).result == PackResult::NoSources,
                  "An open package cannot save an empty edit, or a new empty export was allowed");
            const auto emptyReopen = ReadDraftFromPackage(path, media);
            Check(emptyReopen && emptyReopen->tracks.size() == 1 && emptyReopen->tracks[0].clips.empty(),
                  "Reopening the same package lost the empty edit");
            std::filesystem::remove_all(media);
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
