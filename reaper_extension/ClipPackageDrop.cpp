#include "ClipPackageDrop.h"

#include "clippackage/ReaperDropPlan.h"

#include <windows.h>
#include <ole2.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace harken::reaper {
namespace {

using namespace harken::clippackage;
namespace fs = std::filesystem;

constexpr wchar_t WindowClass[] = L"HarkenReaperClipPackageDrop";
constexpr wchar_t WindowTitle[] = L"Harken Clip Package Drop";
constexpr char ActionName[] = "Harken Search: Open clip package drop";
constexpr char CommandId[] = "HARKEN_CLIP_PACKAGE_DROP";
constexpr char StateSection[] = "HarkenSearch";
constexpr std::uintmax_t MaxMediaBytes = 1024ull * 1024ull * 1024ull;
// REAPER's arrange view is the main window's child with this control id.
constexpr int ArrangeViewId = 1000;
// About ten seconds of REAPER timer ticks to find a registered drop target.
constexpr int HookAttempts = 300;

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
HINSTANCE module = nullptr;
HWND panel = nullptr;
int actionId = 0;
bool oleActive = false;
bool dropRegistered = false;
gaccel_register_t accelerator{};
std::wstring status;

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

void Publish(std::wstring message)
{
    status = std::move(message);
    if (panel)
        InvalidateRect(panel, nullptr, TRUE);
}

ReaProject* CurrentProject()
{
    return api.EnumProjects(-1, nullptr, 0);
}

HWND ArrangeView()
{
    return reaperHost && reaperHost->hwnd_main ? GetDlgItem(reaperHost->hwnd_main, ArrangeViewId) : nullptr;
}

// Time under a screen point of `window`, which shows the whole arrange range.
std::optional<double> TimeAt(HWND window, POINTL screen, ReaProject* project)
{
    POINT point{screen.x, screen.y};
    RECT region{};
    if (!window || !ScreenToClient(window, &point) || !GetClientRect(window, &region) || !PtInRect(&region, point))
        return std::nullopt;
    double begin = 0, end = 0;
    api.GetSet_ArrangeView2(project, false, 0, 0, &begin, &end);
    return ReaperDropTime(begin, end, point.x, region.right - region.left);
}

fs::path TransferPath(IDataObject* object)
{
    const auto registered = RegisterClipboardFormatW(ReaperDropClipboardFormat);
    if (!registered)
        return {};
    FORMATETC format{static_cast<CLIPFORMAT>(registered), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM storage{};
    if (!object || FAILED(object->GetData(&format, &storage)))
        return {};
    struct Medium {
        STGMEDIUM& storage;
        ~Medium() { ReleaseStgMedium(&storage); }
    } medium{storage};
    if (storage.tymed != TYMED_HGLOBAL)
        return {};
    const auto handle = reinterpret_cast<HDROP>(storage.hGlobal);
    if (DragQueryFileW(handle, 0xffffffffu, nullptr, 0) != 1)
        return {};
    const auto length = DragQueryFileW(handle, 0, nullptr, 0);
    if (!length || length >= 32768)
        return {};
    std::wstring name(length + 1, L'\0');
    if (!DragQueryFileW(handle, 0, name.data(), length + 1))
        return {};
    name.resize(length);
    fs::path path(name);
    return path.is_absolute() && _wcsicmp(path.extension().c_str(), L".harkenreaper") == 0 ? path : fs::path{};
}

bool HasTransfer(IDataObject* object)
{
    const auto registered = RegisterClipboardFormatW(ReaperDropClipboardFormat);
    FORMATETC format{static_cast<CLIPFORMAT>(registered), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return registered && object && object->QueryGetData(&format) == S_OK;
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
        const auto path = root / ("Harken Clips-" + std::to_string(GetCurrentProcessId()) +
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

// Project track index a drop at `screen` goes before; -1 appends.
int TrackIndexAt(POINTL screen)
{
    int info = 0;
    auto* track = api.GetTrackFromPoint(screen.x, screen.y, &info);
    if (!track)
        return -1;
    const int number = static_cast<int>(api.GetMediaTrackInfo_Value(track, "IP_TRACKNUMBER"));
    return number > 0 ? number - 1 : -1;
}

class Target final : public IDropTarget {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID type, void** out) override
    {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (type != IID_IUnknown && type != IID_IDropTarget) return E_NOINTERFACE;
        *out = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&references_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = InterlockedDecrement(&references_);
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* object, DWORD keys, POINTL point, DWORD* effect) override
    {
        try {
            project_ = TransferPath(object).empty() ? nullptr : CurrentProject();
            return DragOver(keys, point, effect);
        } catch (...) {
            project_ = nullptr;
            if (effect) *effect = DROPEFFECT_NONE;
            return S_OK;
        }
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL point, DWORD* effect) override
    {
        if (!effect) return E_POINTER;
        const bool copy = (*effect & DROPEFFECT_COPY) != 0;
        *effect = DROPEFFECT_NONE;
        try {
            if (!copy || !project_ || project_ != CurrentProject())
                return S_OK;
            const auto time = TimeAt(panel, point, project_);
            if (time) {
                *effect = DROPEFFECT_COPY;
                wchar_t position[120]{};
                std::swprintf(position, 120, L"Drop at %.3f s", *time);
                Publish(position);
            }
        } catch (...) {
            *effect = DROPEFFECT_NONE;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        project_ = nullptr;
        status.clear();
        if (panel) InvalidateRect(panel, nullptr, TRUE);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* object, DWORD, POINTL point, DWORD* effect) override
    {
        if (!effect) return E_POINTER;
        const bool copy = (*effect & DROPEFFECT_COPY) != 0;
        *effect = DROPEFFECT_NONE;
        const auto project = std::exchange(project_, nullptr);
        try {
            if (!copy || !project || project != CurrentProject())
                return S_OK;
            const auto path = TransferPath(object);
            const auto time = TimeAt(panel, point, project);
            if (!path.empty() && time && Import(path, project, *time, -1)) {
                *effect = DROPEFFECT_COPY;
                wchar_t message[96]{};
                std::swprintf(message, 96, L"Imported at %.3f s", *time);
                Publish(message);
            } else {
                Publish(L"Nothing imported. Check the project media folder and source files.");
            }
        } catch (...) {
            Publish(L"Nothing imported. Check the project media folder and source files.");
        }
        return S_OK;
    }
private:
    LONG references_ = 1;
    ReaProject* project_ = nullptr;
};

// Stands in for REAPER's own drop target on the arrange view: Harken clip
// packages are imported where they are dropped, everything else goes to REAPER
// unchanged.
class ArrangeTarget final : public IDropTarget {
public:
    ArrangeTarget(HWND window, IDropTarget* original) : window_(window), original_(original)
    {
        original_->AddRef();
    }
    HWND Window() const { return window_; }
    IDropTarget* Original() const { return original_; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID type, void** out) override
    {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (type != IID_IUnknown && type != IID_IDropTarget) return E_NOINTERFACE;
        *out = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&references_); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG remaining = InterlockedDecrement(&references_);
        if (!remaining) delete this;
        return remaining;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* object, DWORD keys, POINTL point, DWORD* effect) override
    {
        mine_ = false;
        try {
            mine_ = HasTransfer(object);
        } catch (...) {
            mine_ = false;
        }
        if (!mine_)
            return original_->DragEnter(object, keys, point, effect);
        project_ = CurrentProject();
        return DragOver(keys, point, effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys, POINTL point, DWORD* effect) override
    {
        if (!mine_)
            return original_->DragOver(keys, point, effect);
        if (!effect) return E_POINTER;
        const bool copy = (*effect & DROPEFFECT_COPY) != 0;
        *effect = DROPEFFECT_NONE;
        try {
            if (copy && project_ && project_ == CurrentProject() && TimeAt(ArrangeView(), point, project_))
                *effect = DROPEFFECT_COPY;
        } catch (...) {
            *effect = DROPEFFECT_NONE;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        if (!mine_)
            return original_->DragLeave();
        mine_ = false;
        project_ = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* object, DWORD keys, POINTL point, DWORD* effect) override
    {
        if (!mine_)
            return original_->Drop(object, keys, point, effect);
        mine_ = false;
        if (!effect) return E_POINTER;
        const bool copy = (*effect & DROPEFFECT_COPY) != 0;
        *effect = DROPEFFECT_NONE;
        const auto project = std::exchange(project_, nullptr);
        try {
            const auto time = copy && project && project == CurrentProject() ?
                TimeAt(ArrangeView(), point, project) : std::nullopt;
            const auto path = time ? TransferPath(object) : fs::path{};
            if (!path.empty() && Import(path, project, *time, TrackIndexAt(point)))
                *effect = DROPEFFECT_COPY;
            else
                Report("clip_drop", "nothing imported");
        } catch (...) {
            Report("clip_drop", "nothing imported");
        }
        return S_OK;
    }

private:
    ~ArrangeTarget() { original_->Release(); }
    LONG references_ = 1;
    HWND window_;
    IDropTarget* original_;
    ReaProject* project_ = nullptr;
    bool mine_ = false;
};

std::vector<ArrangeTarget*> arrangeHooks;
int hookAttempts = 0;
bool hookOle = false;
bool timerRegistered = false;

// RegisterDragDrop keeps the window's drop target in this window property.
IDropTarget* RegisteredTarget(HWND window)
{
    return window ? static_cast<IDropTarget*>(GetPropW(window, L"OleDropTargetInterface")) : nullptr;
}

// ReaScript entry with the same import a drop performs:
// reaper.HarkenImportClipPackage(path, position, trackIndex) -> bool.
bool ScriptImport(const char* transfer, double position, int index)
{
    try {
        if (!transfer || !LoadReaper() || !std::isfinite(position) || position < 0)
            return false;
        const auto path = fs::u8path(transfer);
        return path.is_absolute() && _wcsicmp(path.extension().c_str(), L".harkenreaper") == 0 &&
               Import(path, CurrentProject(), position, index);
    } catch (...) {
        return false;
    }
}

void* ScriptImportVarArg(void** arguments, int count)
{
    if (count < 3)
        return nullptr;
    return reinterpret_cast<void*>(static_cast<INT_PTR>(ScriptImport(
        static_cast<const char*>(arguments[0]), *static_cast<double*>(arguments[1]),
        static_cast<int>(reinterpret_cast<INT_PTR>(arguments[2])))));
}

BOOL CALLBACK CollectWindow(HWND window, LPARAM windows)
{
    reinterpret_cast<std::vector<HWND>*>(windows)->push_back(window);
    return TRUE;
}

// Wraps every drop target registered in REAPER's main window, whichever
// window REAPER registered: OLE hands a drop to the nearest registered
// ancestor of the window under the pointer.
bool HookArrange()
{
    if (!LoadReaper() || !reaperHost->hwnd_main)
        return false;
    if (!hookOle) {
        if (FAILED(OleInitialize(nullptr)))
            return false;
        hookOle = true;
    }
    std::vector<HWND> windows{reaperHost->hwnd_main};
    EnumChildWindows(reaperHost->hwnd_main, CollectWindow, reinterpret_cast<LPARAM>(&windows));
    std::string hooked;
    for (HWND window : windows) {
        auto* original = RegisteredTarget(window);
        if (!original)
            continue;
        auto* hook = new ArrangeTarget(window, original);
        if (FAILED(RevokeDragDrop(window))) {
            hook->Release();
            continue;
        }
        if (FAILED(RegisterDragDrop(window, hook))) {
            RegisterDragDrop(window, hook->Original());
            hook->Release();
            continue;
        }
        arrangeHooks.push_back(hook);
        char name[96]{};
        GetClassNameA(window, name, sizeof(name));
        hooked += (hooked.empty() ? "" : ",") + std::string(name);
    }
    if (!hooked.empty())
        Report("clip_drop_hook", hooked);
    return !arrangeHooks.empty();
}

void UnhookArrange()
{
    for (auto* hook : arrangeHooks) {
        const HWND window = hook->Window();
        if (IsWindow(window) && RegisteredTarget(window) == hook) {
            RevokeDragDrop(window);
            RegisterDragDrop(window, hook->Original());
        }
        hook->Release();
    }
    arrangeHooks.clear();
}

void HookTimer()
{
    if (!arrangeHooks.empty() || hookAttempts >= HookAttempts)
        return;
    ++hookAttempts;
    if (!HookArrange() && hookAttempts == HookAttempts)
        Report("clip_drop_hook", "none");
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_CLOSE) {
        ShowWindow(window, SW_HIDE);
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        auto dc = BeginPaint(window, &paint);
        RECT rect{};
        GetClientRect(window, &rect);
        FillRect(dc, &rect, GetSysColorBrush(COLOR_WINDOW));
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
        HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        const auto old = SelectObject(dc, font);
        InflateRect(&rect, -10, -8);
        const auto* text = status.empty() ? L"Drop a Harken clip package here" : status.c_str();
        DrawTextW(dc, text, -1, &rect, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
        SelectObject(dc, old);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool OpenPanel(int command, int)
{
    if (!actionId || command != actionId)
        return false;
    if (panel) {
        ShowWindow(panel, SW_SHOWNORMAL);
        return true;
    }
    if (!LoadReaper()) {
        MessageBoxW(reaperHost->hwnd_main, L"This REAPER version does not support Harken clip package import.",
                    WindowTitle, MB_OK | MB_ICONWARNING);
        return true;
    }
    if (FAILED(OleInitialize(nullptr)))
        return true;
    oleActive = true;
    WNDCLASSW windowClass{};
    windowClass.hInstance = module;
    windowClass.lpfnWndProc = WindowProc;
    windowClass.lpszClassName = WindowClass;
    windowClass.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&windowClass);
    panel = CreateWindowExW(WS_EX_TOOLWINDOW, WindowClass, WindowTitle, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU |
        WS_THICKFRAME, CW_USEDEFAULT, CW_USEDEFAULT, 550, 115, reaperHost->hwnd_main, nullptr, module, nullptr);
    if (panel) {
        auto* drop = new Target;
        dropRegistered = SUCCEEDED(RegisterDragDrop(panel, drop));
        drop->Release();
    }
    if (dropRegistered) {
        ShowWindow(panel, SW_SHOWNORMAL);
    } else {
        if (panel) DestroyWindow(panel);
        panel = nullptr;
        UnregisterClassW(WindowClass, module);
        OleUninitialize();
        oleActive = false;
        MessageBoxW(reaperHost->hwnd_main, L"The Harken drop area could not be opened.", WindowTitle,
                    MB_OK | MB_ICONWARNING);
    }
    return true;
}

void ExtensionsMenu(const char* name, HMENU menu, int flag)
{
    if (actionId && menu && name && flag == 0 && _stricmp(name, "Main extensions") == 0)
        AppendMenuW(menu, MF_STRING, actionId, WindowTitle);
}

} // namespace

void RegisterClipPackageDrop(HINSTANCE instance, reaper_plugin_info_t* host)
{
    reaperHost = host;
    module = instance;
    timerRegistered = host->Register("timer", reinterpret_cast<void*>(HookTimer)) != 0;
    host->Register("API_HarkenImportClipPackage", reinterpret_cast<void*>(ScriptImport));
    host->Register("APIvararg_HarkenImportClipPackage", reinterpret_cast<void*>(ScriptImportVarArg));
    host->Register("APIdef_HarkenImportClipPackage", const_cast<char*>(
        "bool\0const char*,double,int\0transferPath,position,trackIndex\0"
        "Imports a Harken clip package transfer file into the current project; trackIndex -1 appends."));
    actionId = host->Register("command_id", const_cast<char*>(CommandId));
    if (!actionId)
        return;
    accelerator.accel.cmd = static_cast<WORD>(actionId);
    accelerator.desc = ActionName;
    host->Register("gaccel", &accelerator);
    host->Register("hookcommand", reinterpret_cast<void*>(OpenPanel));
    host->Register("hookcustommenu", reinterpret_cast<void*>(ExtensionsMenu));
}

void UnregisterClipPackageDrop()
{
    if (!reaperHost)
        return;
    if (timerRegistered)
        reaperHost->Register("-timer", reinterpret_cast<void*>(HookTimer));
    reaperHost->Register("-API_HarkenImportClipPackage", reinterpret_cast<void*>(ScriptImport));
    reaperHost->Register("-APIvararg_HarkenImportClipPackage", reinterpret_cast<void*>(ScriptImportVarArg));
    UnhookArrange();
    if (hookOle)
        OleUninitialize();
    if (actionId) {
        reaperHost->Register("-hookcustommenu", reinterpret_cast<void*>(ExtensionsMenu));
        reaperHost->Register("-hookcommand", reinterpret_cast<void*>(OpenPanel));
        reaperHost->Register("-gaccel", &accelerator);
    }
    if (panel) {
        if (dropRegistered) RevokeDragDrop(panel);
        DestroyWindow(panel);
        UnregisterClassW(WindowClass, module);
    }
    if (oleActive)
        OleUninitialize();
    panel = nullptr;
    dropRegistered = oleActive = hookOle = timerRegistered = false;
    hookAttempts = 0;
    actionId = 0;
    reaperHost = nullptr;
}

}
