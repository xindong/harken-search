#include "clippackage/ReaperEditRunner.h"

#ifdef __APPLE__
#include "platform/reaper_project_macos.h"
#include "platform/reaper_project_port.h"
#include <cstdlib>
#include <unistd.h>
#endif

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace reaper = harken::reaper_project;

#ifdef __APPLE__
static int CheckMacProfile() {
    using namespace Platform::ReaperMac;
    char temp[] = "/tmp/harken-reaper-profile-XXXXXX";
    if (!mkdtemp(temp) || setenv("HOME", temp, 1)) return 1;
    const auto root = ResourceDirectory();
    const auto other = fs::path(temp) / "other";
    fs::create_directories(root);
    fs::create_directories(other);
    const auto first = CreatePortName(root.c_str());
    const auto second = CreatePortName(other.c_str());
    const bool distinct = first && second && !CFEqual(first, second);
    if (first) CFRelease(first);
    if (second) CFRelease(second);
    std::string detail;
    const bool isolated = root == fs::path(temp) / "Library/Application Support/REAPER" &&
        ResolveExecutable("REAPER.app").empty() && ResolveExecutable("/bin/sh").empty() &&
        SendProjects({"/missing.rpp"}, detail) == SendStatus::Offline;
    fs::remove_all(temp);
    return distinct && isolated ? 0 : 1;
}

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
