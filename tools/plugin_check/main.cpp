// Loads one plugin package the way Harken does, without a window, and measures it.
// Prints one JSON object; sdk/tools/check_plugin.py turns it into pass, fail or "look at this".
#include "platform/filesystem.h"
#include "plugins/PluginHost.h"

#include "../../thirdparty/nlohmann_json.hpp"
#include "imgui.h"
#include "imgui_internal.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <set>

using namespace harken::plugins;
using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr float kFontSize = 14.0f; // at 100%

class QuietHarken final : public Services {
public:
    fs::path folder;
    std::map<std::string, std::string> values;
    std::string language = "zh";
    json problems = json::array();
    int questions = 0;

    void Log(int level, const std::string& text) override {
        if (level != HK_LOG_INFO) problems.push_back(text);
    }
    void Exit() override {}
    std::map<std::string, std::string>& Values() override { return values; }
    void Save() override {}
    void OpenSettings(const std::string&) override {}
    const char* Language() override { return language.c_str(); }
    std::uint32_t Color(int role) override { return IM_COL32(200 - role * 10, 200, 200, 255); }
    bool Button(const char* label, float w, float h, bool) override { return ImGui::Button(label, {w, h}); }
    int Ask(const std::string&, const std::string&, const std::string&, const std::vector<std::string>& buttons) override {
        ++questions;
        return static_cast<int>(buttons.size());
    }
    std::uint64_t Image(std::uint64_t image, std::uint32_t, std::uint32_t, const std::uint8_t*) override { return image ? image : ++images_; }
    void FreeImage(std::uint64_t) override {}
    bool PointerOutside() override { return false; }
    void DragInside(const std::string&, std::uint32_t, bool, const DragCard&) override {}
    bool DragFiles(const std::vector<std::string>&, const DragCard&) override { return false; }
    float SpectrogramShare() override { return 0.5f; }
    std::string DataFolder(const std::string& plugin) override { return (folder / "data" / plugin).u8string(); }
    std::string DefaultExportFolder(const std::string&) override { return (folder / "exports").u8string(); }
    std::string AskSave(const std::string&) override { return {}; }
    std::string AskFolder() override { return {}; }
    std::string Library() override { return {}; }
    int AddFiles(const std::string&, const std::vector<std::string>&, std::int64_t) override { return 0; }
    bool PlaylistAt(std::uint32_t, std::int64_t&, std::string&) override { return false; }
    void Play(const std::string&, bool) override {}
    std::string Loaded() override { return {}; }
    std::string OutputName() override { return "Speakers"; }
    float WaveformScale() override { return 1; }

private:
    std::uint64_t images_ = 0;
};

double Milliseconds() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

struct Frames {
    Host& host;
    double draw = 0, worst = 0, idle = 0;
    int drawn = 0, ticked = 0;

    void Run(int count, float width, float height, float scale, bool visible = true) {
        for (; count > 0; --count) {
            ImGui::GetIO().DeltaTime = 1.0f / 60;
            ImGui::GetStyle().FontScaleMain = scale;
            ImGui::NewFrame();
            const double before = Milliseconds();
            host.Frame();
            idle += Milliseconds() - before;
            ++ticked;
            ImGui::SetNextWindowPos({20, 20});
            ImGui::SetNextWindowSize({width + 40, height + 60});
            ImGui::Begin("Panel", nullptr, ImGuiWindowFlags_NoTitleBar);
            if (visible)
                for (const auto& plugin : host.Plugins()) {
                    const HkRect area{40, 40, width, height};
                    ImGui::PushClipRect({area.x, area.y}, {area.x + width, area.y + height}, true);
                    const double start = Milliseconds();
                    host.Draw(*host.Find(plugin.id), area, scale);
                    const double took = Milliseconds() - start;
                    ImGui::PopClipRect();
                    draw += took;
                    worst = std::max(worst, took);
                    ++drawn;
                }
            ImGui::End();
            ImGui::Render();
            for (auto* texture : ImGui::GetPlatformIO().Textures) texture->SetStatus(ImTextureStatus_OK);
        }
    }
};

std::size_t Threads() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 entry{sizeof(entry)};
    std::size_t count = 0;
    for (BOOL more = Thread32First(snapshot, &entry); more; more = Thread32Next(snapshot, &entry)) count += entry.th32OwnerProcessID == GetCurrentProcessId();
    CloseHandle(snapshot);
    return count;
}

double Megabytes() {
    PROCESS_MEMORY_COUNTERS_EX memory{sizeof(memory)};
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
    return memory.PrivateUsage / 1048576.0;
}

