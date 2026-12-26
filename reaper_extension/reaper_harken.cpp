#include "reaper_plugin.h"
#include "ReaperBridgeProtocol.h"
#ifdef _WIN32
#include "ClipPackageDrop.h"
#endif
#include "clippackage/ClipPackageFormat.h"
#include "clippackage/ReaperProject.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <queue>
#include <string>
#include <unordered_set>
#include <vector>

static reaper_plugin_info_t* g_rec = nullptr;
#ifdef _WIN32
static volatile bool g_pipeRunning = false;
static HANDLE g_pipeThread = nullptr;
static int g_actionCmdId = 0;
static std::wstring g_pipeName = HarkenSearch::ReaperBridge::kDefaultPipeName;

struct InsertBatchRequest {
    std::vector<std::string> filePaths;
    HANDLE pipe = INVALID_HANDLE_VALUE;
};

static std::queue<InsertBatchRequest> g_insertQueue;
static std::mutex g_queueMutex;
#endif

using fn_InsertMedia = int (*)(const char*, int);
using fn_CountSelectedTracks = int (*)(ReaProject*);
using fn_GetSelectedTrack = MediaTrack* (*)(ReaProject*, int);
using fn_GetActiveTake = void* (*)(MediaItem*);
using fn_GetMediaItemTake_Source = PCM_source* (*)(void*);
using fn_GetMediaSourceType = void (*)(PCM_source*, char*, int);
using fn_GetCursorPosition = double (*)(void);
using fn_SetEditCurPos = void (*)(double, bool, bool);
using fn_CountMediaItems = int (*)(ReaProject*);
using fn_GetMediaItem = MediaItem* (*)(ReaProject*, int);
using fn_GetMediaItemInfo_Value = double (*)(MediaItem*, const char*);
using fn_SetMediaItemInfo_Value = bool (*)(MediaItem*, const char*, double);
using fn_GetMediaItemTrack = MediaTrack* (*)(MediaItem*);
using fn_DeleteTrackMediaItem = bool (*)(MediaTrack*, MediaItem*);
using fn_CountTracks = int (*)(ReaProject*);
using fn_GetTrack = MediaTrack* (*)(ReaProject*, int);
using fn_DeleteTrack = void (*)(MediaTrack*);
using fn_UpdateArrange = void (*)(void);
using fn_Undo_BeginBlock = void (*)(void);
using fn_Undo_EndBlock = void (*)(const char*, int);
using fn_ShowConsoleMsg = void (*)(const char*);

static fn_InsertMedia InsertMedia_fn = nullptr;
static fn_CountSelectedTracks CountSelectedTracks_fn = nullptr;
static fn_GetSelectedTrack GetSelectedTrack_fn = nullptr;
static fn_GetActiveTake GetActiveTake_fn = nullptr;
static fn_GetMediaItemTake_Source GetMediaItemTake_Source_fn = nullptr;
static fn_GetMediaSourceType GetMediaSourceType_fn = nullptr;
static fn_GetCursorPosition GetCursorPosition_fn = nullptr;
static fn_SetEditCurPos SetEditCurPos_fn = nullptr;
static fn_CountMediaItems CountMediaItems_fn = nullptr;
static fn_GetMediaItem GetMediaItem_fn = nullptr;
static fn_GetMediaItemInfo_Value GetMediaItemInfo_Value_fn = nullptr;
static fn_SetMediaItemInfo_Value SetMediaItemInfo_Value_fn = nullptr;
static fn_GetMediaItemTrack GetMediaItemTrack_fn = nullptr;
static fn_DeleteTrackMediaItem DeleteTrackMediaItem_fn = nullptr;
static fn_CountTracks CountTracks_fn = nullptr;
static fn_GetTrack GetTrack_fn = nullptr;
static fn_DeleteTrack DeleteTrack_fn = nullptr;
static fn_UpdateArrange UpdateArrange_fn = nullptr;
static fn_Undo_BeginBlock Undo_BeginBlock_fn = nullptr;
static fn_Undo_EndBlock Undo_EndBlock_fn = nullptr;
static fn_ShowConsoleMsg ShowConsoleMsg_fn = nullptr;

#define LOAD_API(name) *(void**)&name##_fn = g_rec->GetFunc(#name)

