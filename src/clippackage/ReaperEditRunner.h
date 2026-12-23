#pragma once

#include "ReaperProject.h"

#include <optional>

namespace harken::reaper_project {

struct ItemEdit {
    std::string id;
    std::optional<double> start;
    std::optional<double> length;
    std::optional<double> gainScale;
};

struct EditRequest {
    std::filesystem::path project;
    std::vector<ItemEdit> edits;
    std::optional<std::vector<std::string>> auditionTracks;
};

struct EditResult {
    std::filesystem::path project;
    std::filesystem::path audition;
};

EditResult RenderEditedProject(const std::filesystem::path& executable,
                               const std::filesystem::path& revisionRoot,
                               const EditRequest& request,
                               const std::filesystem::path& reaperResource = {});

}
