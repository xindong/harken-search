#include "PackageWriter.h"

#include "ClipPackage.h"
#include "Timeline.h"

#include "../../thirdparty/miniaudio.h"
#include "../platform/audio_decoding_backends.h"
#include "../platform/filesystem.h"

#define XXH_INLINE_ALL
#include "../../thirdparty/xxhash.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <system_error>

namespace harken::clippackage {
namespace {

namespace fs = std::filesystem;

// A package stores where each event starts in its source as a number tied to
// the identity of the package. This writer does not derive that number. It
// reuses the identity and timeline range of one package exported by Nuendo,
// together with the number that package stores for events playing from the
// first source frame. Every package written here therefore shares one identity.
constexpr uint32_t kIdentity[4] = {2627320771u, 2387234266u, 3098878047u, 1918422654u};
constexpr char kSourceStartAtFirstFrame[] = "-1537951349";
constexpr char kRangePpqEnd[] = "15951.940000000000509317032992839813232421875";
constexpr char kRangeBarsEnd[] = "8";
constexpr char kRangeSecondsEnd[] = "16.61660416666666861829071422107517719268798828125";

constexpr char kContainerHeader[] = "Steinberg Resource File\r\n";
constexpr uint32_t kEntryDirectory = 9, kEntryStored = 10;
constexpr uint32_t kMinRate = 8000, kMaxRate = 192000;
constexpr size_t kWaveHeaderBytes = 44, kBytesPerFrame = 6;
constexpr size_t kMaxLayerFrames = (MaxResourceBytes - kWaveHeaderBytes) / kBytesPerFrame;
// All layers are held decoded while the package is written.
constexpr size_t kMaxPackageFrames = kMaxLayerFrames * 4;
constexpr size_t kMaxNameBytes = 80;
constexpr size_t kEditLayoutLimit = 8 * 1024 * 1024;
constexpr char kEditDirectory[] = "HarkenEdit";
constexpr char kEditLayout[] = "HarkenEdit/arrangement.xml";

bool Cancelled(const std::function<bool()> &cancelled) { return cancelled && cancelled(); }

void Put32(std::string &out, uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8)
        out.push_back(static_cast<char>(value >> shift));
}
void Put16(std::string &out, uint16_t value) {
    out.push_back(static_cast<char>(value));
    out.push_back(static_cast<char>(value >> 8));
}
void Put64(std::string &out, uint64_t value) {
    Put32(out, static_cast<uint32_t>(value));
    Put32(out, static_cast<uint32_t>(value >> 32));
}

// 24-bit PCM WAVE file holding the interleaved stereo samples.
std::string EncodeWave(const std::vector<float> &stereo, uint32_t rate) {
    const size_t dataBytes = stereo.size() * 3;
    std::string out;
    out.reserve(kWaveHeaderBytes + dataBytes);
    out += "RIFF";
    Put32(out, static_cast<uint32_t>(36 + dataBytes));
    out += "WAVEfmt ";
    Put32(out, 16);
    Put16(out, 1);
    Put16(out, 2);
    Put32(out, rate);
    Put32(out, rate * kBytesPerFrame);
    Put16(out, kBytesPerFrame);
    Put16(out, 24);
    out += "data";
    Put32(out, static_cast<uint32_t>(dataBytes));
    for (float sample : stereo) {
        const double scaled = std::isfinite(sample) ? std::round(double(sample) * 8388608.0) : 0.0;
        const int32_t value = static_cast<int32_t>(std::clamp(scaled, -8388608.0, 8388607.0));
        out.push_back(static_cast<char>(value));
        out.push_back(static_cast<char>(value >> 8));
        out.push_back(static_cast<char>(value >> 16));
    }
    return out;
}

std::string Escape(const std::string &text) {
    std::string out;
    for (unsigned char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        default: out.push_back(c < 0x20 ? ' ' : static_cast<char>(c));
        }
    }
    return out;
}

// File-name form of a track name: no path or reserved characters, bounded in
// length without splitting a UTF-8 sequence.
std::string MemberStem(const std::string &name) {
    std::string stem;
    for (unsigned char c : name)
        stem.push_back(c < 0x20 || std::strchr("<>:\"/\\|?*", c) ? '_' : static_cast<char>(c));
    if (stem.size() > kMaxNameBytes) {
        size_t cut = kMaxNameBytes;
        while (cut > 0 && (static_cast<unsigned char>(stem[cut]) & 0xC0) == 0x80)
            --cut;
        stem.resize(cut);
    }
    while (!stem.empty() && (stem.back() == ' ' || stem.back() == '.'))
        stem.pop_back();
    const size_t first = stem.find_first_not_of(' ');
    stem = first == std::string::npos ? std::string() : stem.substr(first);
    return stem.empty() ? "Clip" : stem;
}

std::string Number(double value) {
    char text[40];
    std::snprintf(text, sizeof(text), "%.17g", value);
    return text;
}

struct Member {
    std::string name;
    std::string bytes;
};

struct TrackView {
    std::string name;
    std::vector<const PackLayer*> clips;
};

