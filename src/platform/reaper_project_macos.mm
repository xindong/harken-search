#import <Cocoa/Cocoa.h>
#include "reaper_project_macos.h"
#include "reaper_project_port.h"
#include "ReaperBridgeProtocol.h"
#include <cstdlib>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

extern char** environ;

namespace Platform::ReaperMac {
namespace fs = std::filesystem;

fs::path ResourceDirectory() {
    const auto* home = std::getenv("HOME");
    return home && *home ? fs::path(home) / "Library/Application Support/REAPER" : fs::path{};
}

fs::path ResolveExecutable(const fs::path& configured) {
    @autoreleasepool {
        auto resolve = [](fs::path path) -> fs::path {
            if (!path.is_absolute()) return {};
            if (path.extension() == ".app") path /= "Contents/MacOS/REAPER";
            if (path.filename() != "REAPER" || path.parent_path().filename() != "MacOS" ||
                path.parent_path().parent_path().filename() != "Contents" || access(path.c_str(), X_OK)) return {};
            NSString* name = [NSString stringWithUTF8String:path.parent_path().parent_path().parent_path().c_str()];
            if (!name || ![[NSBundle bundleWithPath:name].bundleIdentifier isEqualToString:@"com.cockos.reaper"])
                return {};
            return path;
        };
        if (!configured.empty()) return resolve(configured);
        const char* home = std::getenv("HOME");
        if (home && *home) {
            auto app = resolve(fs::path(home) / "Applications/REAPER.app");
            if (!app.empty()) return app;
        }
        auto app = resolve("/Applications/REAPER.app");
        if (!app.empty()) return app;
        NSURL* bundle = [NSWorkspace.sharedWorkspace URLForApplicationWithBundleIdentifier:@"com.cockos.reaper"];
        return bundle.fileSystemRepresentation ? resolve(bundle.fileSystemRepresentation) : fs::path{};
    }
}

SendStatus SendProjects(const std::vector<std::string>& paths, std::string& detail,
                        const std::filesystem::path& resourceDirectory) {
    using namespace HarkenSearch::ReaperBridge;
    std::string request;
    if (!BuildInsertBatchRequest(paths, request, detail)) return SendStatus::Failed;
    if (!resourceDirectory.is_absolute()) return SendStatus::Offline;
    const auto name = CreatePortName(resourceDirectory.c_str());
    const auto port = name ? CFMessagePortCreateRemote(nullptr, name) : nullptr;
    if (name) CFRelease(name);
    if (!port) return SendStatus::Offline;
    const auto data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(request.data()), request.size());
    CFDataRef reply = nullptr;
    const auto status = CFMessagePortSendRequest(port, 1, data, 2, 90, kCFRunLoopDefaultMode, &reply);
    CFRelease(data);
    CFRelease(port);
    if (status != kCFMessagePortSuccess || !reply || !CFDataGetLength(reply)) {
        if (reply) CFRelease(reply);
        return SendStatus::Unconfirmed;
    }
    const std::string_view response(reinterpret_cast<const char*>(CFDataGetBytePtr(reply)),
                                    static_cast<size_t>(CFDataGetLength(reply)));
    const bool ok = ParseInsertBatchSuccessResponse(response, static_cast<int>(paths.size()), detail);
    CFRelease(reply);
    return ok ? SendStatus::Sent : SendStatus::Failed;
}

ProcessRunResult RunRender(const fs::path& executable, const fs::path& job) {
    // Keep paths as individual arguments. Only the private -newinst child is owned by this job.
    const auto ini = job / "reaper.ini", log = job / "startup.log", script = job / "render.lua";
    const char* argv[] = {executable.c_str(), "-newinst", "-nosplash", "-noactivate", "-ignoreerrors",
                          "-cfgfile", ini.c_str(), "-splashlog", log.c_str(), "-new", script.c_str(), nullptr};
    pid_t pid = -1;
    posix_spawnattr_t attr;
    int error = posix_spawnattr_init(&attr);
    if (error) return {ProcessRunStatus::LaunchFailed, 1, static_cast<unsigned long>(error)};
    error = posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
    if (!error) error = posix_spawn(&pid, executable.c_str(), nullptr, &attr, const_cast<char**>(argv), environ);
    posix_spawnattr_destroy(&attr);
    if (error) return {ProcessRunStatus::LaunchFailed, 1, static_cast<unsigned long>(error)};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    int status = 0;
    for (;;) {
        const auto result = waitpid(pid, &status, WNOHANG);
        if (result == pid)
            return {ProcessRunStatus::Completed, WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status), 0};
        if (result < 0 && errno != EINTR)
            return {ProcessRunStatus::WaitFailed, 1, static_cast<unsigned long>(errno)};
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
            return {ProcessRunStatus::TimedOut, 124, 0};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
}
} // namespace Platform::ReaperMac
