#include "clippackage/ReaperEditRunner.h"

#include <cmath>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace reaper = harken::reaper_project;

int wmain(int argc, wchar_t** argv) {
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
