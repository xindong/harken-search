#include "Draft.h"

#include "platform/filesystem.h"
#include "tinyxml2/tinyxml2.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iterator>
#include <set>
#include <utility>

namespace harken::clippackage {
namespace {

constexpr std::size_t MaxNameBytes = 1024;
constexpr std::size_t MaxPathBytes = 32768;
constexpr std::size_t MaxDraftBytes = 8 * 1024 * 1024;
constexpr std::size_t UndoLimit = 32;
constexpr ClipId ClipIdLimit = (ClipId{1} << 53);

bool ValidText(const std::string& text, std::size_t limit, bool canBeEmpty = false)
{
    return (canBeEmpty || !text.empty()) && text.size() <= limit &&
           std::none_of(text.begin(), text.end(), [](unsigned char value) { return value < 32u; });
}

bool ValidClip(const DraftClip& clip)
{
    return clip.id > 0 && clip.id < ClipIdLimit && ValidText(clip.path, MaxPathBytes) &&
           ValidText(clip.name, MaxNameBytes) &&
           clip.start >= 0 && clip.start <= DraftTimeLimit &&
           clip.sourceLength > 0 && clip.sourceLength <= DraftTimeLimit &&
           clip.sourceIn >= 0 && clip.sourceIn < clip.sourceLength && clip.length > 0 &&
           clip.length <= clip.sourceLength - clip.sourceIn && clip.length <= DraftTimeLimit - clip.start &&
           clip.fadeIn >= 0 && clip.fadeOut >= 0 &&
           clip.fadeIn <= clip.length && clip.fadeOut <= clip.length - clip.fadeIn &&
           std::isfinite(clip.gainDb) && clip.gainDb >= -96 && clip.gainDb <= 24 &&
           static_cast<int>(clip.fadeInShape) < static_cast<int>(std::size(FadeShapes)) &&
           static_cast<int>(clip.fadeOutShape) < static_cast<int>(std::size(FadeShapes));
}

// Shifts the depth of a branch; fails when it would leave the allowed range.
bool ShiftBranch(std::vector<DraftTrack>& tracks, std::size_t begin, std::size_t end, int delta)
{
    for (auto index = begin; index < end; ++index) {
        const int depth = int(tracks[index].depth) + delta;
        if (depth < 0 || depth > DraftDepthLimit)
            return false;
    }
    for (auto index = begin; index < end; ++index)
        tracks[index].depth = static_cast<std::uint8_t>(int(tracks[index].depth) + delta);
    return true;
}

std::size_t BranchEnd(const std::vector<DraftTrack>& tracks, std::size_t track)
{
    auto end = track + 1;
    while (end < tracks.size() && tracks[end].depth > tracks[track].depth)
        ++end;
    return end;
}

// Opens `track` and every folder above it.
void Expand(std::vector<DraftTrack>& tracks, std::size_t track)
{
    tracks[track].collapsed = false;
    auto depth = tracks[track].depth;
    for (auto index = track; depth && index-- > 0;)
        if (tracks[index].depth < depth) {
            tracks[index].collapsed = false;
            depth = tracks[index].depth;
        }
}

void SortClips(DraftTrack& track)
{
    std::sort(track.clips.begin(), track.clips.end(), [](const auto& lhs, const auto& rhs) {
        return lhs.start < rhs.start || (lhs.start == rhs.start && lhs.id < rhs.id);
    });
}

std::string AttributeText(const tinyxml2::XMLElement& node, const char* key)
{
    const char* text = node.Attribute(key);
    return text ? text : "";
}

bool LoadShape(const tinyxml2::XMLElement& node, const char* key, FadeShape& shape)
{
    const char* text = node.Attribute(key);
    if (!text)
        return true;
    const auto parsed = FadeShapeFromKey(text);
    if (parsed)
        shape = *parsed;
    return parsed.has_value();
}

bool LoadClip(const tinyxml2::XMLElement& node, DraftClip& clip)
{
    clip.id = node.Unsigned64Attribute("id", 0);
    clip.name = AttributeText(node, "name");
    clip.path = AttributeText(node, "path");
    return LoadShape(node, "fade_in_shape", clip.fadeInShape) &&
           LoadShape(node, "fade_out_shape", clip.fadeOutShape) &&
           node.QueryInt64Attribute("start", &clip.start) == tinyxml2::XML_SUCCESS &&
           node.QueryInt64Attribute("source_in", &clip.sourceIn) == tinyxml2::XML_SUCCESS &&
           node.QueryInt64Attribute("length", &clip.length) == tinyxml2::XML_SUCCESS &&
           node.QueryInt64Attribute("source_length", &clip.sourceLength) == tinyxml2::XML_SUCCESS &&
           node.QueryInt64Attribute("fade_in", &clip.fadeIn) == tinyxml2::XML_SUCCESS &&
           node.QueryInt64Attribute("fade_out", &clip.fadeOut) == tinyxml2::XML_SUCCESS &&
           node.QueryDoubleAttribute("gain_db", &clip.gainDb) == tinyxml2::XML_SUCCESS &&
           ValidClip(clip);
}

} // namespace

DraftTime DraftEnd(const DraftContent& content)
{
    DraftTime end = 0;
    for (const auto& track : content.tracks)
        for (const auto& clip : track.clips)
            end = std::max(end, clip.start + clip.length);
    return end;
}

const char* FadeShapeKey(FadeShape shape)
{
    switch (shape) {
    case FadeShape::SCurve: return "s";
    case FadeShape::Exponential: return "exponential";
    case FadeShape::Logarithmic: return "logarithmic";
    case FadeShape::Rounded: return "rounded";
    case FadeShape::Linear: break;
    }
    return "linear";
}

std::optional<FadeShape> FadeShapeFromKey(std::string_view key)
{
    for (const auto shape : FadeShapes)
        if (key == FadeShapeKey(shape))
            return shape;
    return std::nullopt;
}

std::size_t DraftBranchEnd(const DraftContent& content, std::size_t track)
{
    return track < content.tracks.size() ? BranchEnd(content.tracks, track) : track;
}

bool DraftIsFolder(const DraftContent& content, std::size_t track)
{
    return track + 1 < content.tracks.size() && content.tracks[track + 1].depth > content.tracks[track].depth;
}

std::optional<std::size_t> DraftParent(const DraftContent& content, std::size_t track)
{
    if (track >= content.tracks.size())
        return std::nullopt;
    const auto depth = content.tracks[track].depth;
    for (auto index = track; depth && index-- > 0;)
        if (content.tracks[index].depth < depth)
            return index;
    return std::nullopt;
}

std::vector<std::size_t> DraftVisibleTracks(const DraftContent& content)
{
    std::vector<std::size_t> visible;
    for (std::size_t index = 0; index < content.tracks.size();) {
        visible.push_back(index);
        index = content.tracks[index].collapsed && DraftIsFolder(content, index) ?
            BranchEnd(content.tracks, index) : index + 1;
    }
    return visible;
}

bool ValidDraft(const DraftContent& content)
{
    if (!ValidText(content.title, MaxNameBytes, true) || content.tracks.size() > DraftTrackLimit)
        return false;
    std::set<ClipId> ids;
    int previousDepth = -1;
    for (const auto& track : content.tracks) {
        if (!ValidText(track.name, MaxNameBytes) || track.color > 0xffffff ||
            track.clips.size() > DraftClipLimit - ids.size() ||
            track.depth > DraftDepthLimit || int(track.depth) > previousDepth + 1)
            return false;
        previousDepth = track.depth;
        DraftTime end = 0;
        for (const auto& clip : track.clips) {
            if (!ValidClip(clip) || clip.start < end || !ids.insert(clip.id).second)
                return false;
            end = clip.start + clip.length;
        }
    }
    return true;
}

std::optional<DraftContent> LoadDraft(const std::filesystem::path& path)
{
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size == 0 || size > MaxDraftBytes)
        return std::nullopt;
    std::ifstream input(path, std::ios::binary);
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (!input.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) ||
        input.peek() != std::char_traits<char>::eof())
        return std::nullopt;
    return ParseDraft(bytes);
}

