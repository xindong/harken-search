// Shared REAPER import, included by the Windows and macOS drop receivers.
#include "clippackage/ReaperDropPlan.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace harken::reaper {
namespace {
using namespace harken::clippackage;
namespace fs = std::filesystem;

constexpr char StateSection[] = "HarkenSearch";
constexpr std::uintmax_t MaxMediaBytes = 1024ull * 1024ull * 1024ull;

struct ReaperApi {
    ReaProject* (*EnumProjects)(int, char*, int) = nullptr;
    void (*GetProjectPathEx)(ReaProject*, char*, int) = nullptr;
    void (*GetSet_ArrangeView2)(ReaProject*, bool, int, int, double*, double*) = nullptr;
    int (*CountTracks)(ReaProject*) = nullptr;
    void (*InsertTrackInProject)(ReaProject*, int, int) = nullptr;
    MediaTrack* (*GetTrack)(ReaProject*, int) = nullptr;
    void (*DeleteTrack)(MediaTrack*) = nullptr;
    bool (*GetSetMediaTrackInfo_String)(MediaTrack*, const char*, char*, bool) = nullptr;
    double (*GetMediaTrackInfo_Value)(MediaTrack*, const char*) = nullptr;
    bool (*SetMediaTrackInfo_Value)(MediaTrack*, const char*, double) = nullptr;
    MediaTrack* (*GetTrackFromPoint)(int, int, int*) = nullptr;
    int (*ColorToNative)(int, int, int) = nullptr;
    MediaItem* (*AddMediaItemToTrack)(MediaTrack*) = nullptr;
    MediaItem_Take* (*AddTakeToMediaItem)(MediaItem*) = nullptr;
    bool (*GetSetMediaItemTakeInfo_String)(MediaItem_Take*, const char*, char*, bool) = nullptr;
    PCM_source* (*PCM_Source_CreateFromFile)(const char*) = nullptr;
    void (*PCM_Source_Destroy)(PCM_source*) = nullptr;
    bool (*SetMediaItemTake_Source)(MediaItem_Take*, PCM_source*) = nullptr;
    double (*GetMediaSourceLength)(PCM_source*, bool*) = nullptr;
    bool (*SetMediaItemInfo_Value)(MediaItem*, const char*, double) = nullptr;
    bool (*SetMediaItemTakeInfo_Value)(MediaItem_Take*, const char*, double) = nullptr;
    void (*SetExtState)(const char*, const char*, const char*, bool) = nullptr;
    void (*Undo_BeginBlock2)(ReaProject*) = nullptr;
    void (*Undo_EndBlock2)(ReaProject*, const char*, int) = nullptr;
    void (*PreventUIRefresh)(int) = nullptr;
    void (*TrackList_AdjustWindows)(bool) = nullptr;
    void (*UpdateArrange)() = nullptr;
};

ReaperApi api;
bool apiLoaded = false;
reaper_plugin_info_t* reaperHost = nullptr;
template<class Function>
bool Load(Function& function, const char* name)
{
    function = reinterpret_cast<Function>(reaperHost->GetFunc(name));
    return function != nullptr;
}

bool LoadReaper()
{
    if (apiLoaded)
        return true;
    apiLoaded = Load(api.EnumProjects, "EnumProjects") &&
           Load(api.GetProjectPathEx, "GetProjectPathEx") &&
           Load(api.GetSet_ArrangeView2, "GetSet_ArrangeView2") &&
           Load(api.CountTracks, "CountTracks") &&
           Load(api.InsertTrackInProject, "InsertTrackInProject") &&
           Load(api.GetTrack, "GetTrack") && Load(api.DeleteTrack, "DeleteTrack") &&
           Load(api.GetSetMediaTrackInfo_String, "GetSetMediaTrackInfo_String") &&
           Load(api.GetMediaTrackInfo_Value, "GetMediaTrackInfo_Value") &&
           Load(api.SetMediaTrackInfo_Value, "SetMediaTrackInfo_Value") &&
           Load(api.GetTrackFromPoint, "GetTrackFromPoint") &&
           Load(api.ColorToNative, "ColorToNative") &&
           Load(api.AddMediaItemToTrack, "AddMediaItemToTrack") &&
           Load(api.AddTakeToMediaItem, "AddTakeToMediaItem") &&
           Load(api.GetSetMediaItemTakeInfo_String, "GetSetMediaItemTakeInfo_String") &&
           Load(api.PCM_Source_CreateFromFile, "PCM_Source_CreateFromFile") &&
           Load(api.PCM_Source_Destroy, "PCM_Source_Destroy") &&
           Load(api.SetMediaItemTake_Source, "SetMediaItemTake_Source") &&
           Load(api.GetMediaSourceLength, "GetMediaSourceLength") &&
           Load(api.SetMediaItemInfo_Value, "SetMediaItemInfo_Value") &&
           Load(api.SetMediaItemTakeInfo_Value, "SetMediaItemTakeInfo_Value") &&
           Load(api.SetExtState, "SetExtState") &&
           Load(api.Undo_BeginBlock2, "Undo_BeginBlock2") && Load(api.Undo_EndBlock2, "Undo_EndBlock2") &&
           Load(api.PreventUIRefresh, "PreventUIRefresh") &&
           Load(api.TrackList_AdjustWindows, "TrackList_AdjustWindows") &&
           Load(api.UpdateArrange, "UpdateArrange");
    return apiLoaded;
}

// Last outcome, readable from ReaScript as ExtState HarkenSearch/clip_drop.
void Report(const char* key, const std::string& value)
{
    if (api.SetExtState)
        api.SetExtState(StateSection, key, value.c_str(), false);
}

ReaProject* CurrentProject()
{
    return api.EnumProjects(-1, nullptr, 0);
}

fs::path MediaRoot(ReaProject* project)
{
    std::string path(32768, '\0');
    if (!api.EnumProjects(-1, path.data(), static_cast<int>(path.size())) || project != CurrentProject())
        return {};
    path.resize(std::char_traits<char>::length(path.c_str()));
    if (!path.empty())
        return fs::u8path(path).parent_path();
    path.resize(32768, '\0');
    api.GetProjectPathEx(project, path.data(), static_cast<int>(path.size()));
    path.resize(std::char_traits<char>::length(path.c_str()));
    const auto root = fs::u8path(path);
    return root.is_absolute() ? root : fs::path{};
}

class MediaCopies {
public:
    MediaCopies() = default;
    MediaCopies(const MediaCopies&) = delete;
    MediaCopies& operator=(const MediaCopies&) = delete;
    ~MediaCopies()
    {
        if (keep)
            return;
        std::error_code error;
        for (const auto& file : created)
            fs::remove(file, error);
        if (!folder.empty())
            fs::remove(folder, error);
    }

