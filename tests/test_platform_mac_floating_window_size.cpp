#include "HarkenSearchWidgets.h"
#include "imgui.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <unistd.h>

bool g_showGuidedTooltips = false;

namespace {

constexpr ImVec2 kDefaultSize(860, 620);
constexpr ImVec2 kResizedSize(1000, 700);

void startImGui(const std::string& settingsPath) {
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = settingsPath.c_str();
    io.DisplaySize = ImVec2(1500, 950);
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
}

ImVec2 drawWindow(aura::ui::StandaloneWindowState& window, bool resize = false) {
    ImGui::NewFrame();
    aura::ui::StandaloneWindowOptions options;
    options.defaultSize = kDefaultSize;
    options.minimumSize = ImVec2(680, 420);
    options.centerOnFirstUse = true;

    ImVec2 size(-1, -1);
    if (aura::ui::BeginStandaloneWindow("Folder Auto Rename", "##FolderAutoRenameWindow",
                                       &window, options)) {
        if (resize) {
            ImGui::SetWindowSize(kResizedSize);
        }
        size = ImGui::GetWindowSize();
        ImGui::Dummy(ImVec2(1, 1));
        aura::ui::EndStandaloneWindow();
    }
    ImGui::EndFrame();
    return size;
}

bool checkSize(const char* step, ImVec2 actual, ImVec2 expected) {
    std::printf("%s: %.0f x %.0f (expected %.0f x %.0f)\n",
                step, actual.x, actual.y, expected.x, expected.y);
    return actual.x == expected.x && actual.y == expected.y;
}

}  // namespace

int main() {
    std::string directory =
        (std::filesystem::temp_directory_path() / "harken-floating-size-XXXXXX").string();
    if (!mkdtemp(directory.data())) {
        std::perror("mkdtemp");
        return EXIT_FAILURE;
    }
    const std::string settingsPath = directory + "/imgui.ini";

    startImGui(settingsPath);
    aura::ui::StandaloneWindowState window;
    aura::ui::OpenStandaloneWindow(&window);
    const bool fresh = checkSize("First open", drawWindow(window), kDefaultSize);
    drawWindow(window, true);
    const bool resized = checkSize("After resize", drawWindow(window), kResizedSize);
    aura::ui::CloseStandaloneWindow(&window);
    drawWindow(window);
    aura::ui::OpenStandaloneWindow(&window);
    const bool reopened = checkSize("Reopen", drawWindow(window), kResizedSize);
    ImGui::DestroyContext();

    startImGui(settingsPath);
    aura::ui::StandaloneWindowState newWindow;
    aura::ui::OpenStandaloneWindow(&newWindow);
    const bool restored = checkSize("From disk in fresh context", drawWindow(newWindow), kResizedSize);
    ImGui::DestroyContext();

    std::filesystem::remove(settingsPath);
    std::filesystem::remove(directory);
    return fresh && resized && reopened && restored ? EXIT_SUCCESS : EXIT_FAILURE;
}