std::optional<DraftContent> ParseDraft(std::string_view bytes)
{
    if (bytes.empty() || bytes.size() > MaxDraftBytes || bytes.find('\0') != std::string_view::npos)
        return std::nullopt;
    tinyxml2::XMLDocument xml;
    if (xml.Parse(bytes.data(), bytes.size()) != tinyxml2::XML_SUCCESS)
        return std::nullopt;
    const auto* root = xml.RootElement();
    const int version = root ? root->IntAttribute("version") : 0;
    if (!root || std::string(root->Name()) != "harken_draft" || version < 1 || version > 2)
        return std::nullopt;
    DraftContent content;
    content.title = AttributeText(*root, "title");
    std::size_t clipCount = 0;
    for (auto* track = root->FirstChildElement(); track; track = track->NextSiblingElement()) {
        if (std::string(track->Name()) != "track" || content.tracks.size() >= DraftTrackLimit)
            return std::nullopt;
        DraftTrack model{AttributeText(*track, "name"), {}};
        if (track->Attribute("color") && track->QueryUnsignedAttribute("color", &model.color) != tinyxml2::XML_SUCCESS)
            return std::nullopt;
        unsigned depth = 0;
        if (track->Attribute("depth") &&
            (track->QueryUnsignedAttribute("depth", &depth) != tinyxml2::XML_SUCCESS || depth > DraftDepthLimit))
            return std::nullopt;
        model.depth = static_cast<std::uint8_t>(depth);
        model.collapsed = track->BoolAttribute("collapsed", false);
        for (auto* event = track->FirstChildElement(); event; event = event->NextSiblingElement()) {
            DraftClip clip;
            if (std::string(event->Name()) != "clip" || ++clipCount > DraftClipLimit || !LoadClip(*event, clip))
                return std::nullopt;
            model.clips.push_back(std::move(clip));
        }
        content.tracks.push_back(std::move(model));
    }
    return ValidDraft(content) ? std::optional<DraftContent>(std::move(content)) : std::nullopt;
}