std::string LayoutXml(const std::string &title, uint32_t rate, size_t totalFrames,
                      const std::vector<TrackView> &tracks, const std::vector<size_t> &memberOf,
                      const std::vector<Member> &members, bool arrangement) {
    char identity[33];
    std::snprintf(identity, sizeof(identity), "%08X%08X%08X%08X", kIdentity[0], kIdentity[1], kIdentity[2],
                  kIdentity[3]);
    const auto clipId = [](size_t member) { return std::to_string((member + 1) * 100 + 8); };
    std::string xml = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<package>\n<rootObjects>"
                      "<root name=\"tracklist\" ID=\"1\"/><root name=\"metadata\" ID=\"7\"/></rootObjects>\n"
                      "<obj class=\"Attributes\" ID=\"1\">\n<obj class=\"MTrackList\" name=\"mtracklist\" ID=\"2\">"
                      "<member name=\"Domain\"><int name=\"Type\" value=\"1\"/><float name=\"Period\" value=\"1\"/>"
                      "</member>\n<list name=\"Tracks\" type=\"obj\">\n";
    std::string summary;
    size_t eventIndex = 0;
    for (size_t i = 0; i < tracks.size(); ++i) {
        const std::string id = std::to_string((i + 1) * 100);
        const std::string name = Escape(tracks[i].name);
        summary += (i ? ", " : "") + tracks[i].name;
        xml += "<obj class=\"MAudioTrackEvent\" ID=\"" + id + "3\"><float name=\"Start\" value=\"0\"/>"
               "<float name=\"Length\" value=\"0\"/>\n<obj class=\"MListNode\" name=\"Node\" ID=\"" + id + "4\">"
               "<string name=\"Name\" value=\"" + name + "\" wide=\"true\"/><member name=\"Domain\">"
               "<int name=\"Type\" value=\"1\"/><float name=\"Period\" value=\"1\"/></member>\n"
               "<list name=\"Events\" type=\"obj\">";
        for (const auto* clip : tracks[i].clips) {
            const auto eventId = arrangement ? std::to_string(1000000 + eventIndex) : id + "5";
            xml += "<obj class=\"MAudioEvent\" ID=\"" + eventId + "\">"
                   "<float name=\"Start\" value=\"" + Number(double(clip->startFrames) / rate) +
                   "\"/><float name=\"Length\" value=\"" + std::to_string(clip->stereo.size() / 2) + "\"/>"
                   "<float name=\"Offset\" value=\"" + kSourceStartAtFirstFrame + "\"/>"
                   "<string name=\"Description\" value=\"" + Escape(clip->name) + "\" wide=\"true\"/>"
                   "<obj name=\"AudioClip\" ID=\"" + clipId(memberOf[eventIndex++]) +
                   "\"/><int name=\"Inverted\" value=\"0\"/></obj>";
        }
        xml += "</list></obj>\n<obj class=\"MAudioTrack\" name=\"Track Device\" ID=\"" + id + "6\">"
               "<int name=\"Connection Type\" value=\"1\"/><string name=\"Device Name\" value=\"VST Multitrack\"/>"
               "<int name=\"Channel ID\" value=\"1\"/><int name=\"Flags\" value=\"0\"/></obj></obj>\n";
    }
    xml += "</list></obj>\n<float name=\"ppqStart\" value=\"0\"/><float name=\"ppqEnd\" value=\"";
    xml += arrangement ? Number(double(totalFrames) * 960 / rate) : kRangePpqEnd;
    xml += "\"/><float name=\"barsStart\" value=\"0\"/><float name=\"barsEnd\" value=\"";
    xml += arrangement ? Number(std::floor(double(totalFrames) / rate / 2)) : kRangeBarsEnd;
    xml += "\"/><float name=\"secondsStart\" value=\"0\"/><float name=\"secondsEnd\" value=\"";
    xml += arrangement ? Number(double(totalFrames) / rate) : kRangeSecondsEnd;
    xml += "\"/>\n";
    for (int i = 0; i < 4; ++i)
        xml += "<int name=\"UID_" + std::to_string(i + 1) + "\" value=\"" + std::to_string(kIdentity[i]) + "\"/>";
    xml += "<int name=\"packageVersion\" value=\"1\"/></obj>\n<obj class=\"Attributes\" ID=\"7\">"
           "<member name=\"Additional Attributes\"><float name=\"AudioOriginTime\" value=\"0\"/>"
           "<float name=\"AudioSampleRate\" value=\"" + std::to_string(rate) + "\"/>"
           "<string name=\"MediaContentSummary\" value=\"" + Escape(summary) + "\" wide=\"true\"/>"
           "<float name=\"MediaDuration\" value=\"" + Number(double(totalFrames) / rate) + "\"/>"
           "<string name=\"MediaProjectName\" value=\"" + Escape(title) + "\" wide=\"true\"/>"
           "<string name=\"MediaType\" value=\"ClipPackage\"/>"
           "<int name=\"SmfTrackCount\" value=\"" + std::to_string(tracks.size()) + "\"/></member></obj>\n";
    for (size_t m = 0; m < members.size(); ++m) {
        const std::string id = std::to_string((m + 1) * 100);
        const std::string file = Escape(members[m].name);
        const std::string frames = std::to_string((members[m].bytes.size() - kWaveHeaderBytes) / kBytesPerFrame);
        xml += "<obj class=\"PAudioClip\" ID=\"" + clipId(m) + "\">"
               "<string name=\"Name\" value=\"" + file.substr(0, file.size() - 4) + "\" wide=\"true\"/>"
               "<member name=\"Domain\"><int name=\"Type\" value=\"10\"/><float name=\"Period\" value=\"" +
               Number(1.0 / rate) + "\"/></member>\n<obj class=\"FNPath\" name=\"Path\" ID=\"" + id + "9\">"
               "<string name=\"Name\" value=\"" + file + "\" wide=\"true\"/>"
               "<string name=\"Path\" value=\"srf:\\\\" + identity + "\\Audio\\\" wide=\"true\"/>"
               "<member name=\"FileType\"><int name=\"MacType\" value=\"1463899717\"/>"
               "<string name=\"DosType\" value=\"wav\" wide=\"true\"/>"
               "<string name=\"UnixType\" value=\"wav\" wide=\"true\"/>"
               "<string name=\"Name\" value=\"Wave\" wide=\"true\"/></member></obj>\n"
               "<float name=\"Origin Time\" value=\"0\"/><obj class=\"AudioCluster\" name=\"Cluster\" ID=\"" + id + "10\">"
               "<list name=\"Substreams\" type=\"obj\"><obj class=\"AudioFile\" ID=\"" + id + "11\">"
               "<obj name=\"FPath\" ID=\"" + id + "9\"/><int name=\"FrameCount\" value=\"" + frames + "\"/>"
               "<int name=\"Sample Size\" value=\"24\"/><int name=\"Frame Size\" value=\"6\"/>"
               "<member name=\"SpeakerArr\"><list name=\"Type\" type=\"int\"><item value=\"1\"/><item value=\"2\"/>"
               "</list></member><float name=\"Rate\" value=\"" + std::to_string(rate) + "\"/>"
               "<int name=\"Format\" value=\"65536\"/><int name=\"ByteOrder\" value=\"0\"/>"
               "<int name=\"DataOffset\" value=\"0\"/></obj></list>\n<list name=\"Segments\" type=\"list\"><item>"
               "<obj name=\"Stream\" ID=\"" + id + "11\"/><int name=\"Offset\" value=\"0\"/>"
               "<int name=\"Length\" value=\"" + frames + "\"/><int name=\"Start\" value=\"0\"/></item></list></obj>\n"
               "<int name=\"version\" value=\"2\"/><int name=\"ownership\" value=\"1\"/></obj>\n";
    }
    return xml + "</package>\n";
}