    bool Prepare(const DraftContent& content, const fs::path& root)
    {
        std::error_code error;
        if (root.empty() || !root.is_absolute() || !fs::is_directory(root, error))
            return false;
        const auto sequence = std::chrono::steady_clock::now().time_since_epoch().count();
#ifdef _WIN32
        const auto processId = GetCurrentProcessId();
#else
        const auto processId = getpid();
#endif
        const auto path = root / ("Harken Clips-" + std::to_string(processId) +
                                  "-" + std::to_string(sequence));
        if (!fs::create_directory(path, error))
            return false;
        folder = path;
        for (const auto& track : content.tracks)
            for (const auto& clip : track.clips) {
                if (files.count(clip.path))
                    continue;
                const auto source = fs::u8path(clip.path);
                if (!source.is_absolute() || !fs::is_regular_file(source, error))
                    return false;
                const auto extension = source.extension();
                const auto bytes = fs::file_size(source, error);
                if (error || !bytes || bytes > MaxMediaBytes - totalBytes || extension.native().size() > 16)
                    return false;
                totalBytes += bytes;
                auto target = folder / ("source-" + std::to_string(files.size() + 1));
                target += extension;
                created.push_back(target);
                if (!fs::copy_file(source, target, error))
                    return false;
                files.emplace(clip.path, target.u8string());
            }
        return true;
    }