std::string SerializeDraft(const DraftContent& content)
{
    tinyxml2::XMLDocument xml;
    auto* root = xml.NewElement("harken_draft");
    root->SetAttribute("version", 2);
    root->SetAttribute("title", content.title.c_str());
    xml.InsertEndChild(root);
    for (const auto& track : content.tracks) {
        auto* lane = xml.NewElement("track");
        lane->SetAttribute("name", track.name.c_str());
        if (track.color)
            lane->SetAttribute("color", track.color);
        if (track.depth)
            lane->SetAttribute("depth", static_cast<unsigned>(track.depth));
        if (track.collapsed)
            lane->SetAttribute("collapsed", true);
        root->InsertEndChild(lane);
        for (const auto& clip : track.clips) {
            auto* node = xml.NewElement("clip");
            node->SetAttribute("id", clip.id);
            node->SetAttribute("name", clip.name.c_str());
            node->SetAttribute("path", clip.path.c_str());
            node->SetAttribute("start", clip.start);
            node->SetAttribute("source_in", clip.sourceIn);
            node->SetAttribute("length", clip.length);
            node->SetAttribute("source_length", clip.sourceLength);
            node->SetAttribute("fade_in", clip.fadeIn);
            node->SetAttribute("fade_out", clip.fadeOut);
            node->SetAttribute("gain_db", clip.gainDb);
            if (clip.fadeInShape != FadeShape::Linear)
                node->SetAttribute("fade_in_shape", FadeShapeKey(clip.fadeInShape));
            if (clip.fadeOutShape != FadeShape::Linear)
                node->SetAttribute("fade_out_shape", FadeShapeKey(clip.fadeOutShape));
            lane->InsertEndChild(node);
        }
    }
    tinyxml2::XMLPrinter serialized(nullptr, true);
    xml.Print(&serialized);
    return std::string(serialized.CStr(), static_cast<std::size_t>(serialized.CStrSize() - 1));
}

bool SaveDraft(const std::filesystem::path& path, const DraftContent& content)
{
    if (path.empty() || !ValidDraft(content))
        return false;
    const std::string bytes = SerializeDraft(content);
    if (bytes.empty() || bytes.size() > MaxDraftBytes)
        return false;
    const auto target = path.u8string();
    static std::atomic<std::uint64_t> counter{0};
    const auto pending = target + ".pending-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
        std::to_string(++counter);
    Platform::FileSystem::StreamWriter output;
    if (!output.Open(pending, false, true))
        return false;
    const bool written = output.Write(bytes) && output.Flush();
    const bool closed = output.CloseChecked();
    if (written && closed && Platform::FileSystem::AtomicFileReplace(target, pending))
        return true;
    Platform::FileSystem::RemoveFile(pending);
    return false;
}

