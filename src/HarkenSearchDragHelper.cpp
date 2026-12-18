#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <ole2.h>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr int kMaxDragFiles = 32;
constexpr int kDragPathChars = 520;
constexpr LONG kPhaseDrag = 0;
constexpr LONG kPhaseNeedDecision = 1;
constexpr LONG kPhaseDrop = 2;
constexpr LONG kPhaseCancel = 3;

#pragma pack(push, 4)
struct DragIpc {
    volatile LONG phase;
    DWORD effect;
    LONG hr;
    LONG stage;
    LONG fileCount;
    volatile DWORD threadId;
    volatile LONG qc;
    volatile LONG dropArmed;
    wchar_t files[kMaxDragFiles][kDragPathChars];
};
#pragma pack(pop)
static_assert(sizeof(DragIpc) == 32 + 32 * 520 * sizeof(wchar_t), "DragIpc layout");

void DragLog(const wchar_t* fmt, ...) {
    wchar_t message[480];
    va_list args;
    va_start(args, fmt);
    _vsnwprintf_s(message, _countof(message), _TRUNCATE, fmt, args);
    va_end(args);
    wchar_t path[MAX_PATH];
    DWORD n = GetTempPathW(MAX_PATH, path);
    if (n == 0 || n >= MAX_PATH) return;
    wcscat_s(path, L"HarkenSearch_pt_spot.log");
    HANDLE file = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    wchar_t line[640];
    _snwprintf_s(line, _countof(line), _TRUNCATE, L"[%02u:%02u:%02u.%03u] %s\r\n",
        now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, message);
    char utf8[1400];
    int bytes = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8), nullptr, nullptr);
    if (bytes > 1) {
        DWORD wrote = 0;
        WriteFile(file, utf8, static_cast<DWORD>(bytes - 1), &wrote, nullptr);
    }
    CloseHandle(file);
}


void LogDropGeometry();

void LogDropTarget() {
    POINT cursor{};
    GetCursorPos(&cursor);
    HWND hwnd = WindowFromPoint(cursor);
    wchar_t cls[128] = L"?";
    if (hwnd) GetClassNameW(hwnd, cls, 128);
    DWORD pid = 0;
    if (hwnd) GetWindowThreadProcessId(hwnd, &pid);
    wchar_t exe[MAX_PATH] = L"?";
    HANDLE process = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (process) {
        DWORD size = MAX_PATH;
        QueryFullProcessImageNameW(process, 0, exe, &size);
        CloseHandle(process);
    }
    DragLog(L"helper drop target hwnd=%p class=%s pid=%lu exe=%s pt=%ld,%ld",
        hwnd, cls, pid, exe, cursor.x, cursor.y);
}

void ForceSyncFileRead(IDataObject* data) {
    if (!data) return;
    IDataObjectAsyncCapability* async = nullptr;
    if (FAILED(data->QueryInterface(IID_PPV_ARGS(&async))) || !async) return;
    async->SetAsyncMode(FALSE);
    async->Release();
}

void WaitUntilFileRead(IDataObject* data) {
    if (!data) return;
    IDataObjectAsyncCapability* async = nullptr;
    if (FAILED(data->QueryInterface(IID_PPV_ARGS(&async))) || !async) {
        DragLog(L"helper file read sync");
        return;
    }
    BOOL inOperation = FALSE;
    async->InOperation(&inOperation);
    DragLog(L"helper file read waiting=%d", inOperation ? 1 : 0);
    const DWORD started = GetTickCount();
    while (inOperation && GetTickCount() - started < 10000) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(15);
        async->InOperation(&inOperation);
    }
    DragLog(L"helper file read done waiting=%d", inOperation ? 1 : 0);
    async->Release();
}


LPARAM CursorMessagePoint() {
    POINT cursor{};
    GetCursorPos(&cursor);
    return MAKELPARAM(static_cast<WORD>(static_cast<SHORT>(cursor.x)), static_cast<WORD>(static_cast<SHORT>(cursor.y)));
}

DWORD WINAPI MovePump(LPVOID param) {
    auto* ipc = static_cast<DragIpc*>(param);
    while (ipc->stage == 4) {
        if (ipc->threadId != 0) {
            const bool down = ipc->dropArmed != 0;
            PostThreadMessageW(ipc->threadId, WM_MOUSEMOVE, down ? MK_LBUTTON : 0, CursorMessagePoint());
        }
        Sleep(25);
    }
    return 0;
}