    const std::string& Path(const std::string& original) const { return files.at(original); }
    bool keep = false;

private:
    fs::path folder;
    std::vector<fs::path> created;
    std::map<std::string, std::string> files;
    std::uintmax_t totalBytes = 0;
};

// One undo step. Tracks made by a failed import are removed again.
class ImportUndo {
public:
    explicit ImportUndo(ReaProject* project) : project_(project)
    {
        tracks_.reserve(DraftTrackLimit);
        api.Undo_BeginBlock2(project_);
        api.PreventUIRefresh(1);
    }
    ~ImportUndo()
    {
        if (!committed)
            for (auto iter = tracks_.rbegin(); iter != tracks_.rend(); ++iter)
                api.DeleteTrack(*iter);
        api.PreventUIRefresh(-1);
        api.Undo_EndBlock2(project_, "Import Harken clip package", committed ? -1 : 0);
        api.TrackList_AdjustWindows(false);
        api.UpdateArrange();
    }
    void Add(MediaTrack* track) { tracks_.push_back(track); }
    bool committed = false;

private:
    ReaProject* project_;
    std::vector<MediaTrack*> tracks_;
};

bool PlaceClip(MediaTrack* track, const DraftClip& clip, const MediaCopies& copies, double anchor)
{
    struct PendingSource {
        PCM_source* pointer;
        ~PendingSource() { if (pointer) api.PCM_Source_Destroy(pointer); }
    } source{api.PCM_Source_CreateFromFile(copies.Path(clip.path).c_str())};
    if (!source.pointer)
        return false;
    const auto placement = ReaperPlacement(clip, anchor);
    bool beats = false;
    const double length = api.GetMediaSourceLength(source.pointer, &beats);
    if (beats || !std::isfinite(length) || length + 1e-5 < placement.sourceIn + placement.length)
        return false;
    auto* item = api.AddMediaItemToTrack(track);
    auto* take = item ? api.AddTakeToMediaItem(item) : nullptr;
    if (!take || !api.SetMediaItemTake_Source(take, source.pointer))
        return false;
    source.pointer = nullptr;
    auto takeName = clip.name;
    return api.GetSetMediaItemTakeInfo_String(take, "P_NAME", takeName.data(), true) &&
           api.SetMediaItemTakeInfo_Value(take, "D_STARTOFFS", placement.sourceIn) &&
           api.SetMediaItemTakeInfo_Value(take, "D_VOL", placement.gain) &&
           api.SetMediaItemInfo_Value(item, "D_POSITION", placement.position) &&
           api.SetMediaItemInfo_Value(item, "D_LENGTH", placement.length) &&
           api.SetMediaItemInfo_Value(item, "D_FADEINLEN", placement.fadeIn) &&
           api.SetMediaItemInfo_Value(item, "D_FADEOUTLEN", placement.fadeOut) &&
           api.SetMediaItemInfo_Value(item, "D_FADEINLEN_AUTO", -1) &&
           api.SetMediaItemInfo_Value(item, "D_FADEOUTLEN_AUTO", -1) &&
           api.SetMediaItemInfo_Value(item, "C_FADEINSHAPE", placement.fadeInShape) &&
           api.SetMediaItemInfo_Value(item, "C_FADEOUTSHAPE", placement.fadeOutShape) &&
           api.SetMediaItemInfo_Value(item, "D_FADEINDIR", 0) &&
           api.SetMediaItemInfo_Value(item, "D_FADEOUTDIR", 0) &&
           api.SetMediaItemInfo_Value(item, "C_BEATATTACHMODE", 0) &&
           api.SetMediaItemInfo_Value(item, "B_LOOPSRC", 0);
}

// Inserts the arrangement as new tracks before project track `insertAt`
// (or after the last track), starting at `anchor` seconds.
bool Import(const fs::path& transfer, ReaProject* project, double anchor, int insertAt)
{
    const auto content = LoadDraft(transfer);
    if (!content || DraftEnd(*content) <= 0 || project != CurrentProject())
        return false;
    MediaCopies copies;
    if (!copies.Prepare(*content, MediaRoot(project)) || project != CurrentProject())
        return false;
    const int count = api.CountTracks(project);
    int index = insertAt < 0 || insertAt > count ? count : insertAt;
    const auto folderChanges = ReaperFolderDepths(*content);
    ImportUndo undo(project);
    for (std::size_t lane = 0; lane < content->tracks.size(); ++lane) {
        const auto& source = content->tracks[lane];
        const int before = api.CountTracks(project);
        api.InsertTrackInProject(project, index, 0);
        if (api.CountTracks(project) != before + 1)
            return false;
        auto* track = api.GetTrack(project, index++);
        if (!track)
            return false;
        undo.Add(track);
        auto trackName = source.name;
        if (!api.GetSetMediaTrackInfo_String(track, "P_NAME", trackName.data(), true) ||
            !api.SetMediaTrackInfo_Value(track, "I_FOLDERDEPTH", folderChanges[lane]))
            return false;
        if (folderChanges[lane] > 0 && source.collapsed)
            api.SetMediaTrackInfo_Value(track, "I_FOLDERCOMPACT", 2);
        if (source.color)
            api.SetMediaTrackInfo_Value(track, "I_CUSTOMCOLOR",
                api.ColorToNative((source.color >> 16) & 255, (source.color >> 8) & 255, source.color & 255) |
                0x1000000);
        for (const auto& clip : source.clips)
            if (!PlaceClip(track, clip, copies, anchor))
                return false;
    }
    undo.committed = true;
    copies.keep = true;
    char receipt[160];
    std::snprintf(receipt, sizeof(receipt), "imported tracks=%zu at=%.6f index=%d",
                  content->tracks.size(), anchor, index - static_cast<int>(content->tracks.size()));
    Report("clip_drop", receipt);
    return true;
}

} // namespace
} // namespace harken::reaper