class ContainerWriter {
  public:
    explicit ContainerWriter(const fs::path &path) : out_(path, std::ios::binary | std::ios::trunc) {
        out_.write(kContainerHeader, sizeof(kContainerHeader) - 1);
        position_ = sizeof(kContainerHeader) - 1;
    }
    void Directory(const std::string &name) { Record(kEntryDirectory, 0, 0, name); }
    void File(const std::string &name, const std::string &bytes) {
        // Member names outside ASCII are listed with a leading byte order mark,
        // as in packages exported by Nuendo.
        const bool ascii = std::all_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x80; });
        Record(kEntryStored, position_, bytes.size(), ascii ? name : "\xEF\xBB\xBF" + name);
        out_.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        position_ += bytes.size();
    }
    bool File(const std::string& name, const fs::path& path, std::uintmax_t bytes,
              const std::function<bool()>& cancelled) {
        std::ifstream input(path, std::ios::binary);
        if (!input)
            return false;
        Record(kEntryStored, position_, bytes, name);
        std::array<char, 64 * 1024> buffer;
        while (bytes > 0) {
            if (Cancelled(cancelled))
                return false;
            const auto count = static_cast<std::streamsize>(std::min<std::uintmax_t>(bytes, buffer.size()));
            if (!input.read(buffer.data(), count) || !out_.write(buffer.data(), count))
                return false;
            bytes -= count;
            position_ += count;
        }
        return input.peek() == std::char_traits<char>::eof();
    }
    bool Finish() {
        out_.write(index_.data(), static_cast<std::streamsize>(index_.size()));
        std::string trailer(32, '\0');
        Put32(trailer, static_cast<uint32_t>(index_.size()));
        Put32(trailer, count_);
        Put32(trailer, 48);
        trailer += "SRF3";
        out_.write(trailer.data(), static_cast<std::streamsize>(trailer.size()));
        out_.close();
        return !out_.fail();
    }

  private:
    void Record(uint32_t kind, uint64_t offset, uint64_t size, const std::string &name) {
        Put32(index_, kind);
        Put64(index_, offset);
        Put64(index_, size);
        index_ += name;
        index_.push_back('\0');
        ++count_;
    }
    std::ofstream out_;
    std::string index_;
    uint64_t position_ = 0;
    uint32_t count_ = 0;
};

struct Decoded {
    uint32_t rate = 0;
    std::vector<float> stereo;
    bool tooLong = false;
};

// Opens a source the way playback does. A `rate` of 0 keeps the native rate.
bool OpenSource(const fs::path &file, uint32_t rate, ma_decoder &decoder, uint32_t channels = 2) {
    auto config = ma_decoder_config_init(ma_format_f32, channels, rate);
    Platform::Audio::ApplyDecodingBackends(config);
#ifdef _WIN32
    return ma_decoder_init_file_w(file.c_str(), &config, &decoder) == MA_SUCCESS;
#else
    return ma_decoder_init_file(file.c_str(), &config, &decoder) == MA_SUCCESS;
#endif
}

uint32_t NativeRate(const fs::path &file) {
    ma_decoder decoder{};
    if (!OpenSource(file, 0, decoder))
        return 0;
    const uint32_t rate = decoder.outputSampleRate;
    ma_decoder_uninit(&decoder);
    return rate;
}

PackResult ResampleReaperSource(const fs::path& source, const fs::path& destination, uint32_t rate,
                                DraftTime requiredEnd, std::uintmax_t budget,
                                const std::function<bool()>& cancelled) {
    ma_decoder decoder{};
    if (!OpenSource(source, rate, decoder, 0))
        return PackResult::DecodeFailed;
    const auto closeDecoder = [](ma_decoder* opened) { ma_decoder_uninit(opened); };
    const std::unique_ptr<ma_decoder, decltype(closeDecoder)> input(&decoder, closeDecoder);
    const auto channels = decoder.outputChannels;
    if (!channels || channels > MA_MAX_CHANNELS)
        return PackResult::DecodeFailed;
    const auto config = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, channels, rate);
    ma_encoder encoder{};
#ifdef _WIN32
    const auto opened = ma_encoder_init_file_w(destination.c_str(), &config, &encoder);
#else
    const auto opened = ma_encoder_init_file(destination.c_str(), &config, &encoder);
