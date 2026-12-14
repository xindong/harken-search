#include "ClipPackageDrop.h"

#include "ClipPackageImport.inl"

#include <windows.h>
#include <ole2.h>
#include <shellapi.h>

#include <cwchar>
#include <string>
#include <utility>
#include <vector>

namespace harken::reaper {
namespace {

constexpr wchar_t WindowClass[] = L"HarkenReaperClipPackageDrop";
constexpr wchar_t WindowTitle[] = L"Harken Clip Package Drop";
constexpr char ActionName[] = "Harken Search: Open clip package drop";
constexpr char CommandId[] = "HARKEN_CLIP_PACKAGE_DROP";
// REAPER's arrange view is the main window's child with this control id.
constexpr int ArrangeViewId = 1000;
// About ten seconds of REAPER timer ticks to find a registered drop target.
constexpr int HookAttempts = 300;

HINSTANCE module = nullptr;
HWND panel = nullptr;
int actionId = 0;
bool oleActive = false;
bool dropRegistered = false;
gaccel_register_t accelerator{};
std::wstring status;

void Publish(std::wstring message)
{
    status = std::move(message);
    if (panel)
        InvalidateRect(panel, nullptr, TRUE);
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
