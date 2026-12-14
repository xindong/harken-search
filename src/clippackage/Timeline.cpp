#include <fstream>
#include "Timeline.h"

#include "ClipPackage.h"
#include "../MediaFoundationAudioDecoder.h"
#include "../WaveformBucketMath.h"
#include "../../thirdparty/miniaudio.h"
#include "../../thirdparty/tinyxml2/tinyxml2.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace harken::clippackage {
namespace {
using Element = tinyxml2::XMLElement;
// Largest arrangement document (package.xml) the reader parses.
constexpr std::size_t kMaxLayoutBytes = std::size_t{16} << 20;
void CheckCancelled(const std::function<bool()> &cancelled) {
    if (cancelled && cancelled())
        throw std::runtime_error("Cancelled");
}
std::string Attr(const Element *e, const char *key) {
    const char *value = e ? e->Attribute(key) : nullptr;
    return value ? value : "";
}
const Element *Named(const Element *parent, const char *name) {
    for (auto *e = parent ? parent->FirstChildElement() : nullptr; e; e = e->NextSiblingElement())
        if (e->Attribute("name", name))
            return e;
    return nullptr;
}
double Number(const Element *parent, const char *name) {
    const auto *e = Named(parent, name);
    return e ? e->DoubleAttribute("value", -1) : -1;
}
struct Index {
    std::unordered_map<std::string, const Element *> clips;
    std::unordered_map<std::string, const Element *> objects;
    const Element *tracks = nullptr;
    void Visit(const Element *e) {
        if (e->Attribute("class") && e->Attribute("ID"))
            objects.emplace(Attr(e, "ID"), e);
        if (e->Attribute("class", "PAudioClip"))
            clips.emplace(Attr(e, "ID"), e);
        if (!tracks && e->Attribute("class", "MTrackList"))
            tracks = Named(e, "Tracks");
        for (auto *c = e->FirstChildElement(); c; c = c->NextSiblingElement())
            Visit(c);
    }
};
bool ReadFade(const Element *event, const char *name, const Index &index,
              std::vector<std::pair<double, double>> &points) {
    auto *node = Named(event, name);
    if (!node)
        return true;
    auto found = index.objects.find(Attr(node, "ID"));
    if (found != index.objects.end())
        node = found->second;
    const auto *curve = Named(node, "Curve");
    if (!curve || !curve->Attribute("class", "MLinearInterpolator"))
        return false;
    const auto *list = Named(curve, "Points");
    for (auto *p = list ? list->FirstChildElement("item") : nullptr; p; p = p->NextSiblingElement("item")) {
        double x = Number(p, "X"), y = Number(p, "Y");
        if (!(x >= 0 && y >= 0 && std::isfinite(x) && std::isfinite(y)) ||
            (!points.empty() && x <= points.back().first))
            return false;
        points.emplace_back(x, y);
    }
    return true;
}
struct Audio {
    uint32_t rate = 0, channels = 0;
    std::vector<float> pcm;
    size_t Frames() const { return channels ? pcm.size() / channels : 0; }
};
// Decodes at the native sample rate; `channels` of 0 keeps the native layout.
Audio Decode(const std::vector<uint8_t> &bytes, uint32_t channels) {
    Audio out;
    if (bytes.empty())
        return out;
    ma_decoder decoder{};
    auto config = ma_decoder_config_init(ma_format_f32, channels, 0);
    if (ma_decoder_init_memory(bytes.data(), bytes.size(), &config, &decoder) != MA_SUCCESS)
        return out;
    struct Guard {
        ma_decoder *d;
        ~Guard() { ma_decoder_uninit(d); }
    } guard{&decoder};
    out.rate = decoder.outputSampleRate;
    out.channels = decoder.outputChannels;
    if (!out.channels || out.channels > 32 || !out.rate)
        return {};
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

std::vector<float> Mono(const Audio &a) {
    std::vector<float> mono(a.Frames());
    for (size_t i = 0; i < mono.size(); ++i) {
        double sum = 0;
        for (uint32_t c = 0; c < a.channels; ++c)
            sum += a.pcm[i * a.channels + c];
        mono[i] = float(sum / a.channels);
    }
    return mono;
}
// Resample the reference without introducing playback-filter latency into crop coordinates.
Audio ReferenceMix(const Audio &native, uint32_t rate) {
    if (!native.Frames() || !native.rate || !rate)
        return {};
    double count = std::ceil(double(native.Frames()) * rate / native.rate);
    if (count > 16000000)
        return {};
    Audio out{rate, 1, std::vector<float>(static_cast<size_t>(count))};
    for (size_t i = 0; i < out.Frames(); ++i) {
        const double position = double(i) * native.rate / rate;
        const size_t first = std::min(size_t(position), native.Frames() - 1);
        const size_t second = std::min(first + 1, native.Frames() - 1);
        const float fraction = float(position - first);
        out.pcm[i] = native.pcm[first] + fraction * (native.pcm[second] - native.pcm[first]);
    }
    return out;
}
// Compare independent preview windows. A repeated or silent source has no verified crop.
std::optional<size_t> Locate(const Audio &source, const Audio &mix, size_t start, size_t length,
                             const std::function<bool()> &cancelled) {
    const auto frames = source.Frames();
    if (!length || length > frames + 1)
        return {};
    if (frames <= length + 1)
        return 0;
    if (length < 2048 || mix.channels != 1 || start >= mix.Frames() || length > mix.Frames() - start + 2 ||
        frames > 2000000)
        return {};
    const auto samples = Mono(source);
    constexpr size_t stride = 8, window = 1024, bins = window / stride;
    std::vector<float> coarse(frames / stride);
    for (size_t i = 0; i < coarse.size(); ++i) {
        for (size_t n = 0; n < stride; ++n)
            coarse[i] += samples[i * stride + n];
    }
    std::vector<double> energy(coarse.size() + 1);
    for (size_t i = 0; i < coarse.size(); ++i)
        energy[i + 1] = energy[i] + double(coarse[i]) * coarse[i];
    std::vector<size_t> votes;
    const size_t limit = frames - length;
    for (size_t j = 0; j < 23; ++j) {
        CheckCancelled(cancelled);
        size_t pos = j < 12 ? ((length - window - 2) * j / 11) / stride * stride : (j - 11) * window;
        if (pos + window > length || start + pos + window > mix.Frames())
            continue;
        const float *query = mix.pcm.data() + start + pos;
        float q[bins] = {};
        double qnorm = 0;
        for (size_t k = 0; k < bins; ++k) {
            for (size_t n = 0; n < stride; ++n)
                q[k] += query[k * stride + n];
            qnorm += double(q[k]) * q[k];
        }
        if (qnorm < 1e-7)
            continue;
        double best = 0;
        size_t candidate = 0;
        for (size_t offset = 0; offset <= limit / stride; ++offset) {
            size_t index = offset + pos / stride;
            if (index + bins > coarse.size())
                break;
            double norm = energy[index + bins] - energy[index];
            if (norm < 1e-8)
                continue;
            double dot = 0;
            for (size_t k = 0; k < bins; ++k)
                dot += double(coarse[index + k]) * q[k];
            const double score = dot / std::sqrt(norm * qnorm);
            if (score > best) {
                best = score;
                candidate = offset * stride;
            }
        }
        if (best < .45)
            continue;
        best = 0;
        size_t winner = candidate;
        for (size_t offset = candidate > stride ? candidate - stride : 0;
             offset <= std::min(limit, candidate + stride); ++offset) {
            double dot = 0, norm = 0, qpower = 0;
            for (size_t k = 0; k < window; ++k) {
                const double v = samples[offset + pos + k], w = query[k];
                dot += v * w;
                norm += v * v;
                qpower += w * w;
            }
            const double score = dot / std::sqrt(std::max(1e-22, norm * qpower));
            if (score > best) {
                best = score;
                winner = offset;
            }
        }
        if (best > .72)
            votes.push_back(winner);
    }
    for (size_t v : votes) {
        std::vector<size_t> group;
        for (size_t other : votes)
            if (std::max(v, other) - std::min(v, other) <= 2)
                group.push_back(other);
        if (group.size() >= 2 && group.size() * 2 > votes.size()) {
            std::sort(group.begin(), group.end());
            return group[group.size() / 2];
        }
    }
    return {};
}
// Equal XML offsets across events are only hints. Confirm a hint against independent
// windows of this source and the mix, including a high-pass comparison for layered transients.
bool VerifyOffset(const Audio &source, const Audio &mix, size_t start, size_t length, size_t offset) {
    if (!mix.Frames() || offset >= source.Frames() || length > source.Frames() - offset + 1)
        return false;
    auto samples = Mono(source);
    size_t matches = 0;
    for (size_t pos = 0; pos + 1025 < length && pos < 20000; pos += 1024) {
        if (start + pos + 1025 > mix.Frames() || offset + pos + 1025 > samples.size())
            break;
        double xx[2]{}, yy[2]{}, xy[2]{};
        for (size_t i = 0; i < 1024; ++i) {
            auto k = pos + i;
            double x = samples[offset + k], y = mix.pcm[start + k];
            double xs[] = {x, samples[offset + k + 1] - x}, ys[] = {y, mix.pcm[start + k + 1] - y};
            for (int b = 0; b < 2; ++b) {
                xx[b] += xs[b] * xs[b];
                yy[b] += ys[b] * ys[b];
                xy[b] += xs[b] * ys[b];
            }
        }
        bool strong = false;
        for (int b = 0; b < 2; ++b)
            if (xx[b] * yy[b] > 1e-14 && xy[b] / std::sqrt(xx[b] * yy[b]) > .84)
                strong = true;
        if (strong && ++matches >= 3)
            return true;
    }
    return false;
}
// Build the event envelope with the shared peak builder and the list's mini
// waveform density, so the track view draws it through the same renderer.
void Envelope(const Audio &source, size_t first, size_t length, Event &event) {
    if (first >= source.Frames())
        return;
    length = std::min(length, source.Frames() - first);
    if (!length)
        return;
    event.sourceStart = static_cast<int64_t>(first);
    HarkenSearch::MediaFoundationAudio::DecodedAudioBuffer played;
    played.sampleRate = source.rate;
    played.channels = source.channels;
    played.totalFrames = length;
    played.durationSeconds = float(double(length) / source.rate);
    const auto begin = source.pcm.begin() + first * source.channels;
    played.interleaved.assign(begin, begin + length * source.channels);
    HarkenSearch::MediaFoundationAudio::BuildPeaksFromDecoded(
        played, ComputeAdaptiveMiniPeakCount(length), true, false, event.waveform);
}
} // namespace

Timeline ReadTimeline(const std::filesystem::path &path, const std::function<bool()> &cancelled) {
    Archive archive(path);
    Timeline layout;
    std::vector<uint8_t> xml, preview;
    if (!archive.Read("package.xml", kMaxLayoutBytes, xml))
        throw std::runtime_error("Missing package.xml");
    tinyxml2::XMLDocument doc;
    if (doc.Parse(reinterpret_cast<const char *>(xml.data()), xml.size()) != tinyxml2::XML_SUCCESS ||
        !doc.FirstChildElement("package"))
        throw std::runtime_error("Invalid package.xml");
    Index index;
    index.Visit(doc.RootElement());
    if (!index.tracks)
        throw std::runtime_error("Missing track list");
    layout.hasPreview = archive.Read(Preview, MaxResourceBytes, preview);
    const Audio originalMix = Decode(preview, 1);
    if (originalMix.rate)
        layout.duration = double(originalMix.Frames()) / originalMix.rate;
    Audio mix;
    using HintKey = std::pair<uint32_t, std::string>;
    struct Unresolved {
        size_t track, event, start, length;
        std::string resource;
        HintKey key;
    };
    std::vector<Unresolved> unresolved;
    std::map<HintKey, std::vector<size_t>> confirmed;

    for (auto *t = index.tracks->FirstChildElement(); t; t = t->NextSiblingElement()) {
        const auto *node = Named(t, "Node");
        layout.tracks.push_back({Attr(Named(node, "Name"), "value"), {}});
        auto &track = layout.tracks.back();
        if (!t->Attribute("class", "MAudioTrackEvent") || Number(Named(node, "Domain"), "Type") != 1) {
            layout.incomplete = true;
            continue;
        }
        auto *events = Named(node, "Events");
        for (auto *e = events ? events->FirstChildElement() : nullptr; e; e = e->NextSiblingElement()) {
            CheckCancelled(cancelled);
            auto ref = index.clips.find(Attr(Named(e, "AudioClip"), "ID"));
            if (!e->Attribute("class", "MAudioEvent") || ref == index.clips.end()) {
                track.complete = false;
                layout.incomplete = true;
                continue;
            }
            auto *clip = ref->second;
            auto *cluster = Named(clip, "Cluster");
            auto *streams = Named(cluster, "Substreams");
            auto *file = streams ? streams->FirstChildElement("obj") : nullptr;
            auto *segments = Named(cluster, "Segments");
            auto *segment = segments ? segments->FirstChildElement("item") : nullptr;
            const auto rate = Number(file, "Rate"), start = Number(e, "Start"), frames = Number(e, "Length");
            if (!(rate > 0 && rate <= 768000 && start >= 0 && frames > 0 && frames <= INT64_MAX / 2) ||
                !std::isfinite(start + frames / rate)) {
                track.complete = false;
                layout.incomplete = true;
                continue;
            }
            Event event{Attr(Named(e, "Description"), "value"), start, frames / rate, {}};
            layout.duration = std::max(layout.duration, event.start + event.duration);
            const auto name = Attr(Named(Named(clip, "Path"), "Name"), "value");
            event.sourceRate = static_cast<uint32_t>(rate);
            event.inverted = Number(e, "Inverted") == 1;
            event.canRender = ReadFade(e, "FadeIn", index, event.fadeIn) &&
                              ReadFade(e, "FadeOut", index, event.fadeOut);
            if (file && !file->NextSiblingElement() && !name.empty())
                event.sourceResource = "Audio/" + name;
            if (event.name.empty())
                event.name = name;
            const bool simple = file && !file->NextSiblingElement() && segment &&
                                !segment->NextSiblingElement() && Number(segment, "Start") == 0 &&
                                Number(segment, "Offset") == 0 &&
                                Number(segment, "Length") == Number(file, "FrameCount");
            std::vector<uint8_t> bytes;
            if (simple && archive.Read("Audio/" + name, MaxResourceBytes, bytes)) {
                const auto source = Decode(bytes, 0);
                if (source.Frames() && source.rate == rate && frames <= source.Frames() + 1) {
                    event.canRender = event.canRender && source.channels <= 2;
                    const size_t length = static_cast<size_t>(std::llround(frames));
                    // This reader does not interpret the stored source offset of an
                    // event. An event shorter than its source is placed by matching
                    // the source against the mix preview at the event position.
                    if (start < double(INT64_MAX / source.rate)) {
                        if (mix.rate != source.rate && !preview.empty())
                            mix = ReferenceMix(originalMix, source.rate);
                        const size_t startFrame = static_cast<size_t>(std::llround(start * rate));
                        auto offset = Locate(source, mix, startFrame, length, cancelled);
                        HintKey key{source.rate, Attr(Named(e, "Offset"), "value")};
                        if (offset)
                            Envelope(source, *offset, length, event);
                        // Every event that carries a serialized offset is revisited
                        // once all matches for that offset have been collected.
                        if (!key.second.empty()) {
                            if (offset)
                                confirmed[key].push_back(*offset);
                            unresolved.push_back({layout.tracks.size() - 1, track.events.size(), startFrame,
                                                  length, "Audio/" + name, key});
                        }
                    }
                }
            }
            track.events.push_back(std::move(event));
        }
    }
    for (const auto &candidate : unresolved) {
        CheckCancelled(cancelled);
        auto found = confirmed.find(candidate.key);
        if (found == confirmed.end() || found->second.empty())
            continue;
        auto range = std::minmax_element(found->second.begin(), found->second.end());
        if (*range.second - *range.first > 3)
            continue;
        auto &event = layout.tracks[candidate.track].events[candidate.event];
        size_t low = *range.first, high = *range.second;
        if (event.sourceStart >= 0) {
            // Adjacent sample estimates can tie on smooth transients. Prefer a
            // shared offset only when two other events agree and it verifies.
            auto votes = found->second;
            std::sort(votes.begin(), votes.end());
            const size_t median = votes[votes.size() / 2];
            if (median == size_t(event.sourceStart) || std::count(votes.begin(), votes.end(), median) < 2)
                continue;
            low = high = median;
        }
        std::vector<uint8_t> bytes;
        if (!archive.Read(candidate.resource, MaxResourceBytes, bytes))
            continue;
        auto source = Decode(bytes, 0);
        if (source.rate != candidate.key.first)
            continue;
        if (mix.rate != source.rate)
            mix = ReferenceMix(originalMix, source.rate);
        for (size_t offset = low; offset <= high; ++offset) {
            if (VerifyOffset(source, mix, candidate.start, candidate.length, offset)) {
                Envelope(source, offset, candidate.length, event);
                break;
            }
        }
    }
    return layout;
}

namespace {
namespace fs = std::filesystem;

std::string SafeWaveName(const std::string &resource) {
    std::string name = resource.substr(resource.find_last_of('/') + 1);
    if (name.size() < 5)
        return {};
    std::string ext = name.substr(name.size() - 4);
    for (char &c : ext)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    if (ext != ".wav")
        return {};
    for (char &c : name)
        if (static_cast<unsigned char>(c) < 32 || std::strchr("<>:\"/\\|?*", c))
            c = '_';
    std::string base = name.substr(0, name.find('.'));
    for (char &c : base)
        if (c >= 'a' && c <= 'z')
            c -= 'a' - 'A';
    const auto port = base.substr(0, 3);
    const auto number = base.substr(std::min<size_t>(3, base.size()));
    // Windows reserves COM/LPT followed by 1-9 or by a superscript one, two or
    // three. The superscripts are spelled as UTF-8 bytes so the comparison does
    // not depend on the source character set or on the type of u8 literals.
    const bool numberedDevice = (port == "COM" || port == "LPT") &&
        ((number.size() == 1 && number[0] >= '1' && number[0] <= '9') ||
         number == "\xC2\xB9" || number == "\xC2\xB2" || number == "\xC2\xB3");
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL" || numberedDevice)
        name.insert(0, "_");
    return name;
}

double GainAt(const std::vector<std::pair<double, double>> &points, double frame) {
    if (points.empty())
        return 1.0;
    auto next = std::upper_bound(points.begin(), points.end(), frame,
                                 [](double x, const auto &point) { return x < point.first; });
    if (next == points.begin())
        return next->second;
    if (next == points.end())
        return points.back().second;
    const auto &prev = *(next - 1);
    return prev.second + (next->second - prev.second) * (frame - prev.first) / (next->first - prev.first);
}

constexpr uint32_t kSoloRate = 48000;
bool AddEvent(const Event &event, const Audio &source, std::vector<float> &mix) {
    if (!event.canRender || event.sourceStart < 0 || source.rate != event.sourceRate || !source.channels ||
        source.channels > 2 || size_t(event.sourceStart) >= source.Frames())
        return false;
    const auto length = std::min(source.Frames() - size_t(event.sourceStart),
                                 static_cast<size_t>(std::llround(event.duration * source.rate)));
    if (!length)
        return false;
    const size_t start = static_cast<size_t>(std::llround(event.start * kSoloRate));
    const size_t count = static_cast<size_t>(std::llround(double(length) * kSoloRate / source.rate));
    const double fadeOutStart = event.fadeOut.empty() ? 0.0 : double(length) - event.fadeOut.back().first;
    for (size_t i = 0; i < count && start + i < mix.size() / 2; ++i) {
        const double pos = double(i) * source.rate / kSoloRate;
        const size_t a = std::min(static_cast<size_t>(pos), length - 1), b = std::min(a + 1, length - 1);
        const double gain =
            GainAt(event.fadeIn, pos) * GainAt(event.fadeOut, pos - fadeOutStart) * (event.inverted ? -1 : 1);
        for (size_t ch = 0; ch < 2; ++ch) {
            const auto *samples =
                source.pcm.data() + event.sourceStart * source.channels + ch % source.channels;
            mix[(start + i) * 2 + ch] += static_cast<float>(
                gain * (samples[a * source.channels] +
                        (samples[b * source.channels] - samples[a * source.channels]) * (pos - a)));
        }
    }
    return true;
}

bool WriteStem(const fs::path &file, const std::vector<float> &mix) {
    ma_encoder encoder{};
    auto config = ma_encoder_config_init(ma_encoding_format_wav, ma_format_f32, 2, kSoloRate);
#ifdef _WIN32
    auto result = ma_encoder_init_file_w(file.c_str(), &config, &encoder);
#else
    auto result = ma_encoder_init_file(file.c_str(), &config, &encoder);
#endif
    if (result != MA_SUCCESS)
        return false;
    ma_uint64 written = 0;
    result = ma_encoder_write_pcm_frames(&encoder, mix.data(), mix.size() / 2, &written);
    ma_encoder_uninit(&encoder);
    return result == MA_SUCCESS && written == mix.size() / 2;
}
} // namespace

bool CanSolo(const Track &track, double duration) {
    return track.complete && !track.events.empty() && duration > 0 && duration * kSoloRate <= 16000000 &&
           std::all_of(track.events.begin(), track.events.end(), [](const Event &event) {
               return event.canRender && event.sourceStart >= 0 && !event.sourceResource.empty();
           });
}

bool RenderSolo(const fs::path &package, const Track &track, double duration, const fs::path &destination) {
    if (!CanSolo(track, duration))
        return false;
    Archive archive(package);
    std::vector<float> mix(static_cast<size_t>(std::ceil(duration * kSoloRate)) * 2);
    for (const auto &event : track.events) {
        std::vector<uint8_t> bytes;
        if (!archive.Read(event.sourceResource, MaxResourceBytes, bytes) || !AddEvent(event, Decode(bytes, 0), mix))
            return false;
    }
    return WriteStem(destination, mix);
}

fs::path ExtractOriginalWave(const fs::path &package, const std::string &resource, const fs::path &directory) {
    const auto name = SafeWaveName(resource);
    if (name.empty() || directory.empty())
        return {};
    Archive archive(package);
    std::vector<uint8_t> bytes;
    if (!archive.Read(resource, MaxResourceBytes, bytes) || bytes.size() < 12 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0)
        return {};
    const auto path = directory / fs::u8path(name);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    out.close();
    if (out.good())
        return path;
    std::error_code ec;
    fs::remove(path, ec);
    return {};
}
} // namespace harken::clippackage