bool Draft::Reset(DraftContent content)
{
    if (!ValidDraft(content))
        return false;
    next_ = 1;
    for (const auto& track : content.tracks)
        for (const auto& clip : track.clips)
            next_ = std::max(next_, clip.id + 1);
    content_ = std::move(content);
    undo_.clear();
    redo_.clear();
    ++revision_;
    ++viewRevision_;
    return true;
}

bool Draft::Commit(DraftContent content)
{
    if (!ValidDraft(content))
        return false;
    if (undo_.size() == UndoLimit)
        undo_.erase(undo_.begin());
    undo_.push_back(std::move(content_));
    content_ = std::move(content);
    redo_.clear();
    ++revision_;
    return true;
}

bool Draft::Undo()
{
    if (undo_.empty())
        return false;
    redo_.push_back(std::move(content_));
    content_ = std::move(undo_.back());
    undo_.pop_back();
    ++revision_;
    return true;
}

bool Draft::Redo()
{
    if (redo_.empty())
        return false;
    undo_.push_back(std::move(content_));
    content_ = std::move(redo_.back());
    redo_.pop_back();
    ++revision_;
    return true;
}

std::optional<std::size_t> Draft::TrackOf(ClipId id) const
{
    for (std::size_t track = 0; track < content_.tracks.size(); ++track)
        for (const auto& clip : content_.tracks[track].clips)
            if (clip.id == id)
                return track;
    return std::nullopt;
}

const DraftClip* Draft::Find(ClipId id) const
{
    const auto track = TrackOf(id);
    if (!track)
        return nullptr;
    const auto& clips = content_.tracks[*track].clips;
    return &*std::find_if(clips.begin(), clips.end(), [id](const auto& clip) { return clip.id == id; });
}

bool Draft::CanPlace(const DraftClip& clip, std::size_t track) const
{
    if (!ValidClip(clip) || track > content_.tracks.size())
        return false;
    if (track == content_.tracks.size())
        return track < DraftTrackLimit;
    for (const auto& item : content_.tracks[track].clips)
        if (item.id != clip.id && item.start < clip.start + clip.length && clip.start < item.start + item.length)
            return false;
    return true;
}

bool Draft::Add(const std::vector<DraftSource>& sources, DraftTime start,
                std::optional<std::size_t> singleTrack, std::string group)
{
    if (sources.empty() || sources.size() > DraftTrackLimit ||
        (singleTrack && (sources.size() != 1 || *singleTrack >= content_.tracks.size())))
        return false;
    auto next = content_;
    auto candidate = next_;
    const bool grouped = !singleTrack && sources.size() > 1 && !group.empty();
    if (grouped)
        next.tracks.push_back({std::move(group), {}});
    for (const auto& source : sources) {
        DraftClip clip{candidate++, source.path, source.name, start, 0, source.duration, source.duration};
        if (!ValidClip(clip))
            return false;
        if (singleTrack) {
            auto& track = next.tracks[*singleTrack];
            track.clips.push_back(std::move(clip));
            SortClips(track);
        } else {
            next.tracks.push_back({clip.name, {std::move(clip)}});
            next.tracks.back().depth = grouped ? 1 : 0;
        }
    }
    if (!Commit(std::move(next)))
        return false;
    next_ = candidate;
    return true;
}

bool Draft::Move(ClipId id, std::size_t track, DraftTime start)
{
    const auto oldTrack = TrackOf(id);
    if (!oldTrack)
        return false;
    auto clip = *Find(id);
    if (*oldTrack == track && clip.start == start)
        return true;
    clip.start = start;
    if (!CanPlace(clip, track))
        return false;
    auto next = content_;
    auto& oldClips = next.tracks[*oldTrack].clips;
    oldClips.erase(std::find_if(oldClips.begin(), oldClips.end(), [id](const auto& item) { return item.id == id; }));
    if (track == next.tracks.size())
        next.tracks.push_back({clip.name, {}});
    next.tracks[track].clips.push_back(std::move(clip));
    SortClips(next.tracks[track]);
    return Commit(std::move(next));
}

