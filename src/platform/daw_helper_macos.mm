#include "daw_helper_macos.h"
#import <Foundation/Foundation.h>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <crt_externs.h>
#include <cstring>
#include <mach-o/fat.h>
#include <mach-o/loader.h>
#include <spawn.h>
#include <sys/wait.h>
#include <thread>

namespace Platform {
namespace {
bool IsReaperBundle(std::string_view bytes, const std::string& version, const std::string& manifest) {
    mach_header_64 header{};
    if (bytes.size() < sizeof(header)) return false;
    std::memcpy(&header, bytes.data(), sizeof(header));
    if (header.magic != MH_MAGIC_64 || header.filetype != MH_BUNDLE ||
        header.sizeofcmds > bytes.size() - sizeof(header)) return false;
    return bytes.find("_ReaperPluginEntry") != bytes.npos &&
           bytes.find(version) != bytes.npos && bytes.find(manifest) != bytes.npos;
}
}

// Inspect the shipped module without running code from UserPlugins. The doctor
// independently checks architecture and compares each staged copy byte-for-byte.
bool MatchesReaperModule(const std::string& path, const std::string& version, const std::string& manifest) {
    @autoreleasepool {
        NSData* image = [NSData dataWithContentsOfFile:[NSString stringWithUTF8String:path.c_str()]
                                               options:NSDataReadingMappedIfSafe error:nil];
        if (!image.length) return false;
        const std::string_view bytes(static_cast<const char*>(image.bytes), image.length);
        fat_header fat{};
        if (bytes.size() < sizeof(fat)) return false;
        std::memcpy(&fat, bytes.data(), sizeof(fat));
        if (ntohl(fat.magic) != FAT_MAGIC) return IsReaperBundle(bytes, version, manifest);
        // A universal plug-in must contain the same extension in every slice.
        const size_t count = ntohl(fat.nfat_arch);
        if (!count || count > (bytes.size() - sizeof(fat)) / sizeof(fat_arch)) return false;
        for (size_t i = 0; i < count; ++i) {
            fat_arch slice{};
            std::memcpy(&slice, bytes.data() + sizeof(fat) + i * sizeof(slice), sizeof(slice));
            const size_t start = ntohl(slice.offset), size = ntohl(slice.size);
            if (start > bytes.size() || size > bytes.size() - start ||
                !IsReaperBundle(bytes.substr(start, size), version, manifest)) return false;
        }
        return true;
    }
}

std::string DawExecutablePath(const std::string& value) {
    @autoreleasepool {
        NSString* path = [NSString stringWithUTF8String:value.c_str()];
        if (![path.pathExtension.lowercaseString isEqualToString:@"app"]) return value;
        NSString* exe = [NSBundle bundleWithPath:path].executablePath;
        return exe ? exe.UTF8String : "";
    }
}

namespace {
ProcessLaunchResult Spawn(const std::string& path, const std::vector<std::string>& args) {
    if (path.empty() || path.front() != '/' || path.find('\0') != std::string::npos)
        return {ProcessLaunchStatus::InvalidArgument, 0, EINVAL};
    for (const auto& arg : args)
        if (arg.find('\0') != std::string::npos) return {ProcessLaunchStatus::InvalidArgument, 0, EINVAL};
    std::vector<char*> argv{const_cast<char*>(path.c_str())};
    for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    pid_t pid = 0;
    int error = posix_spawn(&pid, path.c_str(), nullptr, nullptr, argv.data(), *_NSGetEnviron());
    if (error) return {ProcessLaunchStatus::Failed, 0, static_cast<unsigned long>(error)};
    return {ProcessLaunchStatus::Ok, static_cast<uint32_t>(pid), 0};
}
void Reap(pid_t pid) {
    while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
}
}

ProcessLaunchResult StartDawHelper(const std::string& path, const std::vector<std::string>& args) {
    auto child = Spawn(path, args);
    if (child.status == ProcessLaunchStatus::Ok) std::thread(Reap, child.processId).detach();
    return child;
}

ProcessRunResult RunDawHelper(const std::string& path, const std::vector<std::string>& args,
                              uint32_t timeoutMs) {
    const auto child = Spawn(path, args);
    if (child.status != ProcessLaunchStatus::Ok)
        return {ProcessRunStatus::LaunchFailed, 1, child.systemError};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    for (;;) {
        int status = 0;
        const auto waited = waitpid(child.processId, &status, WNOHANG);
        if (waited > 0)
            return {ProcessRunStatus::Completed, WIFEXITED(status) ? WEXITSTATUS(status) : 1, 0};
        if (waited < 0) {
            if (errno == EINTR) continue;
            return {ProcessRunStatus::WaitFailed, 1, static_cast<unsigned long>(errno)};
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            // Only our unreaped one-shot helper, never the DAW or a process found by name.
            kill(child.processId, SIGKILL);
            Reap(child.processId);
            return {ProcessRunStatus::TimedOut, 1, ETIMEDOUT};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
}
}