#endif
    if (opened != MA_SUCCESS)
        return PackResult::WriteFailed;
    const auto closeEncoder = [](ma_encoder* stream) { ma_encoder_uninit(stream); };
    const std::unique_ptr<ma_encoder, decltype(closeEncoder)> output(&encoder, closeEncoder);
    constexpr ma_uint64 chunkFrames = 4096;
    std::vector<float> buffer(chunkFrames * channels);
    const auto frameBudget = budget > 128 ? (budget - 128) / (channels * sizeof(float)) : 0;
    ma_uint64 totalFrames = 0;
    for (;;) {
        if (Cancelled(cancelled))
            return PackResult::Cancelled;
        ma_uint64 frames = 0, written = 0;
        const auto read = ma_decoder_read_pcm_frames(&decoder, buffer.data(), chunkFrames, &frames);
        if (read != MA_SUCCESS && read != MA_AT_END)
            return PackResult::DecodeFailed;
        if (frames > frameBudget - totalFrames)
            return PackResult::TooLong;
        if (frames && (ma_encoder_write_pcm_frames(&encoder, buffer.data(), frames, &written) != MA_SUCCESS ||
                       written != frames))
            return PackResult::WriteFailed;
        totalFrames += frames;
        if (read == MA_AT_END || !frames)
            break;
    }
    const auto needed = (static_cast<ma_uint64>(requiredEnd) * rate + DraftSecond - 1) / DraftSecond;
    if (!totalFrames || needed > totalFrames + 1)
        return PackResult::DecodeFailed;
    if (needed > totalFrames) {
        if (totalFrames == frameBudget)
            return PackResult::TooLong;
        std::fill_n(buffer.data(), channels, 0.0f);
        ma_uint64 written = 0;
        if (ma_encoder_write_pcm_frames(&encoder, buffer.data(), 1, &written) != MA_SUCCESS || written != 1)
            return PackResult::WriteFailed;
    }
    return PackResult::Ok;
}

Decoded DecodeSource(const fs::path &file, uint32_t rate, const std::function<bool()> &cancelled) {
    Decoded out;
    ma_decoder decoder{};
    if (!OpenSource(file, rate, decoder))
        return out;
    constexpr size_t kChunk = 16384;
    std::vector<float> chunk(kChunk * 2);
    for (;;) {
        ma_uint64 got = 0;
        ma_decoder_read_pcm_frames(&decoder, chunk.data(), kChunk, &got);
        if (!got || Cancelled(cancelled))
            break;
        if (out.stereo.size() / 2 + got > kMaxLayerFrames) {
            out.tooLong = true;
            break;
        }
        out.stereo.insert(out.stereo.end(), chunk.begin(), chunk.begin() + static_cast<size_t>(got) * 2);
    }
    ma_decoder_uninit(&decoder);
    out.rate = rate;
    return out;
}

struct EditMedia {
    std::string name;
    fs::path source;
    std::uintmax_t bytes;
};

struct EditSnapshot {
    std::string layout;
    std::vector<EditMedia> media;
};

