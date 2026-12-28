#include "platform/reaper_project_port.h"
#include "ReaperExportScript.h"
#include "ReaperFolderScript.h"
#include <unistd.h>

namespace {
CFMessagePortRef projectPort = nullptr;
CFRunLoopSourceRef projectSource = nullptr;

std::string InsertProjects(CFDataRef data) {
    using namespace HarkenSearch::ReaperBridge;
    if (!data || !CFDataGetLength(data) || CFDataGetLength(data) > kMaxProtocolMessageBytes)
        return "ERR|INSERT|Invalid project request\n";
    std::vector<std::string> paths;
    std::string error;
    double start = 0, end = 0;
    const std::string_view request(reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
                                   static_cast<size_t>(CFDataGetLength(data)));
    if (request == BuildHelloRequest()) return BuildHelloResponse(0);
    if (!ParseInsertBatchRequest(request, paths, error) || !InsertBatchAtEditCursor(paths, start, end, error))
        return "ERR|INSERT|" + error + "\n";
    return BuildInsertBatchSuccessResponse(static_cast<int>(paths.size()), start, end);
}

// REAPER APIs must run on its main thread. A modal render can spin a nested event loop.
CFDataRef ReceiveProjects(CFMessagePortRef, SInt32, CFDataRef data, void*) {
    static bool inserting = false;
    if (inserting) return nullptr;
    inserting = true;
    CFDataRef result = nullptr;
    try {
        const auto response = InsertProjects(data);
        result = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(response.data()), response.size());
    } catch (...) {}
    inserting = false;
    return result;
}

bool RegisterExport(const std::filesystem::path& root, const char* name, const void* bytes, size_t size) {
    using AddScript = int (*)(bool, int, const char*, bool);
    const auto add = reinterpret_cast<AddScript>(g_rec->GetFunc("AddRemoveReaScript"));
    if (!add) return false;
    const auto folder = root / "Scripts/HarkenSearch";
    std::filesystem::create_directories(folder);
    const auto path = folder / name;
    std::string contents(size, '\0');
    std::ifstream current(path, std::ios::binary);
    if (!current.read(contents.data(), size) || current.peek() != EOF ||
        std::memcmp(contents.data(), bytes, size)) {
        auto temp = path.string() + ".XXXXXX";
        const int fd = mkstemp(temp.data());
        if (fd < 0) return false;
        const bool written = write(fd, bytes, size) == static_cast<ssize_t>(size);
        if (close(fd) != 0 || !written || rename(temp.c_str(), path.c_str()) != 0) {
            unlink(temp.c_str());
            return false;
        }
    }
    return add(true, 0, path.c_str(), true) != 0;
}

void CloseProjectBridge() {
    if (projectSource) {
        CFRunLoopSourceInvalidate(projectSource);
        CFRelease(projectSource);
        projectSource = nullptr;
    }
    if (projectPort) {
        CFMessagePortInvalidate(projectPort);
        CFRelease(projectPort);
        projectPort = nullptr;
    }
    g_rec = nullptr;
}
} // namespace

int RegisterMacProjectBridge(reaper_plugin_info_t* host) {
    CloseProjectBridge();
    if (!host || !harken::reaper_project::AppEnabled) return 0;
    g_rec = host;
    const auto getPath = reinterpret_cast<const char* (*)()>(host->GetFunc("GetResourcePath"));
    const char* root = getPath ? getPath() : nullptr;
    if (!root || !LoadReaperAPI()) return 0;
    try {
        if (!RegisterExport(root, "Harken_ExportProject.lua", ReaperExportScript, sizeof(ReaperExportScript)) ||
            !RegisterExport(root, "Harken_ExportProjectToFolder.lua", ReaperFolderScript, sizeof(ReaperFolderScript) - 1))
            return 0;
    } catch (...) { return 0; }
    const auto name = Platform::ReaperMac::CreatePortName(root);
    if (!name) return 0;
    projectPort = CFMessagePortCreateLocal(nullptr, name, ReceiveProjects, nullptr, nullptr);
    CFRelease(name);
    if (!projectPort) return 0;
    projectSource = CFMessagePortCreateRunLoopSource(nullptr, projectPort, 0);
    if (!projectSource) {
        CloseProjectBridge();
        return 0;
    }
    CFRunLoopAddSource(CFRunLoopGetMain(), projectSource, kCFRunLoopCommonModes);
    return 1;
}