bool Draft::Replace(ClipId id, const DraftClip& clip)
{
    const auto track = TrackOf(id);
    if (!track || clip.id != id || !CanPlace(clip, *track))
        return false;
    auto next = content_;
    auto& clips = next.tracks[*track].clips;
    *std::find_if(clips.begin(), clips.end(), [id](const auto& item) { return item.id == id; }) = clip;
    SortClips(next.tracks[*track]);
    return Commit(std::move(next));
}

bool Draft::Paste(DraftClip clip, std::size_t track, DraftTime start)
{
    clip.id = next_;
    clip.start = start;
    if (track >= content_.tracks.size() || !CanPlace(clip, track))
        return false;
    auto next = content_;
    next.tracks[track].clips.push_back(std::move(clip));
    SortClips(next.tracks[track]);
    if (!Commit(std::move(next)))
        return false;
    ++next_;
    return true;
}

bool Draft::CanSplit(ClipId id, DraftTime position) const
{
    const auto* clip = Find(id);
    return clip && position > clip->start && position < clip->start + clip->length &&
           position >= clip->start + clip->fadeIn && position <= clip->start + clip->length - clip->fadeOut;
}

bool Draft::Split(ClipId id, DraftTime position)
{
    if (!CanSplit(id, position))
        return false;
    auto next = content_;
    auto& clips = next.tracks[*TrackOf(id)].clips;
    auto first = std::find_if(clips.begin(), clips.end(), [id](const auto& item) { return item.id == id; });
    DraftClip second = *first;
    const auto trim = position - first->start;
    second.id = next_;
    second.start = position;
    second.sourceIn += trim;
    second.length -= trim;
    second.fadeIn = 0;
    first->length = trim;
    first->fadeOut = 0;
    clips.insert(std::next(first), std::move(second));
    if (!Commit(std::move(next)))
        return false;
    ++next_;
    return true;
}

bool Draft::Remove(ClipId id)
{
    const auto track = TrackOf(id);
    if (!track)
        return false;
    auto next = content_;
    auto& clips = next.tracks[*track].clips;
    clips.erase(std::find_if(clips.begin(), clips.end(), [id](const auto& item) { return item.id == id; }));
    return Commit(std::move(next));
}

bool Draft::AddTrack(std::string name)
{
    auto next = content_;
    next.tracks.push_back({std::move(name), {}});
    return Commit(std::move(next));
}

bool Draft::RemoveTrack(std::size_t track)
{
    if (track >= content_.tracks.size())
        return false;
    auto next = content_;
    next.tracks.erase(next.tracks.begin() + track, next.tracks.begin() + BranchEnd(next.tracks, track));
    return Commit(std::move(next));
}

bool Draft::AddChildTrack(std::size_t parent, std::string name)
{
    if (parent >= content_.tracks.size() || content_.tracks[parent].depth >= DraftDepthLimit)
        return false;
    auto next = content_;
    DraftTrack child{std::move(name), {}};
    child.depth = static_cast<std::uint8_t>(next.tracks[parent].depth + 1);
    next.tracks.insert(next.tracks.begin() + BranchEnd(next.tracks, parent), std::move(child));
    Expand(next.tracks, parent);
    return Commit(std::move(next));
}

bool Draft::WrapTrack(std::size_t track, std::string name)
{
    if (track >= content_.tracks.size())
        return false;
    auto next = content_;
    const auto end = BranchEnd(next.tracks, track);
    if (!ShiftBranch(next.tracks, track, end, 1))
        return false;
    DraftTrack folder{std::move(name), {}};
    folder.depth = static_cast<std::uint8_t>(next.tracks[track].depth - 1);
    next.tracks.insert(next.tracks.begin() + track, std::move(folder));
    return Commit(std::move(next));
}