bool EditSourceName(std::string_view name) {
    constexpr std::string_view prefix = "source-";
    if (name.substr(0, prefix.size()) != prefix)
        return false;
    const auto dot = name.find('.', prefix.size());
    if (dot == std::string_view::npos || dot == prefix.size() ||
        dot + 1 == name.size() || name.size() - dot > 12)
        return false;
    const auto number = name.substr(prefix.size(), dot - prefix.size());
    const auto extension = name.substr(dot + 1);
    return std::all_of(number.begin(), number.end(), [](char digit) {
        return digit >= '0' && digit <= '9';
    }) && std::all_of(extension.begin(), extension.end(), [](char letter) {
        return (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') ||
               (letter >= '0' && letter <= '9');
    });
}

std::optional<EditSnapshot> SnapshotEdits(DraftContent content) {
    if (!ValidDraft(content))
        return std::nullopt;
    EditSnapshot edits;
    std::map<std::string, std::string> memberNames;
    std::uintmax_t bytes = 0;
    for (auto& track : content.tracks) {
        for (auto& clip : track.clips) {
            auto found = memberNames.find(clip.path);
            if (found == memberNames.end()) {
                const auto file = fs::u8path(clip.path);
                const auto number = "source-" + std::to_string(edits.media.size() + 1);
                auto name = number + file.extension().u8string();
                if (!EditSourceName(name))
                    name = number + ".audio";
                std::error_code error;
                const auto size = fs::file_size(file, error);
                if (error || !size || size > MaxResourceBytes || bytes + size > kMaxPackageFrames * kBytesPerFrame)
                    return std::nullopt;
                bytes += size;
                found = memberNames.emplace(clip.path, name).first;
                edits.media.push_back({std::move(name), file, size});
            }
            clip.path = found->second;
        }
    }
    edits.layout = SerializeDraft(content);
    if (edits.layout.empty() || edits.layout.size() > kEditLayoutLimit)
        return std::nullopt;
    return edits;
}

std::optional<DraftContent> ReadEditSnapshot(Archive& archive, const std::vector<uint8_t>& layout,
                                             const fs::path& directory) {
    auto content = ParseDraft({reinterpret_cast<const char*>(layout.data()), layout.size()});
    if (!content)
        return std::nullopt;
    std::set<std::string> extracted;
    std::uintmax_t bytes = 0;
    for (auto& track : content->tracks) {
        for (auto& clip : track.clips) {
            if (!EditSourceName(clip.path))
                return std::nullopt;
            const auto target = directory / fs::u8path(clip.path);
            if (extracted.insert(clip.path).second) {
                std::vector<uint8_t> source;
                if (!archive.Read(std::string(kEditDirectory) + "/" + clip.path, MaxResourceBytes, source) ||
                    bytes + source.size() > kMaxPackageFrames * kBytesPerFrame)
                    return std::nullopt;
                bytes += source.size();
                Platform::FileSystem::StreamWriter output;
                if (!output.Open(target.u8string(), false, true) ||
                    !output.Write({reinterpret_cast<const char*>(source.data()), source.size()}) ||
                    !output.CloseChecked() || !ProbeDraftSource(target))
                    return std::nullopt;
            }
            clip.path = target.u8string();
        }
    }
    return content;
}

PackOutcome WriteTracks(const fs::path &destination, const std::string &title, uint32_t rate,
                        const std::vector<TrackView> &tracks, bool arrangement,
                        const std::function<bool()> &cancelled,
                        const std::optional<PackageFileStamp>& openedStamp = {},
                        const EditSnapshot* edits = nullptr) {
    if (tracks.empty() && !edits)
        return {PackResult::NoSources, {}};
    if (tracks.size() > MaxPackLayers)
        return {PackResult::TooManySources, {}};
    if (rate < kMinRate || rate > kMaxRate)
        return {PackResult::EncodeFailed, {}};

    size_t totalFrames = 0, heldFrames = 0, clipCount = 0;
    for (const auto& track : tracks) {
        size_t end = 0;
        for (const auto* layer : track.clips) {
            const size_t frames = layer->stereo.size() / 2;
            if (!frames || layer->stereo.size() % 2 || layer->startFrames < end)
                return {PackResult::DecodeFailed, layer->name};
            heldFrames += frames;
            if (++clipCount > DraftClipLimit || frames > kMaxLayerFrames ||
                layer->startFrames > kMaxLayerFrames - frames || heldFrames > kMaxPackageFrames)
                return {PackResult::TooLong, layer->name};
            end = layer->startFrames + frames;
            totalFrames = std::max(totalFrames, end);
        }
    }
    if (!clipCount && !edits)
        return {PackResult::NoSources, {}};
    if (!clipCount)
        totalFrames = 1;

    // Nuendo treats members that share a package identity and a name as the
    // same media, so each member name carries a hash of its audio. Layers with
    // equal names and audio share one member.
    std::vector<Member> members;
    std::vector<size_t> memberOf;
    std::map<std::string, size_t> byName;
    std::vector<float> mix(totalFrames * 2, 0.0f);
    for (const auto& track : tracks) {
        for (const auto* layer : track.clips) {
            if (Cancelled(cancelled))
                return {PackResult::Cancelled, {}};
            std::string wave = EncodeWave(layer->stereo, rate);
            char suffix[20];
            std::snprintf(suffix, sizeof(suffix), "-%016llx",
                          static_cast<unsigned long long>(XXH64(wave.data(), wave.size(), 0)));
            const std::string name = MemberStem(layer->name) + suffix + ".wav";
            auto found = byName.find(name);
            if (found == byName.end()) {
                found = byName.emplace(name, members.size()).first;
                members.push_back({name, std::move(wave)});
            }
            memberOf.push_back(found->second);
            const auto offset = layer->startFrames * 2;
            for (size_t i = 0; i < layer->stereo.size(); ++i)
                mix[offset + i] += layer->stereo[i];
        }
    }
    float peak = 0.0f;
    for (float &sample : mix) {
        if (!std::isfinite(sample))
            sample = 0.0f;
        peak = std::max(peak, std::fabs(sample));
    }
    if (peak > 1.0f)
        for (float &sample : mix)
            sample /= peak;

    // The mix preview keeps the member name Nuendo uses and holds WAVE audio.
    const std::string preview = EncodeWave(mix, rate);
    const std::string xml = LayoutXml(title, rate, totalFrames, tracks, memberOf, members, arrangement);

    fs::path partial = destination;
    static std::atomic<unsigned long long> sequence{0};
    partial += ".part-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
               "-" + std::to_string(++sequence);
    std::error_code error;
    const bool occupied = arrangement && !openedStamp && fs::exists(destination, error);
    if (occupied)
        return {PackResult::DestinationExists, destination.filename().u8string()};
    if (error)
        return {PackResult::WriteFailed, destination.filename().u8string()};
    bool finished = false;
    {
        ContainerWriter container(partial);
        container.Directory("Audio");
        for (const auto &member : members)
            container.File(member.name, member.bytes);
        container.Directory("..");
        container.Directory("AudioPreview");
        container.File("audiopreview.ogg", preview);
        container.Directory("..");
        container.File("package.xml", xml);
        bool mediaWritten = true;
        if (edits) {
            container.Directory(kEditDirectory);
            container.File("arrangement.xml", edits->layout);
            for (const auto& file : edits->media) {
                if (!container.File(file.name, file.source, file.bytes, cancelled)) {
                    mediaWritten = false;
                    break;
                }
            }
            container.Directory("..");
        }
        finished = container.Finish() && mediaWritten;
    }
    if (Cancelled(cancelled)) {
        fs::remove(partial, error);
        return {PackResult::Cancelled, {}};
    }
    if (!finished) {
        fs::remove(partial, error);
        return {PackResult::WriteFailed, {}};
    }
    if (openedStamp) {
        const auto writtenStamp = ReadPackageStamp(partial);
        if (writtenStamp && ReadPackageStamp(destination) == openedStamp &&
            Platform::FileSystem::AtomicFileReplace(destination.u8string(), partial.u8string()))
            return {PackResult::Ok, {}, writtenStamp};
        fs::remove(partial, error);
        return {PackResult::WriteFailed, destination.filename().u8string()};
    }
    if (arrangement) {
        // Prefer a hard link so the destination appears only once the package is
        // complete. exFAT/FAT32 volumes do not support them, so fall back to a
        // plain rename in the same directory (the partial file always lives next
        // to the destination), which still never overwrites an existing file on
        // Windows. Only report a conflict when the destination really exists.
        fs::create_hard_link(partial, destination, error);
        if (error) {
            error.clear();
            const bool occupied = fs::exists(destination, error);
            error.clear();
            if (occupied) {
                fs::remove(partial, error);
                return {PackResult::DestinationExists, destination.filename().u8string()};
            }
            fs::rename(partial, destination, error);
        }
    } else {
        fs::rename(partial, destination, error);
    }
    if (error) {
        std::error_code ignored;
        fs::remove(partial, ignored);
        if (arrangement && fs::exists(destination, ignored))
            return {PackResult::DestinationExists, destination.filename().u8string()};
        return {PackResult::WriteFailed, {}};
    }
    if (arrangement)
        fs::remove(partial, error);
    return {};
}

std::size_t ToFrames(DraftTime value, uint32_t rate) {
    return static_cast<std::size_t>((value * rate + DraftSecond / 2) / DraftSecond);
}

PackOutcome RenderDraft(const DraftContent& content, uint32_t rate, std::vector<PackTrack>& tracks,
                        const std::vector<bool>& audible, const std::function<bool()>& cancelled) {
    size_t heldFrames = 0;
    for (size_t lane = 0; lane < content.tracks.size(); ++lane) {
        if (!audible.empty() && !audible[lane])
            continue;
        const auto& track = content.tracks[lane];
        PackTrack output{track.name, {}};
        for (const auto& clip : track.clips) {
            if (Cancelled(cancelled))
                return {PackResult::Cancelled, {}};
            // Round the timeline boundaries, not the source length: otherwise a
            // split can round the two halves differently (481 frames + start at
            // frame 480) and the writer rejects clips that merely touch.
            const auto start = ToFrames(clip.start, rate);
            const auto end = ToFrames(clip.start + clip.length, rate);
            const auto length = end > start ? end - start : 0;
            const auto offset = ToFrames(clip.sourceIn, rate);
            if (clip.start < 0 || !length || length > kMaxLayerFrames ||
                start > kMaxLayerFrames - length || length > kMaxPackageFrames - heldFrames)
                return {PackResult::TooLong, clip.name};
            ma_decoder decoder{};
            if (!OpenSource(fs::u8path(clip.path), rate, decoder))
                return {PackResult::DecodeFailed, clip.name};
            const auto closeDecoder = [](ma_decoder* opened) { ma_decoder_uninit(opened); };
            const std::unique_ptr<ma_decoder, decltype(closeDecoder)> guard(&decoder, closeDecoder);
            if (offset && ma_decoder_seek_to_pcm_frame(&decoder, offset) != MA_SUCCESS)
                return {PackResult::DecodeFailed, clip.name};
            PackLayer rendered{clip.name, std::vector<float>(length * 2), start};
            const auto fadeIn = ToFrames(clip.fadeIn, rate);
            const auto fadeOut = ToFrames(clip.fadeOut, rate);
            const auto gain = static_cast<float>(std::pow(10.0, clip.gainDb / 20.0));
            for (size_t frame = 0; frame < length;) {
                if (Cancelled(cancelled))
                    return {PackResult::Cancelled, {}};
                ma_uint64 got = 0;
                ma_decoder_read_pcm_frames(&decoder, rendered.stereo.data() + frame * 2,
                                           std::min<size_t>(length - frame, 16384), &got);
                if (!got)
                    return {PackResult::DecodeFailed, clip.name};
                for (const auto end = frame + got; frame < end; ++frame) {
                    const auto scale = gain * static_cast<float>(DraftFadeAt(
                        frame, length, fadeIn, fadeOut, clip.fadeInShape, clip.fadeOutShape));
                    rendered.stereo[frame * 2] *= scale;
                    rendered.stereo[frame * 2 + 1] *= scale;
                }
            }
            heldFrames += length;
            output.clips.push_back(std::move(rendered));
        }
        // Folders without events of their own add nothing to a package.
        if (!output.clips.empty())
            tracks.push_back(std::move(output));
    }
    return heldFrames ? PackOutcome{} : PackOutcome{PackResult::NoSources, {}};
}

} // namespace