json Check(const std::string& package, const fs::path& folder) {
    QuietHarken harken;
    harken.folder = folder;
    const Store store((folder / "plugins").u8string(), {});
    Host host(harken, store, *ParseVersion("999.0.0"));
    host.Start();
    Frames frames{host};
    host.Open(package);
    for (int turn = 0; turn < 2000 && !host.Pending(); ++turn) {
        frames.Run(1, 100, 100, 1, false);
        Sleep(2);
    }
    if (!host.Pending()) return {{"problem", "not_read"}};
    const auto problem = host.Pending()->staged.checked.problem;
    if (problem != Problem::None) return {{"problem", static_cast<int>(problem)}};
    const double before = Milliseconds();
    host.Answer(true);
    const double load = Milliseconds() - before;
    if (host.Plugins().empty() || !host.Plugins().front().Running())
        return {{"problem", host.Plugins().empty() ? 6 : static_cast<int>(host.Plugins().front().problem)}, {"log", harken.problems}};
    const std::string id = host.Plugins().front().id;
    const auto& panel = host.Plugins().front().manifest.panel;
    json result{{"problem", 0}, {"id", id}, {"load_ms", load}};

    // Left alone, a plugin only shows itself.
    if (panel) frames.Run(120, panel->width, panel->height, 1);
    json written = json::array();
    std::error_code error;
    for (const auto& entry : fs::recursive_directory_iterator(folder, error)) {
        const auto path = fs::relative(entry.path(), folder).generic_u8string();
        if (entry.is_regular_file() && path.rfind("plugins/", 0) != 0) written.push_back(path);
    }
    result["written_unasked"] = written;
    result["asked_unasked"] = harken.questions;

    if (panel) {
        Frames timing{host};
        timing.Run(300, panel->width, panel->height, 1);
        result["draw_ms"] = timing.draw / timing.drawn;
        result["draw_worst_ms"] = timing.worst;

        // Text has to fit, at the smallest size too, in every language.
        std::set<std::string> cut;
        std::string where;
        host.watchText = [&](const char* text, const HkRect& text_area, const HkRect& clip) {
            const float tolerance = 1.0f;
            if (text_area.w > 0 && (text_area.x < clip.x - tolerance || text_area.y < clip.y - tolerance ||
                                    text_area.x + text_area.w > clip.x + clip.w + tolerance || text_area.y + text_area.h > clip.y + clip.h + tolerance))
                cut.insert(where + ": " + text);
        };
        for (const char* language : {"zh", "en", "ja"})
            for (const float scale : {1.0f, 1.5f, 2.0f})
                for (const bool smallest : {true, false}) {
                    harken.language = language;
                    where = std::string(language) + " " + std::to_string(static_cast<int>(scale * 100)) + "% " + (smallest ? "smallest" : "default") + " size";
                    frames.Run(3, (smallest ? panel->minWidth : panel->width) * scale, (smallest ? panel->minHeight : panel->height) * scale, scale);
                }
        host.watchText = {};
        harken.language = "zh";
        result["cut_text"] = cut;
    }

    Frames hidden{host};
    hidden.Run(300, 100, 100, 1, false);
    result["hidden_ms"] = hidden.idle / hidden.ticked;

    // On and off again and again: nothing may be left behind. The first rounds warm things up.
    const auto turn = [&] {
        host.SetEnabled(*host.Find(id), false);
        for (int wait = 0; wait < 1000 && host.Find(id)->Running(); ++wait) {
            frames.Run(1, 200, 200, 1, false);
            Sleep(1);
        }
        host.SetEnabled(*host.Find(id), true);
        frames.Run(3, panel ? panel->width : 100, panel ? panel->height : 100, 1, panel.has_value());
    };
    for (int round = 0; round < 10; ++round) turn();
    const auto threads = Threads();
    const auto memory = Megabytes();
    DWORD handles = 0, handlesAfter = 0;
    GetProcessHandleCount(GetCurrentProcess(), &handles);
    for (int round = 0; round < 50; ++round) turn();
    GetProcessHandleCount(GetCurrentProcess(), &handlesAfter);
    result["cycles"] = 50;
    result["threads_left"] = static_cast<int>(Threads()) - static_cast<int>(threads);
    result["handles_left"] = static_cast<int>(handlesAfter) - static_cast<int>(handles);
    result["memory_left_mb"] = Megabytes() - memory;
    result["running"] = host.Find(id)->Running();

    const double stopping = Milliseconds();
    result["closes"] = !host.HoldExit();
    result["stop_ms"] = Milliseconds() - stopping;
    result["log"] = harken.problems;
    return result;
}

}

int main(int count, char** arguments) {
    if (count != 2) {
        std::cerr << "usage: HarkenPluginCheck <package>\n";
        return 2;
    }
    SetConsoleOutputCP(CP_UTF8);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {4000, 3000};
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    ImGui::GetStyle().FontSizeBase = kFontSize;
    char windows[MAX_PATH]{};
    GetWindowsDirectoryA(windows, MAX_PATH);
    const auto font = std::string(windows) + "\\Fonts\\msyh.ttc";
    if (fs::exists(font)) io.Fonts->AddFontFromFileTTF(font.c_str(), kFontSize);
    else io.Fonts->AddFontDefault();

    const auto folder = fs::temp_directory_path() / ("harken-plugin-check-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(folder);
    json result;
    try {
        result = Check(fs::absolute(arguments[1]).u8string(), folder);
    } catch (const std::exception& error) {
        result = {{"problem", error.what()}};
    }
    std::error_code error;
    fs::remove_all(folder, error); // the library itself stays until this process ends
    std::cout << result.dump(1) << std::endl;
    return result["problem"] == 0 ? 0 : 1;
}
