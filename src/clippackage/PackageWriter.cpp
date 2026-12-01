#include "PackageWriter.h"

#include "ClipPackage.h"

#include "../../thirdparty/miniaudio.h"
#include "../platform/audio_decoding_backends.h"

#define XXH_INLINE_ALL
#include "../../thirdparty/xxhash.h"

#include <vorbis/vorbisenc.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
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
constexpr float kPreviewQuality = 0.4f;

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

// Ogg Vorbis stream of the interleaved stereo samples.
bool EncodePreview(const std::vector<float> &stereo, uint32_t rate, const std::function<bool()> &cancelled,
                   std::string &out) {
    vorbis_info info;
    vorbis_info_init(&info);
    if (vorbis_encode_init_vbr(&info, 2, static_cast<long>(rate), kPreviewQuality) != 0) {
        vorbis_info_clear(&info);
        return false;
    }
    vorbis_comment comment;
    vorbis_comment_init(&comment);
    vorbis_dsp_state dsp;
    vorbis_block block;
    ogg_stream_state stream;
    vorbis_analysis_init(&dsp, &info);
    vorbis_block_init(&dsp, &block);
    ogg_stream_init(&stream, 1);

    ogg_page page;
    const auto append = [&] {
        out.append(reinterpret_cast<const char *>(page.header), static_cast<size_t>(page.header_len));
        out.append(reinterpret_cast<const char *>(page.body), static_cast<size_t>(page.body_len));
    };
    ogg_packet headers[3];
    vorbis_analysis_headerout(&dsp, &comment, &headers[0], &headers[1], &headers[2]);
    for (auto &header : headers)
        ogg_stream_packetin(&stream, &header);
    while (ogg_stream_flush(&stream, &page))
        append();

    const size_t frames = stereo.size() / 2;
    constexpr size_t kChunk = 4096;
    bool ok = true;
    for (size_t done = 0;; done += kChunk) {
        if (Cancelled(cancelled)) {
            ok = false;
            break;
        }
        const size_t count = done < frames ? std::min(kChunk, frames - done) : 0;
        if (count) {
            float **buffer = vorbis_analysis_buffer(&dsp, static_cast<int>(count));
            for (size_t i = 0; i < count; ++i) {
                buffer[0][i] = stereo[(done + i) * 2];
                buffer[1][i] = stereo[(done + i) * 2 + 1];
            }
        }
        // Submitting zero frames marks the end of the stream.
        vorbis_analysis_wrote(&dsp, static_cast<int>(count));
        while (vorbis_analysis_blockout(&dsp, &block) == 1) {
            vorbis_analysis(&block, nullptr);
            vorbis_bitrate_addblock(&block);
            ogg_packet packet;
            while (vorbis_bitrate_flushpacket(&dsp, &packet)) {
                ogg_stream_packetin(&stream, &packet);
                while (ogg_stream_pageout(&stream, &page))
                    append();
            }
        }
        if (!count)
            break;
    }
    while (ok && ogg_stream_flush(&stream, &page))
        append();

    ogg_stream_clear(&stream);
    vorbis_block_clear(&block);
    vorbis_dsp_clear(&dsp);
    vorbis_comment_clear(&comment);
    vorbis_info_clear(&info);
    return ok && !out.empty();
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

std::string LayoutXml(const std::string &title, uint32_t rate, size_t totalFrames,
                      const std::vector<PackLayer> &layers, const std::vector<size_t> &memberOf,
                      const std::vector<Member> &members) {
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
    for (size_t i = 0; i < layers.size(); ++i) {
        const std::string id = std::to_string((i + 1) * 100);
        const std::string name = Escape(layers[i].name);
        const size_t frames = layers[i].stereo.size() / 2;
        summary += (i ? ", " : "") + layers[i].name;
        xml += "<obj class=\"MAudioTrackEvent\" ID=\"" + id + "3\"><float name=\"Start\" value=\"0\"/>"
               "<float name=\"Length\" value=\"0\"/>\n<obj class=\"MListNode\" name=\"Node\" ID=\"" + id + "4\">"
               "<string name=\"Name\" value=\"" + name + "\" wide=\"true\"/><member name=\"Domain\">"
               "<int name=\"Type\" value=\"1\"/><float name=\"Period\" value=\"1\"/></member>\n"
               "<list name=\"Events\" type=\"obj\"><obj class=\"MAudioEvent\" ID=\"" + id + "5\">"
               "<float name=\"Start\" value=\"0\"/><float name=\"Length\" value=\"" + std::to_string(frames) + "\"/>"
               "<float name=\"Offset\" value=\"" + kSourceStartAtFirstFrame + "\"/>"
               "<string name=\"Description\" value=\"" + name + "\" wide=\"true\"/>"
               "<obj name=\"AudioClip\" ID=\"" + clipId(memberOf[i]) + "\"/><int name=\"Inverted\" value=\"0\"/>"
               "</obj></list></obj>\n<obj class=\"MAudioTrack\" name=\"Track Device\" ID=\"" + id + "6\">"
               "<int name=\"Connection Type\" value=\"1\"/><string name=\"Device Name\" value=\"VST Multitrack\"/>"
               "<int name=\"Channel ID\" value=\"1\"/><int name=\"Flags\" value=\"0\"/></obj></obj>\n";
    }
    xml += "</list></obj>\n<float name=\"ppqStart\" value=\"0\"/><float name=\"ppqEnd\" value=\"";
    xml += kRangePpqEnd;
    xml += "\"/><float name=\"barsStart\" value=\"0\"/><float name=\"barsEnd\" value=\"";
    xml += kRangeBarsEnd;
    xml += "\"/><float name=\"secondsStart\" value=\"0\"/><float name=\"secondsEnd\" value=\"";
    xml += kRangeSecondsEnd;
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
           "<int name=\"SmfTrackCount\" value=\"" + std::to_string(layers.size()) + "\"/></member></obj>\n";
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
bool OpenSource(const fs::path &file, uint32_t rate, ma_decoder &decoder) {
    auto config = ma_decoder_config_init(ma_format_f32, 2, rate);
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

} // namespace

PackOutcome WritePackage(const fs::path &destination, const std::string &title, uint32_t rate,
                         const std::vector<PackLayer> &layers, const std::function<bool()> &cancelled) {
    if (layers.empty())
        return {PackResult::NoSources, {}};
    if (layers.size() > MaxPackLayers)
        return {PackResult::TooManySources, {}};
    if (rate < kMinRate || rate > kMaxRate)
        return {PackResult::EncodeFailed, {}};

    size_t totalFrames = 0, heldFrames = 0;
    for (const auto &layer : layers) {
        const size_t frames = layer.stereo.size() / 2;
        if (!frames || layer.stereo.size() % 2)
            return {PackResult::DecodeFailed, layer.name};
        heldFrames += frames;
        if (frames > kMaxLayerFrames || heldFrames > kMaxPackageFrames)
            return {PackResult::TooLong, layer.name};
        totalFrames = std::max(totalFrames, frames);
    }

    // Nuendo treats members that share a package identity and a name as the
    // same media, so each member name carries a hash of its audio. Layers with
    // equal names and audio share one member.
    std::vector<Member> members;
    std::vector<size_t> memberOf;
    std::map<std::string, size_t> byName;
    std::vector<float> mix(totalFrames * 2, 0.0f);
    for (const auto &layer : layers) {
        if (Cancelled(cancelled))
            return {PackResult::Cancelled, {}};
        std::string wave = EncodeWave(layer.stereo, rate);
        char suffix[16];
        std::snprintf(suffix, sizeof(suffix), "-%010llx",
                      static_cast<unsigned long long>(XXH64(wave.data(), wave.size(), 0) & 0xFFFFFFFFFFull));
        const std::string name = MemberStem(layer.name) + suffix + ".wav";
        auto found = byName.find(name);
        if (found == byName.end()) {
            found = byName.emplace(name, members.size()).first;
            members.push_back({name, std::move(wave)});
        }
        memberOf.push_back(found->second);
        for (size_t i = 0; i < layer.stereo.size(); ++i)
            mix[i] += layer.stereo[i];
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

    std::string preview;
    if (!EncodePreview(mix, rate, cancelled, preview))
        return {Cancelled(cancelled) ? PackResult::Cancelled : PackResult::EncodeFailed, {}};
    const std::string xml = LayoutXml(title, rate, totalFrames, layers, memberOf, members);

    fs::path partial = destination;
    partial += ".part";
    std::error_code error;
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
        if (!container.Finish()) {
            fs::remove(partial, error);
            return {PackResult::WriteFailed, {}};
        }
    }
    if (Cancelled(cancelled)) {
        fs::remove(partial, error);
        return {PackResult::Cancelled, {}};
    }
    fs::rename(partial, destination, error);
    if (error) {
        std::error_code ignored;
        fs::remove(partial, ignored);
        return {PackResult::WriteFailed, {}};
    }
    return {};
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