PackOutcome WritePackage(const fs::path &destination, const std::string &title, uint32_t rate,
                         const std::vector<PackLayer> &layers, const std::function<bool()> &cancelled) {
    std::vector<TrackView> tracks;
    for (const auto& layer : layers)
        tracks.push_back({layer.name, {&layer}});
    return WriteTracks(destination, title, rate, tracks, false, cancelled);
}

PackOutcome WriteArrangement(const fs::path& destination, const std::string& title, uint32_t rate,
                             const std::vector<PackTrack>& tracks, const std::function<bool()>& cancelled) {
    std::vector<TrackView> view;
    for (const auto& track : tracks) {
        TrackView lane{track.name, {}};
        for (const auto& clip : track.clips)
            lane.clips.push_back(&clip);
        view.push_back(std::move(lane));
    }
    return WriteTracks(destination, title, rate, view, true, cancelled);
}

std::optional<PackageFileStamp> ReadPackageStamp(const fs::path& path) {
    std::error_code error;
    if (!fs::is_regular_file(fs::symlink_status(path, error)) || error)
        return std::nullopt;
    const auto bytes = fs::file_size(path, error);
    if (error)
        return std::nullopt;
    const auto modified = fs::last_write_time(path, error);
    if (error)
        return std::nullopt;
    return PackageFileStamp{bytes, modified};
}