bool Draft::MoveTrackInto(std::size_t track, std::optional<std::size_t> parent)
{
    const auto& tracks = content_.tracks;
    if (track >= tracks.size() || (parent && *parent >= tracks.size()))
        return false;
    const auto end = BranchEnd(tracks, track);
    if ((parent && *parent >= track && *parent < end) || DraftParent(content_, track) == parent)
        return false;
    auto next = content_;
    std::vector<DraftTrack> branch(std::make_move_iterator(next.tracks.begin() + track),
                                   std::make_move_iterator(next.tracks.begin() + end));
    next.tracks.erase(next.tracks.begin() + track, next.tracks.begin() + end);
    std::size_t position = next.tracks.size();
    int depth = 0;
    std::optional<std::size_t> folder;
    if (parent) {
        folder = *parent >= end ? *parent - (end - track) : *parent;
        position = BranchEnd(next.tracks, *folder);
        depth = next.tracks[*folder].depth + 1;
    }
    if (!ShiftBranch(branch, 0, branch.size(), depth - int(branch.front().depth)))
        return false;
    next.tracks.insert(next.tracks.begin() + position, std::make_move_iterator(branch.begin()),
                       std::make_move_iterator(branch.end()));
    if (folder)
        Expand(next.tracks, *folder);
    return Commit(std::move(next));
}

bool Draft::CanMoveTrack(std::size_t track, bool up) const
{
    const auto& tracks = content_.tracks;
    if (track >= tracks.size())
        return false;
    if (!up) {
        const auto end = BranchEnd(tracks, track);
        return end < tracks.size() && tracks[end].depth == tracks[track].depth;
    }
    for (auto index = track; index-- > 0;) {
        if (tracks[index].depth == tracks[track].depth)
            return true;
        if (tracks[index].depth < tracks[track].depth)
            return false;
    }
    return false;
}

bool Draft::MoveTrack(std::size_t track, bool up)
{
    if (!CanMoveTrack(track, up))
        return false;
    const auto& tracks = content_.tracks;
    std::size_t first = track, middle = BranchEnd(tracks, track), last = middle;
    if (up) {
        middle = track;
        last = BranchEnd(tracks, track);
        while (tracks[--first].depth != tracks[track].depth) {}
    } else {
        last = BranchEnd(tracks, middle);
    }
    auto next = content_;
    std::rotate(next.tracks.begin() + first, next.tracks.begin() + middle, next.tracks.begin() + last);
    return Commit(std::move(next));
}

bool Draft::SetCollapsed(std::size_t track, bool collapsed)
{
    if (track >= content_.tracks.size() || content_.tracks[track].collapsed == collapsed ||
        (collapsed && !DraftIsFolder(content_, track)))
        return false;
    content_.tracks[track].collapsed = collapsed;
    ++viewRevision_;
    return true;
}

bool Draft::SetTrackColor(std::size_t track, std::uint32_t color)
{
    if (track >= content_.tracks.size() || content_.tracks[track].color == color)
        return false;
    auto next = content_;
    next.tracks[track].color = color;
    return Commit(std::move(next));
}

bool Draft::ToggleTrackMute(std::size_t track)
{
    if (track >= content_.tracks.size())
        return false;
    auto next = content_;
    next.tracks[track].muted = !next.tracks[track].muted;
    return Commit(std::move(next));
}

bool Draft::ToggleTrackSolo(std::size_t track)
{
    if (track >= content_.tracks.size())
        return false;
    auto next = content_;
    next.tracks[track].solo = !next.tracks[track].solo;
    return Commit(std::move(next));
}

bool Draft::Reorder(std::size_t from, std::size_t to)
{
    if (from >= content_.tracks.size() || to >= content_.tracks.size() || from == to)
        return false;
    auto next = content_;
    auto track = std::move(next.tracks[from]);
    next.tracks.erase(next.tracks.begin() + from);
    next.tracks.insert(next.tracks.begin() + to, std::move(track));
    return Commit(std::move(next));
}

bool Draft::Rename(std::size_t track, std::string name)
{
    if (track >= content_.tracks.size() || content_.tracks[track].name == name)
        return false;
    auto next = content_;
    next.tracks[track].name = std::move(name);
    return Commit(std::move(next));
}

bool Draft::SetTitle(std::string name)
{
    if (content_.title == name)
        return false;
    auto next = content_;
    next.title = std::move(name);
    return Commit(std::move(next));
}

bool Draft::Relink(const std::string& path, const DraftSource& replacement)
{
    auto next = content_;
    bool changed = false;
    for (auto& track : next.tracks)
        for (auto& clip : track.clips)
            if (clip.path == path) {
                clip.path = replacement.path;
                clip.sourceLength = replacement.duration;
                changed = true;
            }
    return changed && Commit(std::move(next));
}

} // namespace harken::clippackage