static bool LoadReaperAPI() {
    LOAD_API(InsertMedia);
    LOAD_API(CountSelectedTracks);
    LOAD_API(GetSelectedTrack);
    LOAD_API(GetActiveTake);
    LOAD_API(GetMediaItemTake_Source);
    LOAD_API(GetMediaSourceType);
    LOAD_API(GetCursorPosition);
    LOAD_API(SetEditCurPos);
    LOAD_API(CountMediaItems);
    LOAD_API(GetMediaItem);
    LOAD_API(GetMediaItemInfo_Value);
    LOAD_API(SetMediaItemInfo_Value);
    LOAD_API(GetMediaItemTrack);
    LOAD_API(DeleteTrackMediaItem);
    LOAD_API(CountTracks);
    LOAD_API(GetTrack);
    LOAD_API(DeleteTrack);
    LOAD_API(UpdateArrange);
    LOAD_API(Undo_BeginBlock);
    LOAD_API(Undo_EndBlock);
    LOAD_API(ShowConsoleMsg);
    return InsertMedia_fn && GetCursorPosition_fn && SetEditCurPos_fn &&
           CountMediaItems_fn && GetMediaItem_fn && GetMediaItemInfo_Value_fn &&
           SetMediaItemInfo_Value_fn && GetMediaItemTrack_fn &&
           DeleteTrackMediaItem_fn && CountTracks_fn && GetTrack_fn && DeleteTrack_fn;
}
#ifdef _WIN32
static void PipeWriteResponse(HANDLE pipe, const std::string& message) {
    if (pipe == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(pipe, message.data(), static_cast<DWORD>(message.size()), &written, nullptr);
    FlushFileBuffers(pipe);
}

static bool ReadPipeMessage(HANDLE pipe, std::string& message) {
    message.clear();
    char buffer[4096];
    for (;;) {
        DWORD bytesRead = 0;
        const BOOL ok = ReadFile(pipe, buffer, sizeof(buffer), &bytesRead, nullptr);
        if (bytesRead > 0) message.append(buffer, bytesRead);
        if (ok) return !message.empty();
        if (GetLastError() != ERROR_MORE_DATA ||
            message.size() > HarkenSearch::ReaperBridge::kMaxProtocolMessageBytes) {
            return false;
        }
    }
}

static std::wstring ResolvePipeName() {
    std::wstring value(32768, L'\0');
    const DWORD length = GetEnvironmentVariableW(
        L"ARIS_REAPER_BRIDGE_PIPE_NAME", value.data(), static_cast<DWORD>(value.size()));
    if (length > 0 && length < value.size()) {
        value.resize(length);
        if (value.rfind(L"\\\\.\\pipe\\", 0) == 0) return value;
    }
    return HarkenSearch::ReaperBridge::kDefaultPipeName;
}

static bool Utf8FileExists(const std::string& path) {
    if (path.empty()) return false;
    const int size = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()),
        nullptr, 0);
    if (size <= 0) return false;
    std::wstring wide(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()),
            wide.data(), size) != size) {
        return false;
    }
    const DWORD attributes = GetFileAttributesW(wide.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static DWORD WINAPI PipeServerThread(LPVOID) {
    constexpr DWORD kPipeBufferSize = 1024 * 1024;
    while (g_pipeRunning) {
        HANDLE pipe = CreateNamedPipeW(
            g_pipeName.c_str(), PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES, kPipeBufferSize, kPipeBufferSize, 100, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(200);
            continue;
        }
        if (!ConnectNamedPipe(pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) {
            CloseHandle(pipe);
            continue;
        }

        std::string request;
        if (ReadPipeMessage(pipe, request)) {
            std::string requestedProtocol;
            std::string requestedArchitecture;
            std::string requestedManifest;
            if (HarkenSearch::ReaperBridge::ParseHelloRequest(
                    request, requestedProtocol, requestedArchitecture, requestedManifest)) {
                if (requestedProtocol != std::to_string(HarkenSearch::ReaperBridge::kProtocolVersion)) {
                    PipeWriteResponse(pipe, "ERR|PROTOCOL|" +
                        std::to_string(HarkenSearch::ReaperBridge::kProtocolVersion) + "\n");
                } else if (requestedArchitecture != HarkenSearch::ReaperBridge::CurrentArchitecture()) {
                    PipeWriteResponse(pipe, "ERR|ARCH|" +
                        HarkenSearch::ReaperBridge::CurrentArchitecture() + "\n");
                } else if (requestedManifest != HarkenSearch::ReaperBridge::kBridgeManifest) {
                    PipeWriteResponse(pipe, "ERR|MANIFEST|" +
                        std::string(HarkenSearch::ReaperBridge::kBridgeManifest) + "\n");
                } else {
                    PipeWriteResponse(pipe, HarkenSearch::ReaperBridge::BuildHelloResponse(g_actionCmdId));
                }
            } else if (HarkenSearch::ReaperBridge::TrimProtocolLine(request) == "PING") {
                PipeWriteResponse(pipe, HarkenSearch::ReaperBridge::BuildHelloResponse(g_actionCmdId));
            } else {
                std::vector<std::string> filePaths;
                std::string error;
                if (HarkenSearch::ReaperBridge::ParseInsertBatchRequest(request, filePaths, error)) {
                    std::lock_guard<std::mutex> lock(g_queueMutex);
                    g_insertQueue.push({std::move(filePaths), pipe});
                    pipe = INVALID_HANDLE_VALUE;
                } else {
                    PipeWriteResponse(pipe, "ERR|PROTOCOL|" + error + "\n");
                }
            }
        }
        if (pipe != INVALID_HANDLE_VALUE) {
            DisconnectNamedPipe(pipe);
            CloseHandle(pipe);
        }
    }
    return 0;
}

#else
static bool Utf8FileExists(const std::string& path) {
    std::error_code ec;
    return !path.empty() && path[0] == '/' && path.find('\0') == std::string::npos &&
        std::filesystem::is_regular_file(std::filesystem::u8path(path), ec);
}
#endif

static std::unordered_set<MediaItem*> SnapshotItems() {
    std::unordered_set<MediaItem*> items;
    const int count = CountMediaItems_fn(nullptr);
    for (int index = 0; index < count; ++index) {
        if (MediaItem* item = GetMediaItem_fn(nullptr, index)) items.insert(item);
    }
    return items;
}

static std::unordered_set<MediaTrack*> SnapshotTracks() {
    std::unordered_set<MediaTrack*> tracks;
    const int count = CountTracks_fn(nullptr);
    for (int index = 0; index < count; ++index) {
        if (MediaTrack* track = GetTrack_fn(nullptr, index)) tracks.insert(track);
    }
    return tracks;
}

static std::vector<MediaItem*> FindNewItems(
    const std::unordered_set<MediaItem*>& before)
{
    std::vector<MediaItem*> result;
    const int count = CountMediaItems_fn(nullptr);
    for (int index = 0; index < count; ++index) {
        MediaItem* item = GetMediaItem_fn(nullptr, index);
        if (item && before.find(item) == before.end()) result.push_back(item);
    }
    return result;
}

static std::vector<HarkenSearch::ReaperBridge::ItemSpan> ReadSpans(
    const std::vector<MediaItem*>& items)
{
    std::vector<HarkenSearch::ReaperBridge::ItemSpan> spans;
    spans.reserve(items.size());
    for (MediaItem* item : items) {
        const double start = GetMediaItemInfo_Value_fn(item, "D_POSITION");
        const double length = GetMediaItemInfo_Value_fn(item, "D_LENGTH");
        spans.push_back({start, start + length});
    }
    return spans;
}

static void RollBackBatch(
    const std::vector<MediaItem*>& createdItems,
    const std::unordered_set<MediaTrack*>& tracksBefore,
    double originalCursor)
{
    for (auto it = createdItems.rbegin(); it != createdItems.rend(); ++it) {
        MediaItem* item = *it;
        if (item) {
            if (MediaTrack* track = GetMediaItemTrack_fn(item)) {
                DeleteTrackMediaItem_fn(track, item);
            }
        }
    }
    for (int index = CountTracks_fn(nullptr) - 1; index >= 0; --index) {
        MediaTrack* track = GetTrack_fn(nullptr, index);
        if (track && tracksBefore.find(track) == tracksBefore.end()) {
            DeleteTrack_fn(track);
        }
    }
    SetEditCurPos_fn(originalCursor, false, false);
    if (UpdateArrange_fn) UpdateArrange_fn();
}

static bool InsertBatchAtEditCursor(
    const std::vector<std::string>& filePaths,
    double& firstStart,
    double& finalEnd,
    std::string& error)
{
    error.clear();
    MediaTrack* projectTrack = nullptr;
    const bool insertsProject = std::any_of(filePaths.begin(), filePaths.end(), [](const std::string& path) {
        return harken::reaper_project::IsProjectPath(path);
    });
    if (insertsProject) {
        if (!CountSelectedTracks_fn || !GetSelectedTrack_fn || !GetActiveTake_fn ||
            !GetMediaItemTake_Source_fn || !GetMediaSourceType_fn) {
            error = "REAPER 无法插入原生工程";
            return false;
        }
        if (CountSelectedTracks_fn(nullptr) == 1) projectTrack = GetSelectedTrack_fn(nullptr, 0);
        if (!projectTrack) {
            error = "请在 REAPER 只选中一条目标轨道";
            return false;
        }
    }
    for (const std::string& path : filePaths) {
        if (!Utf8FileExists(path)) {
            error = "文件不存在或不可读：" + path;
            return false;
        }
    }

    const double originalCursor = GetCursorPosition_fn();
    double nextCursor = originalCursor;
    firstStart = originalCursor;
    finalEnd = originalCursor;
    const auto tracksBefore = SnapshotTracks();
    std::vector<MediaItem*> createdItems;
    if (Undo_BeginBlock_fn) Undo_BeginBlock_fn();

    for (std::size_t fileIndex = 0; fileIndex < filePaths.size(); ++fileIndex) {
        SetEditCurPos_fn(nextCursor, false, false);
        const auto itemsBefore = SnapshotItems();
        const int inserted = InsertMedia_fn(filePaths[fileIndex].c_str(), 0);
        std::vector<MediaItem*> newItems = FindNewItems(itemsBefore);
        createdItems.insert(createdItems.end(), newItems.begin(), newItems.end());
        const bool nativeProject = harken::reaper_project::IsProjectPath(filePaths[fileIndex]);
        if (nativeProject && inserted > 0 && newItems.size() == 1) {
            char sourceType[64]{};
            if (auto* take = GetActiveTake_fn(newItems.front())) {
                if (auto* source = GetMediaItemTake_Source_fn(take))
                    GetMediaSourceType_fn(source, sourceType, sizeof(sourceType));
            }
            if (GetMediaItemTrack_fn(newItems.front()) != projectTrack || std::string_view(sourceType) != "RPP_PROJECT") {
                error = "REAPER 未在所选轨道插入可编辑的工程";
                RollBackBatch(createdItems, tracksBefore, originalCursor);
                if (Undo_EndBlock_fn) Undo_EndBlock_fn("Harken Search: REAPER batch rolled back", -1);
                return false;
            }
        }
        if (inserted <= 0 || newItems.empty() || (nativeProject && newItems.size() != 1)) {
            error = "REAPER 插入第 " + std::to_string(fileIndex + 1) + " 个文件失败";
            RollBackBatch(createdItems, tracksBefore, originalCursor);
            if (Undo_EndBlock_fn) Undo_EndBlock_fn("Harken Search: REAPER batch rolled back", -1);
            return false;
        }

        auto placement = HarkenSearch::ReaperBridge::EvaluatePlacement(nextCursor, ReadSpans(newItems));
        if (!placement.valid) {
            error = placement.error;
            RollBackBatch(createdItems, tracksBefore, originalCursor);
            if (Undo_EndBlock_fn) Undo_EndBlock_fn("Harken Search: REAPER batch rolled back", -1);
            return false;
        }
        if (placement.correction > 0.0) {
            for (MediaItem* item : newItems) {
                const double position = GetMediaItemInfo_Value_fn(item, "D_POSITION");
                if (!SetMediaItemInfo_Value_fn(item, "D_POSITION",
                                               position + placement.correction)) {
                    error = "无法校正 REAPER 插入位置";
                    RollBackBatch(createdItems, tracksBefore, originalCursor);
                    if (Undo_EndBlock_fn) Undo_EndBlock_fn("Harken Search: REAPER batch rolled back", -1);
                    return false;
                }
            }
            placement = HarkenSearch::ReaperBridge::EvaluatePlacement(nextCursor, ReadSpans(newItems));
        }
        if (!placement.valid || placement.actualStart + 1.0e-9 < nextCursor) {
            error = "插入结果位于发送前编辑指针之前";
            RollBackBatch(createdItems, tracksBefore, originalCursor);
            if (Undo_EndBlock_fn) Undo_EndBlock_fn("Harken Search: REAPER batch rolled back", -1);
            return false;
        }
        if (fileIndex == 0) firstStart = placement.actualStart;
        finalEnd = placement.actualEnd;
        nextCursor = placement.nextCursor;
    }

    SetEditCurPos_fn(nextCursor, false, false);
    if (Undo_EndBlock_fn) Undo_EndBlock_fn("Harken Search: Insert Media Batch", -1);
    if (UpdateArrange_fn) UpdateArrange_fn();
    return true;
}

#ifdef _WIN32
static void ProcessInsertQueue() {
    for (;;) {
        InsertBatchRequest request;
        {
            std::lock_guard<std::mutex> lock(g_queueMutex);
            if (g_insertQueue.empty()) break;
            request = std::move(g_insertQueue.front());
            g_insertQueue.pop();
        }
        double firstStart = 0.0;
        double finalEnd = 0.0;
        std::string error;
        const bool success = InsertBatchAtEditCursor(
            request.filePaths, firstStart, finalEnd, error);
        if (request.pipe != INVALID_HANDLE_VALUE) {
            if (success) {
                PipeWriteResponse(request.pipe,
                    HarkenSearch::ReaperBridge::BuildInsertBatchSuccessResponse(
                        static_cast<int>(request.filePaths.size()), firstStart, finalEnd));
            } else {
                PipeWriteResponse(request.pipe, "ERR|INSERT|" + error + "\n");
            }
            DisconnectNamedPipe(request.pipe);
            CloseHandle(request.pipe);
        }
    }
}

static bool OnAction(int command, int) {
    if (command != g_actionCmdId) return false;
    ProcessInsertQueue();
    return true;
}

static void OnTimer() { ProcessInsertQueue(); }
static bool HookCommand(int command, int flag) { return OnAction(command, flag); }

static bool RegisterProjectExportAction(HINSTANCE instance, int resourceId, const char* filename) {
    using GetResourcePath = const char* (*)();
    using AddRemoveReaScript = int (*)(bool, int, const char*, bool);
    auto resourcePath = reinterpret_cast<GetResourcePath>(g_rec->GetFunc("GetResourcePath"));
    auto registerScript = reinterpret_cast<AddRemoveReaScript>(g_rec->GetFunc("AddRemoveReaScript"));
    const auto embedded = FindResourceW(instance, MAKEINTRESOURCEW(resourceId), MAKEINTRESOURCEW(10));
    if (!resourcePath || !registerScript || !embedded) return false;
    try {
        const auto bytes = static_cast<const char*>(LockResource(LoadResource(instance, embedded)));
        const auto size = SizeofResource(instance, embedded);
        if (!bytes || !size) return false;
        namespace fs = std::filesystem;
        const auto directory = fs::u8path(resourcePath()) / "Scripts" / "HarkenSearch";
        fs::create_directories(directory);
        const auto script = directory / filename;
        std::string existing;
        if (fs::is_regular_file(script) && fs::file_size(script) == size) {
            std::ifstream file(script, std::ios::binary);
            existing.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
        }
        if (std::string_view(existing) != std::string_view(bytes, size)) {
            auto temporary = script;
            temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
            std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
            file.write(bytes, size);
            file.close();
            if (!file || !MoveFileExW(temporary.c_str(), script.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                std::error_code ignored;
                fs::remove(temporary, ignored);
                return false;
            }
        }
        return registerScript(true, 0, script.u8string().c_str(), true) != 0;
    } catch (...) {
        return false;
    }
}

extern "C" __declspec(dllexport)
int ReaperPluginEntry(HINSTANCE instance, reaper_plugin_info_t* rec) {
    if (!rec) {
        harken::reaper::UnregisterClipPackageDrop();
        g_pipeRunning = false;
        HANDLE wake = CreateFileW(g_pipeName.c_str(), GENERIC_READ | GENERIC_WRITE,
                                  0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (wake != INVALID_HANDLE_VALUE) {
            const char quit[] = "QUIT\n";
            DWORD written = 0;
            WriteFile(wake, quit, sizeof(quit) - 1, &written, nullptr);
            CloseHandle(wake);
        }
        if (g_pipeThread) {
            WaitForSingleObject(g_pipeThread, 3000);
            CloseHandle(g_pipeThread);
            g_pipeThread = nullptr;
        }
        std::lock_guard<std::mutex> lock(g_queueMutex);
        while (!g_insertQueue.empty()) {
            InsertBatchRequest& request = g_insertQueue.front();
            if (request.pipe != INVALID_HANDLE_VALUE) {
                PipeWriteResponse(request.pipe, "ERR|UNLOAD|REAPER 扩展正在卸载\n");
                DisconnectNamedPipe(request.pipe);
                CloseHandle(request.pipe);
            }
            g_insertQueue.pop();
        }
        return 0;
    }

    g_rec = rec;
    g_pipeName = ResolvePipeName();
    if (!LoadReaperAPI()) return 0;

    static gaccel_register_t action = {};
    action.accel.fVirt = 0;
    action.accel.key = 0;
    action.accel.cmd = 0;
    action.desc = "Harken Search: Insert Media Batch from Pipe";
    g_actionCmdId = rec->Register("command_id", (void*)"Harken Search: Insert Media Batch from Pipe");
    if (g_actionCmdId) {
        action.accel.cmd = static_cast<WORD>(g_actionCmdId);
        rec->Register("gaccel", &action);
    }
    rec->Register("hookcommand", (void*)HookCommand);
    rec->Register("timer", (void*)OnTimer);
    g_pipeRunning = true;
    g_pipeThread = CreateThread(nullptr, 0, PipeServerThread, nullptr, 0, nullptr);
    if (harken::clippackage::AppEnabled && g_pipeThread)
        harken::reaper::RegisterClipPackageDrop(instance, rec);

    if (g_pipeThread &&
        (!RegisterProjectExportAction(instance, 101, "Harken_ExportProject.lua") ||
         !RegisterProjectExportAction(instance, 102, "Harken_ExportProjectToFolder.lua")) && ShowConsoleMsg_fn)
        ShowConsoleMsg_fn("[Harken Search] Could not register the project export actions\n");

    if (ShowConsoleMsg_fn) {
        const std::string message = "[Harken Search] REAPER bridge " +
            std::string(HarkenSearch::ReaperBridge::kBridgeVersion) + " protocol " +
            std::to_string(HarkenSearch::ReaperBridge::kProtocolVersion) + " loaded\n";
        ShowConsoleMsg_fn(message.c_str());
    }
    return g_pipeThread ? 1 : 0;
}

#else
// REAPER's API may only be called on the host main thread. The main run
// loop services the request and returns the same verified v3 batch receipt.
namespace {
CFMessagePortRef port = nullptr;
CFRunLoopSourceRef source = nullptr;

std::string ProcessMacRequest(std::string_view request) {
    using namespace HarkenSearch::ReaperBridge;
    if (request == BuildHelloRequest()) return BuildHelloResponse(0);
    std::vector<std::string> paths;
    std::string error;
    if (!ParseInsertBatchRequest(request, paths, error)) return "ERR|PROTOCOL|" + error;
    for (const auto& path : paths) {
        if (harken::reaper_project::IsProjectPath(path)) return "ERR|INSERT|audio files only";
    }
    double start = 0, end = 0;
    if (!InsertBatchAtEditCursor(paths, start, end, error)) return "ERR|INSERT|" + error;
    return BuildInsertBatchSuccessResponse(static_cast<int>(paths.size()), start, end);
}

CFDataRef Receive(CFMessagePortRef, SInt32, CFDataRef data, void*) {
    if (!data || CFDataGetLength(data) <= 0 ||
        CFDataGetLength(data) > HarkenSearch::ReaperBridge::kMaxProtocolMessageBytes) return nullptr;
    try {
        auto response = ProcessMacRequest({reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
                                          static_cast<size_t>(CFDataGetLength(data))});
        return CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(response.data()), response.size());
    } catch (...) { return nullptr; }
}
} // namespace

bool StartReaperSend(reaper_plugin_info_t* host) {
    g_rec = host;
    if (!LoadReaperAPI()) return false;
    port = CFMessagePortCreateLocal(nullptr, CFSTR("com.harken.search.reaper.v3"), Receive, nullptr, nullptr);
    if (!port) return false;
    source = CFMessagePortCreateRunLoopSource(nullptr, port, 0);
    if (!source) {
        CFMessagePortInvalidate(port);
        CFRelease(port);
        port = nullptr;
        return false;
    }
    CFRunLoopAddSource(CFRunLoopGetMain(), source, kCFRunLoopCommonModes);
    return true;
}

void StopReaperSend() {
    if (source) {
        CFRunLoopSourceInvalidate(source);
        CFRelease(source);
        source = nullptr;
    }
    if (port) {
        CFMessagePortInvalidate(port);
        CFRelease(port);
        port = nullptr;
    }
    g_rec = nullptr;
}
#endif