PackOutcome PackDraft(const fs::path& destination, const DraftContent& content,
                      const std::function<bool()>& cancelled, uint32_t sampleRate,
                      std::optional<PackageFileStamp> openedStamp) {
    if (openedStamp && !(ReadPackageStamp(destination) == openedStamp))
        return {PackResult::WriteFailed, destination.filename().u8string()};
    uint32_t sourceRate = 0;
    for (const auto& track : content.tracks)
        for (const auto& clip : track.clips) {
            if (Cancelled(cancelled))
                return {PackResult::Cancelled, {}};
            const auto native = NativeRate(fs::u8path(clip.path));
            if (!native)
                return {PackResult::DecodeFailed, clip.name};
            sourceRate = std::max(sourceRate, native);
        }
    if (!sourceRate && !openedStamp)
        return {PackResult::NoSources, {}};
    const auto rate = std::clamp(sampleRate ? sampleRate : (sourceRate ? sourceRate : 48000u),
                                 kMinRate, kMaxRate);
    std::optional<EditSnapshot> edits;
    if (openedStamp) {
        edits = SnapshotEdits(content);
        if (!edits)
            return {PackResult::WriteFailed, destination.filename().u8string()};
    }
    std::vector<PackTrack> tracks;
    const auto result = RenderDraft(content, rate, tracks, {}, cancelled);
    if (result.result != PackResult::Ok && !(edits && result.result == PackResult::NoSources))
        return result;
    std::vector<TrackView> view;
    for (const auto& track : tracks) {
        TrackView lane{track.name, {}};
        for (const auto& clip : track.clips)
            lane.clips.push_back(&clip);
        view.push_back(std::move(lane));
    }
    return WriteTracks(destination, content.title, rate, view, true, cancelled, openedStamp,
                       edits ? &*edits : nullptr);
}

PackOutcome PrepareReaperMedia(DraftContent& content, const fs::path& directory,
                               std::vector<fs::path>& created,
                               const std::function<bool()>& cancelled, uint32_t sampleRate) {
    struct Source {
        std::string name;
        DraftTime requiredEnd = 0;
        uint32_t rate = 0;
        fs::path prepared;
    };
    std::map<std::string, Source> sources;
    uint32_t highestRate = 0;
    for (const auto& track : content.tracks)
        for (const auto& clip : track.clips) {
            if (Cancelled(cancelled))
                return {PackResult::Cancelled, {}};
            auto [entry, inserted] = sources.try_emplace(clip.path);
            auto& source = entry->second;
            if (inserted) {
                source.name = clip.name;
                source.rate = NativeRate(fs::u8path(clip.path));
                if (!source.rate)
                    return {PackResult::DecodeFailed, clip.name};
                highestRate = std::max(highestRate, source.rate);
            }
            source.requiredEnd = std::max(source.requiredEnd, clip.sourceIn + clip.length);
        }
    if (!highestRate)
        return {PackResult::NoSources, {}};
    const auto rate = std::clamp(sampleRate ? sampleRate : highestRate, kMinRate, kMaxRate);
    std::uintmax_t budget = 1024ull * 1024ull * 1024ull;
    for (auto& [path, source] : sources) {
        if (Cancelled(cancelled))
            return {PackResult::Cancelled, {}};
        auto media = fs::u8path(path);
        if (source.rate != rate) {
            media = directory / ("source-" + std::to_string(created.size() + 1) + ".wav");
            created.push_back(media);
            const auto result = ResampleReaperSource(fs::u8path(path), media, rate, source.requiredEnd, budget, cancelled);
            if (result != PackResult::Ok)
                return {result, source.name};
            source.prepared = media;
        }
        std::error_code error;
        const auto bytes = fs::file_size(media, error);
        if (error || !bytes)
            return {PackResult::WriteFailed, source.name};
        if (bytes > budget)
            return {PackResult::TooLong, source.name};
        budget -= bytes;
    }
    for (auto& track : content.tracks)
        for (auto& clip : track.clips) {
            const auto& prepared = sources.at(clip.path).prepared;
            if (!prepared.empty())
                clip.path = prepared.u8string();
        }
    return {};
}

namespace {

DraftTime DraftFromSeconds(double seconds)
{
    return static_cast<DraftTime>(std::llround(seconds * double(DraftSecond)));
}

double FadeSeconds(const std::vector<std::pair<double, double>>& points, uint32_t rate)
{
    if (points.empty() || !rate)
        return 0.0;
    // Points run from the clip edge inwards and are expressed in source frames.
    return points.back().first / double(rate);
}

} // namespace

