#include "PackCommand.h"

#include "ClipPackageFormat.h"
#include "PackageWriter.h"

#include "AppState.h"
#include "Localization.h"
#include "WindowsMain.h"
#include "platform/system.h"

#include "imgui.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace harken::clippackage {
namespace {

namespace fs = std::filesystem;

constexpr double kToastSeconds = 6.0;
// The progress toast stays until the result replaces it.
constexpr double kRunningToastSeconds = 3600.0;

struct Job {
    std::future<PackOutcome> worker;
    std::shared_ptr<std::atomic<bool>> cancel;
    std::string destinationName;
    int count = 0;
    ~Job() {
        if (cancel)
            cancel->store(true);
    }
};

Job& CurrentJob() {
    static Job job;
    return job;
}

void Toast(AppState& state, const std::string& text, double seconds = kToastSeconds) {
    state.loadErrorToast = text;
    state.loadErrorToastUntil = ImGui::GetTime() + seconds;
}

std::string Message(const char* format, int number, const std::string& text = {}) {
    char buffer[1024];
    std::snprintf(buffer, sizeof(buffer), format, number, text.c_str());
    return buffer;
}
std::string Message(const char* format, const std::string& text) {
    char buffer[1024];
    std::snprintf(buffer, sizeof(buffer), format, text.c_str());
    return buffer;
}

std::size_t SelectedCount(const AppState& state) {
    return state.allSelected ? state.searchResults.size() : state.selectedIndicesSet.size();
}

void Start(AppState& state) {
    if (SelectedCount(state) > MaxPackLayers) {
        Toast(state, Message(L(ClipPack_TooManyFmt), static_cast<int>(MaxPackLayers)));
        return;
    }
    std::vector<PackSource> sources;
    for (const auto& record : state.getSelectedRecords()) {
        const auto file = fs::u8path(record.filePath);
        sources.push_back({file, file.stem().u8string()});
    }
    if (sources.empty())
        return;
    const std::string fileType = std::string(L(ClipPack_FileType)) + " (*" + Extension + ")|*" + Extension;
    const std::string chosen = Platform::SaveFileDialog(g_hwnd, L(ClipPack_SaveTitle), fileType);
    if (chosen.empty())
        return;
    fs::path destination = fs::u8path(chosen);
    if (!IsPackagePath(std::string_view(chosen))) {
        destination += Extension;
        // The dialog only asked about replacing the name as it was typed.
        std::error_code error;
        if (fs::exists(destination, error)) {
            Toast(state, Message(L(ClipPack_ExistsFmt), destination.filename().u8string()));
            return;
        }
    }
    auto& job = CurrentJob();
    job.cancel = std::make_shared<std::atomic<bool>>(false);
    job.destinationName = destination.filename().u8string();
    job.count = static_cast<int>(sources.size());
    job.worker = std::async(std::launch::async,
        [destination, title = destination.stem().u8string(), sources = std::move(sources), cancel = job.cancel] {
            return PackFiles(destination, title, sources, [cancel] { return cancel->load(); });
        });
    Toast(state, Message(L(ClipPack_RunningFmt), job.count), kRunningToastSeconds);
}

} // namespace

void DrawPackMenuItem(AppState& state) {
    const bool idle = !CurrentJob().worker.valid();
    if (ImGui::MenuItem(L(Tools_PackClipPackage), nullptr, false, idle && SelectedCount(state) > 0))
        Start(state);
}

void PumpPack(AppState& state) {
    auto& job = CurrentJob();
    if (!job.worker.valid() || job.worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    const PackOutcome outcome = job.worker.get();
    switch (outcome.result) {
    case PackResult::Ok:
        Toast(state, Message(L(ClipPack_DoneFmt), job.count, job.destinationName));
        break;
    case PackResult::DecodeFailed:
        Toast(state, Message(L(ClipPack_DecodeFailedFmt), outcome.detail));
        break;
    case PackResult::TooLong:
        Toast(state, Message(L(ClipPack_TooLongFmt), outcome.detail));
        break;
    case PackResult::TooManySources:
        Toast(state, Message(L(ClipPack_TooManyFmt), static_cast<int>(MaxPackLayers)));
        break;
    default:
        Toast(state, L(ClipPack_Failed));
        break;
    }
}

} // namespace harken::clippackage
