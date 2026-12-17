#pragma once

// Harken as the plugin tests see it: without a window, and it remembers what it was asked for.
#include "package_fixture.h"

#include "plugins/PluginHost.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <mutex>

class FakeHarken : public Services {
public:
    std::map<std::string, std::string> values;
    std::vector<std::string> log;
    std::string language = "en", library = "C:/Sounds/harken.db";
    int saves = 0, exits = 0;
    bool click = false; // every button is pressed

    int asked = 0, answer = 0;
    std::vector<std::string> buttons;
    std::string savePath;

    std::uint32_t dragTargets = 0;
    bool dragRight = false, outside = false, taken = true;
    DragCard card;
    std::vector<std::string> dragged, added;
    std::int64_t playlist = -1;
    std::vector<std::string> playlists;
    bool accepts = true;
    std::string loaded;
    bool playing = false;

    bool Logged(const std::string& text) {
        const std::lock_guard guard(lock_);
        return std::any_of(log.begin(), log.end(), [&](const std::string& line) { return line.find(text) != std::string::npos; });
    }
    void Forget() {
        const std::lock_guard guard(lock_);
        log.clear();
    }

    void Log(int, const std::string& text) override {
        const std::lock_guard guard(lock_);
        log.push_back(text);
    }
    void Exit() override { ++exits; }
    std::map<std::string, std::string>& Values() override { return values; }
    void Save() override { ++saves; }
    void OpenSettings(const std::string& plugin) override { Log(0, "settings of " + plugin); }
    const char* Language() override { return language.c_str(); }
    std::uint32_t Color(int) override { return IM_COL32(10, 20, 30, 200); }
    bool Button(const char* label, float w, float h, bool) override { return ImGui::Button(label, {w, h}) || click; }
    int Ask(const std::string&, const std::string&, const std::string&, const std::vector<std::string>& choices) override {
        ++asked;
        buttons = choices;
        return answer;
    }
    std::uint64_t Image(std::uint64_t image, std::uint32_t, std::uint32_t, const std::uint8_t*) override { return image ? image : ++images_; }
    void FreeImage(std::uint64_t) override {}
    bool PointerOutside() override { return outside; }
    void DragInside(const std::string&, std::uint32_t targets, bool right, const DragCard& shown) override {
        dragTargets = targets;
        dragRight = right;
        card = shown;
    }
    bool DragFiles(const std::vector<std::string>& paths, const DragCard& shown) override {
        dragged = paths;
        card = shown;
        return taken;
    }
    float SpectrogramShare() override { return 0.5f; }
    std::string DataFolder(const std::string& plugin) override { return data + "/" + plugin; }
    std::string DefaultExportFolder(const std::string& name) override { return exports + "/" + name; }
    std::string AskSave(const std::string&) override { return savePath; }
    std::string AskFolder() override { return {}; }
    std::string Library() override { return library; }
    int AddFiles(const std::string&, const std::vector<std::string>& paths, std::int64_t target) override {
        added = paths;
        playlist = target;
        return accepts ? static_cast<int>(paths.size()) : 0;
    }
    bool PlaylistAt(std::uint32_t index, std::int64_t& id, std::string& name) override {
        if (index >= playlists.size()) return false;
        id = index + 1;
        name = playlists[index];
        return true;
    }
    void Play(const std::string& path, bool start) override {
        loaded = path;
        playing = start;
    }
    std::string Loaded() override { return loaded; }
    std::string OutputName() override { return "Speakers"; }
    float WaveformScale() override { return 1; }

    std::string exports = "C:/Exports", data = (root / "data").u8string();

private:
    std::mutex lock_;
    std::uint64_t images_ = 0;
};

static inline void CreateInterface() {
    ImGui::CreateContext();
    auto& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = {800, 600};
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
}

static inline void BeginFrame() {
    ImGui::GetIO().DeltaTime = 1.0f / 60;
    ImGui::NewFrame();
}

static inline void EndFrame() {
    ImGui::Render();
    for (auto* texture : ImGui::GetPlatformIO().Textures) texture->SetStatus(ImTextureStatus_OK);
}