std::optional<DraftContent> ReadDraftFromPackage(const fs::path& package, const fs::path& mediaDir,
                                                 std::string* error)
{
    const auto fail = [error](const char* message) {
        if (error)
            *error = message;
        return std::optional<DraftContent>{};
    };
    std::error_code ec;
    if (!fs::is_regular_file(package, ec))
        return fail("package-missing");
    fs::create_directories(mediaDir, ec);
    if (ec)
        return fail("media-folder-unavailable");

    Timeline timeline;
    try {
        {
            Archive archive(package);
            std::vector<uint8_t> layout;
            if (archive.Read(kEditLayout, kEditLayoutLimit, layout)) {
                auto edits = ReadEditSnapshot(archive, layout, mediaDir);
                if (!edits)
                    return fail("editor-arrangement-unreadable");
                return edits;
            }
        }
        timeline = ReadTimeline(package);
    } catch (const std::exception&) {
        return fail("timeline-unreadable");
    }
    if (timeline.incomplete)
        return fail("arrangement-incomplete");
    DraftContent content;
    content.title = package.stem().u8string();
    DraftTime id = 1;
    for (const auto& track : timeline.tracks) {
        DraftTrack lane;
        lane.name = track.name;
        for (const auto& event : track.events) {
            std::error_code ignored;
            const auto wave = ExtractOriginalWave(package, event.sourceResource, mediaDir);
            if (wave.empty() || !fs::is_regular_file(wave, ignored))
                return fail("audio-member-missing");
            DraftClip clip;
            clip.id = id++;
            clip.path = wave.u8string();
            clip.name = event.name.empty() ? wave.stem().u8string() : event.name;
            clip.start = DraftFromSeconds(event.start);
            clip.length = DraftFromSeconds(event.duration);
            clip.sourceLength = ProbeDraftSource(wave);
            if (!clip.sourceLength)
                return fail("audio-unreadable");
            if (event.sourceStart < 0 || !event.sourceRate)
                return fail("source-start-unreadable");
            clip.sourceIn = static_cast<DraftTime>(
                std::llround(double(event.sourceStart) * DraftSecond / event.sourceRate));
            clip.sourceIn = std::min(clip.sourceIn, clip.sourceLength);
            if (clip.length <= 0 || clip.length > clip.sourceLength - clip.sourceIn)
                clip.length = clip.sourceLength - clip.sourceIn;
            if (clip.length <= 0)
                return fail("arrangement-invalid");
            clip.fadeIn = std::min(DraftFromSeconds(FadeSeconds(event.fadeIn, event.sourceRate)), clip.length);
            clip.fadeOut = std::min(DraftFromSeconds(FadeSeconds(event.fadeOut, event.sourceRate)), clip.length);
            lane.clips.push_back(clip);
        }
        if (!lane.clips.empty())
            content.tracks.push_back(std::move(lane));
    }
    if (content.tracks.empty())
        return fail("package-has-no-clips");
    if (!ValidDraft(content))
        return fail("arrangement-invalid");
    return content;
}

bool WriteDraftPreview(const fs::path& destination, const DraftContent& content) {
    constexpr uint32_t rate = 48000;
    DraftTime length = 0;
    for (const auto& track : content.tracks)
        for (const auto& clip : track.clips)
            length = std::max(length, clip.start + clip.length);
    const auto frames = ToFrames(length, rate);
    if (!frames || frames > kMaxLayerFrames)
        return false;
    std::vector<PackTrack> tracks;
    const auto rendered = RenderDraft(content, rate, tracks, DraftAudibleTracks(content), {}).result;
    if (rendered != PackResult::Ok && rendered != PackResult::NoSources)
        return false;
    std::vector<float> mix(frames * 2);
    for (const auto& track : tracks)
        for (const auto& clip : track.clips) {
            const size_t offset = clip.startFrames * 2;
            for (size_t index = 0; index < clip.stereo.size() && offset + index < mix.size(); ++index)
                mix[offset + index] += clip.stereo[index];
        }
    const auto audio = EncodeWave(mix, rate);
    std::ofstream output(destination, std::ios::binary | std::ios::trunc);
    output.write(audio.data(), static_cast<std::streamsize>(audio.size()));
    output.close();
    return !output.fail();
}

DraftTime ProbeDraftSource(const fs::path& source) {
    ma_decoder decoder{};
    if (!OpenSource(source, 0, decoder))
        return 0;
    const auto closeDecoder = [](ma_decoder* opened) { ma_decoder_uninit(opened); };
    const std::unique_ptr<ma_decoder, decltype(closeDecoder)> guard(&decoder, closeDecoder);
    const auto rate = decoder.outputSampleRate;
    if (!rate)
        return 0;
    const auto maxFrames = static_cast<ma_uint64>(DraftTimeLimit / DraftSecond) * rate;
    ma_uint64 length = 0;
    const auto result = ma_decoder_get_length_in_pcm_frames(&decoder, &length);
    if (result != MA_SUCCESS && result != MA_NOT_IMPLEMENTED)
        return 0;
    if (length == 0) {
        constexpr ma_uint64 chunkFrames = 4096;
        float samples[chunkFrames * 2];
        for (;;) {
            ma_uint64 got = 0;
            const auto read = ma_decoder_read_pcm_frames(&decoder, samples, chunkFrames, &got);
            if ((read != MA_SUCCESS && read != MA_AT_END) || got > maxFrames - length)
                return 0;
            length += got;
            if (read == MA_AT_END || got == 0)
                break;
        }
    }
    if (length > maxFrames)
        return 0;
    return static_cast<DraftTime>(length * DraftSecond / rate);
}

PackOutcome PackFiles(const fs::path &destination, const std::string &title,
                      const std::vector<PackSource> &sources, const std::function<bool()> &cancelled) {
    if (sources.empty())
        return {PackResult::NoSources, {}};
    if (sources.size() > MaxPackLayers)
        return {PackResult::TooManySources, {}};
    uint32_t rate = 0;
    for (const auto &source : sources) {
        if (Cancelled(cancelled))
            return {PackResult::Cancelled, {}};
        const uint32_t native = NativeRate(source.file);
        if (!native)
            return {PackResult::DecodeFailed, source.name};
        rate = std::max(rate, native);
    }
    rate = std::clamp(rate, kMinRate, kMaxRate);
    std::vector<PackLayer> layers;
    size_t heldFrames = 0;
    for (const auto &source : sources) {
        auto decoded = DecodeSource(source.file, rate, cancelled);
        if (Cancelled(cancelled))
            return {PackResult::Cancelled, {}};
        heldFrames += decoded.stereo.size() / 2;
        if (decoded.tooLong || heldFrames > kMaxPackageFrames)
            return {PackResult::TooLong, source.name};
        if (decoded.stereo.empty())
            return {PackResult::DecodeFailed, source.name};
        layers.push_back({source.name, std::move(decoded.stereo)});
    }
    return WritePackage(destination, title, rate, layers, cancelled);
}

} // namespace harken::clippackage