class MediumDropSource : public IDropSource {
public:
    explicit MediumDropSource(DragIpc* ipc) : ipc_(ipc) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (!object) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *object = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG count = InterlockedDecrement(&refs_);
        if (count == 0) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escapePressed, DWORD keyState) override {
        if (!ipc_) return DRAGDROP_S_CANCEL;
        const LONG n = InterlockedIncrement(&ipc_->qc);
        if (n == 1) DragLog(L"helper drag tracking");
        if (escapePressed || ipc_->phase == kPhaseCancel) {
            ipc_->stage = 7;
            return DRAGDROP_S_CANCEL;
        }
        if (ipc_->phase != kPhaseDrop) return S_OK;
        ipc_->stage = 6;
        LogDropTarget();
        LogDropGeometry();
        return DRAGDROP_S_DROP;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
private:
    LONG refs_ = 1;
    DragIpc* ipc_ = nullptr;
};

void LogDropGeometry() {
    POINT cursor{};
    GetCursorPos(&cursor);
    BYTE keys[256]{};
    GetKeyboardState(keys);
    HWND root = WindowFromPoint(cursor);
    root = root ? GetAncestor(root, GA_ROOT) : nullptr;
    RECT playlist{};
    bool found = false;
    if (root) {
        struct Search {
            RECT* rect;
            bool* found;
        } search{&playlist, &found};
        EnumChildWindows(root, [](HWND hwnd, LPARAM param) -> BOOL {
            auto* search = reinterpret_cast<Search*>(param);
            wchar_t cls[64]{};
            wchar_t title[128]{};
            GetClassNameW(hwnd, cls, 64);
            GetWindowTextW(hwnd, title, 128);
            if (wcscmp(cls, L"DigiOverlayClass") != 0) return TRUE;
            if (wcsncmp(title, L"TTimeScroller", 13) != 0) return TRUE;
            GetWindowRect(hwnd, search->rect);
            *search->found = true;
            return FALSE;
        }, reinterpret_cast<LPARAM>(&search));
    }
    const bool inside = found && cursor.x >= playlist.left && cursor.x < playlist.right &&
        cursor.y >= playlist.top && cursor.y < playlist.bottom;
    DragLog(L"helper drop keys shift=%d ctrl=%d lbutton=%d cursor=%ld,%ld playlist=%d inside=%d rect=%ld,%ld-%ld,%ld",
        (keys[VK_SHIFT] & 0x80) ? 1 : 0,
        (keys[VK_CONTROL] & 0x80) ? 1 : 0,
        (keys[VK_LBUTTON] & 0x80) ? 1 : 0,
        cursor.x, cursor.y, found ? 1 : 0, inside ? 1 : 0,
        playlist.left, playlist.top, playlist.right, playlist.bottom);
}


HWND FindProToolsRoot(POINT screen) {
    struct Search {
        POINT screen;
        HWND root;
    } search{screen, nullptr};
    EnumWindows([](HWND hwnd, LPARAM param) -> BOOL {
        auto* search = reinterpret_cast<Search*>(param);
        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, 64);
        if (wcscmp(cls, L"DigiAppWndClass") != 0 || !IsWindowVisible(hwnd)) return TRUE;
        RECT rect{};
        GetWindowRect(hwnd, &rect);
        if (!PtInRect(&rect, search->screen)) return TRUE;
        search->root = hwnd;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.root;
}

void ClearDragTimeReference(const wchar_t* path) {
    HANDLE file = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DragLog(L"helper time clear open failed gle=%lu", GetLastError());
        return;
    }
    DWORD got = 0;
    BYTE header[12]{};
    if (!ReadFile(file, header, 12, &got, nullptr) || got != 12 || memcmp(header, "RIFF", 4) != 0) {
        CloseHandle(file);
        return;
    }
    for (int guard = 0; guard < 64; ++guard) {
        BYTE chunk[8]{};
        if (!ReadFile(file, chunk, 8, &got, nullptr) || got != 8) break;
        const DWORD size = *reinterpret_cast<DWORD*>(chunk + 4);
        LARGE_INTEGER dataPos{};
        if (!SetFilePointerEx(file, LARGE_INTEGER{}, &dataPos, FILE_CURRENT)) break;
        if (memcmp(chunk, "bext", 4) == 0 && size >= 346) {
            LARGE_INTEGER stampPos = dataPos;
            stampPos.QuadPart += 338;
            BYTE stamp[8]{};
            SetFilePointerEx(file, stampPos, nullptr, FILE_BEGIN);
            ReadFile(file, stamp, 8, &got, nullptr);
            unsigned long long value = 0;
            memcpy(&value, stamp, sizeof(value));
            BYTE zeros[8]{};
            DWORD wrote = 0;
            SetFilePointerEx(file, stampPos, nullptr, FILE_BEGIN);
            WriteFile(file, zeros, 8, &wrote, nullptr);
            DragLog(L"helper cleared bext time ref was=%llu", value);
            break;
        }
        LARGE_INTEGER next = dataPos;
        next.QuadPart += static_cast<LONGLONG>(size) + (size & 1);
        if (!SetFilePointerEx(file, next, nullptr, FILE_BEGIN)) break;
    }
    CloseHandle(file);
}

