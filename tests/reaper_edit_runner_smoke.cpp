#include "clippackage/ReaperEditRunner.h"

#ifdef __APPLE__
#include "platform/reaper_project_macos.h"
#include "platform/reaper_project_port.h"
#include "ReaperBridgeProtocol.h"
#include <future>
#include <cstdlib>
#include <unistd.h>
#endif

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace reaper = harken::reaper_project;

#ifdef __APPLE__
namespace {
using namespace Platform::ReaperMac;

// Serve on the main run loop just like REAPER, with SendProjects on a worker.
struct TestReceiver {
    int calls = 0;
    CFMessagePortRef port = nullptr;
    CFRunLoopSourceRef source = nullptr;

    static CFDataRef Receive(CFMessagePortRef, SInt32, CFDataRef data, void* user) {
        using namespace HarkenSearch::ReaperBridge;
        auto& receiver = *static_cast<TestReceiver*>(user);
        ++receiver.calls;
        const std::string_view request(reinterpret_cast<const char*>(CFDataGetBytePtr(data)),
                                       static_cast<size_t>(CFDataGetLength(data)));
        std::vector<std::string> paths;
        std::string error;
        std::string reply = "ERR|INSERT|unexpected request\n";
        if (ParseInsertBatchRequest(request, paths, error) && paths.size() == 1) {
            if (paths.front() == "/海风 Demo.rpp") reply = BuildInsertBatchSuccessResponse(1, 1.25, 6);
            if (paths.front() == "/no-track.rpp") reply = "ERR|INSERT|no selected track\n";
            if (paths.front() == "/wrong-count.rpp") reply = BuildInsertBatchSuccessResponse(2, 0, 1);
        }
        return CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(reply.data()), reply.size());
    }

    explicit TestReceiver(const fs::path& directory) {
        CFMessagePortContext context{0, this, nullptr, nullptr, nullptr};
        const auto name = CreatePortName(directory.c_str());
        if (!name) return;
        port = CFMessagePortCreateLocal(nullptr, name, Receive, &context, nullptr);
        CFRelease(name);
        if (!port) return;
        source = CFMessagePortCreateRunLoopSource(nullptr, port, 0);
        if (source) CFRunLoopAddSource(CFRunLoopGetMain(), source, kCFRunLoopCommonModes);
    }

    ~TestReceiver() {
        if (source) { CFRunLoopSourceInvalidate(source); CFRelease(source); }
        if (port) { CFMessagePortInvalidate(port); CFRelease(port); }
    }
};

bool CheckMacBridge(const fs::path& home) {
    const auto root = ResourceDirectory();
    const auto other = home / "other";
    fs::create_directories(root);
    fs::create_directories(other);
    if (root != home / "Library/Application Support/REAPER" ||
        !ResolveExecutable("REAPER.app").empty() || !ResolveExecutable(home / "unknown").empty()) return false;
    TestReceiver unrelated(other);
    std::string detail;
    if (!unrelated.source || SendProjects({"/missing.rpp"}, detail, root) != SendStatus::Offline) {
        std::cerr << "Could not establish an isolated test receiver\n";
        return false;
    }
    TestReceiver receiver(root);
    if (!receiver.source) return false;
    auto sent = std::async(std::launch::async, [&] {
        std::string detail;
        return SendProjects({"/海风 Demo.rpp"}, detail, {}) == SendStatus::Offline &&
               SendProjects({"/海风 Demo.rpp"}, detail, home / "absent") == SendStatus::Offline &&
               SendProjects({"/海风 Demo.rpp"}, detail, other) == SendStatus::Sent &&
               SendProjects({"/海风 Demo.rpp"}, detail, root) == SendStatus::Sent && detail.empty() &&
               SendProjects({"/no-track.rpp"}, detail, root) == SendStatus::Failed &&
               detail == "INSERT|no selected track" &&
               SendProjects({"/wrong-count.rpp"}, detail, root) == SendStatus::Failed &&
               detail == "incompatible batch acknowledgement";
    });
    while (sent.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, true);
    const bool ok = sent.get();
    std::cout << "profile callbacks=" << receiver.calls << " unrelated=" << unrelated.calls << '\n';
    return ok && receiver.calls == 3 && unrelated.calls == 1;
}

int CheckMacProfile() {
    char temp[] = "/tmp/harken-reaper-profile-XXXXXX";
    if (!mkdtemp(temp) || setenv("HOME", temp, 1)) return 1;
    const bool ok = CheckMacBridge(temp);
    fs::remove_all(temp);
    return ok ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--profile") return CheckMacProfile();
#else
int wmain(int argc, wchar_t** argv) {
#endif
    try {
        if (argc != 4)
            throw std::runtime_error("REAPER executable, exported RPP, and staging directory are required");
        const fs::path source = argv[2];
        const auto before = reaper::ReadPreview(source);
        const auto& original = before.tracks.at(0).items.at(0);
        const auto stamp = fs::last_write_time(source);
        reaper::EditRequest request;
        request.project = source;
        request.edits.push_back({original.id, original.projectStart + 0.125, original.length - 0.25, 0.5});
        const auto output = reaper::RenderEditedProject(argv[1], argv[3], request);
        const auto after = reaper::ReadPreview(output.project);
        const auto& revised = after.tracks.at(0).items.at(0);
        if (output.project == source || fs::last_write_time(source) != stamp ||
            after.frames != before.frames || after.tracks.size() != before.tracks.size() ||
            revised.id != original.id || std::abs(revised.projectStart - original.projectStart - 0.125) > 0.00001 ||
            std::abs(revised.length - original.length + 0.25) > 0.00001)
            throw std::runtime_error("Native revision did not match the requested edits");
        std::cout << output.project.u8string() << "\n" << "result=pass\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