CLIPFORMAT ShellIdListClipboardFormat() {
    static const CLIPFORMAT format = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"Shell IDList Array"));
    return format;
}

IDataObject* CreateShellFileDataObject(const std::vector<std::wstring>& files) {
    if (files.empty()) return nullptr;

    std::vector<PIDLIST_ABSOLUTE> idLists;
    idLists.reserve(files.size());
    for (const auto& file : files) {
        PIDLIST_ABSOLUTE absolute = nullptr;
        const HRESULT parse = SHParseDisplayName(file.c_str(), nullptr, &absolute, SFGAO_FILESYSTEM, nullptr);
        if (FAILED(parse) || !absolute) {
            DragLog(L"helper Shell IDList parse failed hr=0x%08X", static_cast<unsigned>(parse));
            for (PIDLIST_ABSOLUTE idList : idLists) ILFree(idList);
            return nullptr;
        }
        idLists.push_back(absolute);
    }

    IShellItemArray* items = nullptr;
    const HRESULT itemsHr = SHCreateShellItemArrayFromIDLists(
        static_cast<UINT>(idLists.size()), const_cast<PCIDLIST_ABSOLUTE*>(idLists.data()), &items);
    for (PIDLIST_ABSOLUTE idList : idLists) ILFree(idList);
    if (FAILED(itemsHr) || !items) {
        DragLog(L"helper shell item array hr=0x%08X", static_cast<unsigned>(itemsHr));
        return nullptr;
    }

    IDataObject* shellData = nullptr;
    const HRESULT create = items->BindToHandler(nullptr, BHID_DataObject, IID_PPV_ARGS(&shellData));
    items->Release();
    DragLog(L"helper shell data object hr=0x%08X files=%u",
        static_cast<unsigned>(create), static_cast<unsigned>(files.size()));
    if (FAILED(create) || !shellData) {
        if (shellData) shellData->Release();
        return nullptr;
    }

    const CLIPFORMAT preferred = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    HGLOBAL memory = GlobalAlloc(GHND, sizeof(DWORD));
    if (memory) {
        auto* effect = static_cast<DWORD*>(GlobalLock(memory));
        if (effect) {
            *effect = DROPEFFECT_COPY;
            GlobalUnlock(memory);
            FORMATETC format{preferred, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            STGMEDIUM medium{};
            medium.tymed = TYMED_HGLOBAL;
            medium.hGlobal = memory;
            if (FAILED(shellData->SetData(&format, &medium, TRUE))) GlobalFree(memory);
        } else {
            GlobalFree(memory);
        }
    }
    return shellData;
}

class PlainHdropDataObject : public IDataObject {
public:
    explicit PlainHdropDataObject(std::vector<std::wstring> files) : files_(std::move(files)) {
        shellData_ = CreateShellFileDataObject(files_);
    }
    ~PlainHdropDataObject() {
        for (auto& stored : stored_) ReleaseStgMedium(&stored.medium);
        if (shellData_) shellData_->Release();
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** object) override {
        if (!object) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *object = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const LONG count = InterlockedDecrement(&refs_);
        if (count == 0) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
        if (!format || !medium) return E_INVALIDARG;
        if (format->cfFormat == ShellIdListClipboardFormat() && (format->tymed & TYMED_HGLOBAL)) {
            if (!shellData_) return DV_E_FORMATETC;
            FORMATETC shellFormat = *format;
            shellFormat.tymed = TYMED_HGLOBAL;
            const HRESULT result = shellData_->GetData(&shellFormat, medium);
            DragLog(L"helper IDataObject GetData Shell IDList Array hr=0x%08X",
                static_cast<unsigned>(result));
            return result;
        }
        if (format->cfFormat == CF_HDROP && (format->tymed & TYMED_HGLOBAL)) {
            size_t bytes = sizeof(DROPFILES) + sizeof(wchar_t);
            for (const auto& file : files_) bytes += (file.size() + 1) * sizeof(wchar_t);
            HGLOBAL memory = GlobalAlloc(GHND, bytes);
            if (!memory) return E_OUTOFMEMORY;
            auto* drop = static_cast<DROPFILES*>(GlobalLock(memory));
            if (!drop) {
                GlobalFree(memory);
                return E_OUTOFMEMORY;
            }
            drop->pFiles = sizeof(DROPFILES);
            drop->fWide = TRUE;
            POINT screen{};
            GetCursorPos(&screen);
            drop->pt = screen;
            drop->fNC = TRUE;
            DragLog(L"helper IDataObject GetData CF_HDROP files=%d bytes=%llu screen=%ld,%ld fNC=1",
                static_cast<int>(files_.size()), static_cast<unsigned long long>(bytes),
                screen.x, screen.y);
            auto* dest = reinterpret_cast<wchar_t*>(reinterpret_cast<BYTE*>(drop) + sizeof(DROPFILES));
            for (const auto& file : files_) {
                memcpy(dest, file.c_str(), (file.size() + 1) * sizeof(wchar_t));
                dest += file.size() + 1;
            }
            *dest = L'\0';
            GlobalUnlock(memory);
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = memory;
            medium->pUnkForRelease = nullptr;
            DragLog(L"helper IDataObject GetData CF_HDROP result=S_OK");
            return S_OK;
        }
        for (const auto& stored : stored_) {
            if (stored.format.cfFormat != format->cfFormat || stored.format.dwAspect != format->dwAspect ||
                stored.format.lindex != format->lindex || !(format->tymed & stored.medium.tymed)) continue;
            medium->tymed = stored.medium.tymed;
            medium->hGlobal = OleDuplicateData(stored.medium.hGlobal, stored.format.cfFormat, 0);
            medium->pUnkForRelease = nullptr;
            DragLog(L"helper IDataObject GetData stored format=%u tymed=%lu result=%s",
                static_cast<unsigned>(format->cfFormat), static_cast<unsigned long>(format->tymed),
                medium->hGlobal ? L"S_OK" : L"E_OUTOFMEMORY");
            return medium->hGlobal ? S_OK : E_OUTOFMEMORY;
        }
        DragLog(L"helper IDataObject GetData rejected format=%u tymed=%lu aspect=%lu lindex=%ld",
            static_cast<unsigned>(format->cfFormat), static_cast<unsigned long>(format->tymed),
            static_cast<unsigned long>(format->dwAspect), format->lindex);
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        if (!format) return E_INVALIDARG;
        HRESULT result = DV_E_FORMATETC;
        if (format->cfFormat == CF_HDROP) {
            result = (format->tymed & TYMED_HGLOBAL) ? S_OK : DV_E_TYMED;
        } else if (shellData_) {
            result = shellData_->QueryGetData(format);
        }
        if (InterlockedIncrement(&queryLogCount_) <= 16) {
            DragLog(L"helper IDataObject QueryGetData format=%u tymed=%lu aspect=%lu lindex=%ld hr=0x%08X",
                static_cast<unsigned>(format->cfFormat), static_cast<unsigned long>(format->tymed),
                static_cast<unsigned long>(format->dwAspect), format->lindex, static_cast<unsigned>(result));
        }
        return result;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out) out->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* format, STGMEDIUM* medium, BOOL release) override {
        if (!format || !medium || format->ptd) return E_INVALIDARG;
        if (format->cfFormat == CF_HDROP) return DV_E_FORMATETC;
        if (medium->tymed != TYMED_HGLOBAL || !medium->hGlobal) return DV_E_TYMED;
        STGMEDIUM stored = *medium;
        if (!release) {
            stored.hGlobal = OleDuplicateData(medium->hGlobal, format->cfFormat, 0);
            if (!stored.hGlobal) return E_OUTOFMEMORY;
            stored.pUnkForRelease = nullptr;
        }
        for (auto& existing : stored_) {
            if (existing.format.cfFormat == format->cfFormat && existing.format.dwAspect == format->dwAspect &&
                existing.format.lindex == format->lindex) {
                ReleaseStgMedium(&existing.medium);
                existing.format = *format;
                existing.medium = stored;
                return S_OK;
            }
        }
        stored_.push_back(Stored{*format, stored});
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** enumerator) override {
        if (!enumerator) return E_INVALIDARG;
        if (direction != DATADIR_GET) return E_NOTIMPL;
        if (shellData_) {
            const HRESULT result = shellData_->EnumFormatEtc(direction, enumerator);
            DragLog(L"helper IDataObject EnumFormatEtc shell hr=0x%08X", static_cast<unsigned>(result));
            return result;
        }
        FORMATETC fileFormat{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        const HRESULT result = SHCreateStdEnumFmtEtc(1, &fileFormat, enumerator);
        DragLog(L"helper IDataObject EnumFormatEtc fallback CF_HDROP hr=0x%08X", static_cast<unsigned>(result));
        return result;
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    struct Stored {
        FORMATETC format;
        STGMEDIUM medium;
    };
    LONG refs_ = 1;
    volatile LONG queryLogCount_ = 0;
    std::vector<std::wstring> files_;
    std::vector<Stored> stored_;
    IDataObject* shellData_ = nullptr;
};

IDataObject* CreatePlainHdropDataObject(DragIpc* ipc) {
    std::vector<std::wstring> files;
    const int count = ipc ? ipc->fileCount : 0;
    for (int index = 0; index < count && index < kMaxDragFiles; ++index) {
        if (ipc->files[index][0]) files.emplace_back(ipc->files[index]);
    }
    if (files.empty()) return nullptr;
    DragLog(L"helper plain hdrop files=%d", static_cast<int>(files.size()));
    return new PlainHdropDataObject(std::move(files));
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc < 2) return 2;
    HANDLE mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, argv[1]);
    LocalFree(argv);
    if (!mapping) return 3;
    auto* ipc = static_cast<DragIpc*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(DragIpc)));
    if (!ipc) {
        CloseHandle(mapping);
        return 4;
    }
    InterlockedExchange(&ipc->stage, 1);
    const HRESULT ole = OleInitialize(nullptr);
    InterlockedExchange(&ipc->stage, 2);
    if (FAILED(ole)) {
        ipc->hr = ole;
        UnmapViewOfFile(ipc);
        CloseHandle(mapping);
        return 5;
    }
    IDataObject* data = CreatePlainHdropDataObject(ipc);
    InterlockedExchange(&ipc->stage, data ? 3 : 30);
    if (!data) {
        ipc->hr = E_FAIL;
        OleUninitialize();
        UnmapViewOfFile(ipc);
        CloseHandle(mapping);
        return 6;
    }
    MediumDropSource* source = new MediumDropSource(ipc);
    DWORD effect = 0;
    MSG queued{};
    PeekMessageW(&queued, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    ipc->threadId = GetCurrentThreadId();
    InterlockedExchange(&ipc->stage, 4);
    HANDLE pump = CreateThread(nullptr, 0, MovePump, ipc, 0, nullptr);
    for (int index = 0; index < ipc->fileCount && index < kMaxDragFiles; ++index) {
        if (ipc->files[index][0]) ClearDragTimeReference(ipc->files[index]);
    }
    const HRESULT drag = DoDragDrop(data, source, DROPEFFECT_COPY, &effect);
    InterlockedExchange(&ipc->stage, 5);
    if (drag == DRAGDROP_S_DROP) WaitUntilFileRead(data);
    if (pump) {
        WaitForSingleObject(pump, 1000);
        CloseHandle(pump);
    }
    ipc->effect = effect;
    ipc->hr = drag;
    DragLog(L"helper drag done hr=0x%08X effect=%lu qc=%ld phase=%ld",
        static_cast<unsigned>(drag), effect, ipc->qc, ipc->phase);
    source->Release();
    data->Release();
    OleUninitialize();
    UnmapViewOfFile(ipc);
    CloseHandle(mapping);
    return drag == DRAGDROP_S_DROP && effect != 0 ? 0 : 1;
}
