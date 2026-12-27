// Plugins inside Harken's own window: what they get from the rest of the application, the
// panels they bring along, and the question before one is installed. Included by main.cpp.
#if defined(_WIN32) || defined(__APPLE__) // parity: shared

#include "platform/plugin_module.h"
#include "plugins/PluginHost.h"
#include "plugins/PluginPackageName.h"

#include <set>

namespace {

namespace hp = harken::plugins;

const char* PluginLanguage() {
    return g_currentLanguage == AppLanguage::English ? "en" : g_currentLanguage == AppLanguage::Japanese ? "ja" : "zh";
}

// One question at a time. It belongs to whoever asks every frame and goes away when they stop.
class PluginQuestion {
public:
    bool Begin(const char* id, const char* title) {
        const ImGuiID popup = ImGui::GetID(id);
        if (!ImGui::IsPopupOpen(id)) {
            // Opening over another popup would close that one; wait until it is gone.
            auto& context = *ImGui::GetCurrentContext();
            if (context.OpenPopupStack.Size > context.BeginPopupStack.Size) return false;
            ImGui::OpenPopup(id);
        }
        popup_ = popup;
        frame_ = ImGui::GetFrameCount();
        dismissed_ = false;
        const std::function<void()> dismiss = [this] { dismissed_ = true; };
        if (!aura::ui::BeginAlertDialog(id, title, ImGuiWindowFlags_AlwaysAutoResize, true, &dismiss)) return false;
        dismissed_ = dismissed_ || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        reading_.emplace();
        return true;
    }

    // Buttons to the right, the first one backs out and the last one goes ahead. Closing the
    // question any other way counts as the first. Returns the 1-based button, or 0.
    int End(const std::vector<std::string>& labels, bool danger = false) {
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        const ImVec2 minimum(aura::ui::dpi::Px(88.0f), aura::ui::dpi::Px(32.0f));
        float width = -gap;
        for (const auto& label : labels) width += aura::ui::FittedActionButtonSize(label.c_str(), minimum).x + gap;
        ImGui::Spacing();
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(0.0f, ImGui::GetContentRegionAvail().x - width));
        int pressed = dismissed_ ? 1 : 0;
        for (std::size_t index = 0; index < labels.size(); ++index) {
            const bool last = index + 1 == labels.size();
            const auto variant = !last ? aura::ui::ButtonVariant::Quiet
                               : danger ? aura::ui::ButtonVariant::Danger : aura::ui::ButtonVariant::PrimarySearch;
            if (index) ImGui::SameLine();
            if (aura::ui::ActionButton(labels[index].c_str(), aura::ui::FittedActionButtonSize(labels[index].c_str(), minimum), variant))
                pressed = static_cast<int>(index) + 1;
        }
        if (pressed) ImGui::CloseCurrentPopup();
        reading_.reset();
        aura::ui::EndAlertDialog();
        return pressed;
    }

    // A modal nobody draws any more would keep blocking the rest of the window.
    void CloseForgotten() {
        if (!popup_ || frame_ >= ImGui::GetFrameCount() - 1) return;
        auto& open = ImGui::GetCurrentContext()->OpenPopupStack;
        for (int level = 0; level < open.Size; ++level) {
            if (open[level].PopupId != popup_) continue;
            ImGui::ClosePopupToLevel(level, true);
            break;
        }
        popup_ = 0;
    }

private:
    ImGuiID popup_ = 0;
    int frame_ = 0;
    bool dismissed_ = false;
    std::optional<ReadingTextScope> reading_;
};
PluginQuestion g_pluginQuestion;

// Where something from a plugin can land. Harken draws nothing while Windows runs a file drag,
// so the places are written down before, while a button is held.
struct PluginPlace {
    int target = 0; // HK_DROP_
    std::int64_t id = 0;
    ImRect rect;
    ImGuiWindow* window = nullptr;
};
struct PluginPlaces {
    int frame = -1;
    std::vector<PluginPlace> list;
};
PluginPlaces g_pluginPlaces[2]; // this frame's and those of the one before

// No folders, no lists that fill themselves.
bool TakesFiles(AppState& state, const Playlist& playlist) {
    return !playlist.is_folder && state.database.getSmartPlaylistFilter(playlist.id).empty();
}

PluginPlace PluginPlaceAt(AppState& state, POINT pointer, std::uint32_t targets) {
    const auto& before = g_pluginPlaces[(ImGui::GetFrameCount() - 1) & 1];
#if defined(__APPLE__)
    void* window = MacPluginWindowAt(pointer.x, pointer.y);
#else
    const HWND window = GetAncestor(WindowFromPoint(pointer), GA_ROOT);
#endif
    if (!window || before.frame != ImGui::GetFrameCount() - 1) return {};
    const auto under = [&](const ImRect& rect) {
        const auto screen = WaveformScreenRect(rect.Min.x, rect.Min.y, rect.GetWidth(), rect.GetHeight());
        return pointer.x >= screen.left && pointer.x < screen.right &&
               pointer.y >= screen.top && pointer.y < screen.bottom;
    };
    // A floating panel, the plugin's own for one, may cover a place.
    const ImGuiWindow* top = nullptr;
    for (const auto* each : ImGui::GetCurrentContext()->Windows)
        if (each->WasActive && !each->Hidden && !(each->Flags & ImGuiWindowFlags_NoMouseInputs) &&
            each->Viewport->PlatformHandle == window && under(each->Rect())) top = each->RootWindow;
    for (auto place = before.list.rbegin(); place != before.list.rend(); ++place) {
        if (!(place->target & targets) || place->window->RootWindow != top || !under(place->rect)) continue;
        if (place->target == HK_DROP_PLAYLIST &&
            std::none_of(state.playlists.begin(), state.playlists.end(), [&](const Playlist& each) { return each.id == place->id && TakesFiles(state, each); })) return {};
        return *place;
    }
    return {};
}

struct PluginLanding {
    std::string plugin;
    int target = 0;
    std::int64_t id = 0;
};
PluginLanding g_pluginLanding; // told to the plugin in the next frame

std::string g_pluginCard; // the plugin whose card follows the right button, empty while there is none
#if defined(__APPLE__)
HarkenSearch::AudioDragCard::CardSpec g_insideCard;
#endif
std::uint32_t g_pluginCardTargets = 0;
const ImGuiID g_pluginCardId = ImHashStr("##plugin-card"); // active meanwhile, so that nothing below reacts to the button

DragCardOrigin CardOrigin(const hp::DragCard& card) {
    DragCardOrigin origin;
    origin.displayName = Utf8ToWide(card.title);
    origin.peaks = card.peaks;
    origin.hasSourceRect = card.source.w > 0.0f;
    if (origin.hasSourceRect) origin.sourceRect = WaveformScreenRect(card.source.x, card.source.y, card.source.w, card.source.h);
    return origin;
}

class HarkenForPlugins final : public hp::Services {
public:
    explicit HarkenForPlugins(AppState& state) : state_(state) {}
#if defined(__APPLE__)
    ~HarkenForPlugins() override {
        // ShutdownMacPlugins runs with the main GL context current.
        NewFrame();
        for (const GLuint texture : textures_) glDeleteTextures(1, &texture);
    }
    bool libraryChanged = false;
#endif

    void NewFrame() {
        for (const GLuint texture : freed_) glDeleteTextures(1, &texture);
        freed_.clear();
    }

    void Log(int level, const std::string& text) override {
#if defined(__APPLE__)
        if (std::getenv("HARKEN_PLUGIN_PROBE")) std::fprintf(stderr, "[plugin:%d] %s\n", level, text.c_str());
#endif
        if (level == HK_LOG_INFO) DIAG_ACTION_FMT("Plugins", "%s", text.c_str());
        else DIAG_SYSTEM_FMT("Plugins", "%s", text.c_str());
    }
    void Exit() override {
#if defined(__APPLE__)
        FinishMacPluginExit();
#else
        RequestHarkenSearchExit(g_hwnd, L"plugins-stopped");
#endif
    }

    std::map<std::string, std::string>& Values() override { return state_.settings.pluginValues; }
    void Save() override { MarkSettingsDirty(state_); }
    void OpenSettings(const std::string& plugin) override {
        state_.openPluginSettings = plugin;
        state_.showSettingsDialog = true;
    }

    const char* Language() override { return PluginLanguage(); }
    std::uint32_t Color(int role) override {
        const auto& theme = ThemeColors::current();
        switch (role) {
        case HK_COLOR_TEXT: return ImGui::GetColorU32(ImGuiCol_Text);
        case HK_COLOR_TEXT_MUTED: return ImGui::GetColorU32(ImGuiCol_TextDisabled);
        case HK_COLOR_ACCENT: return ImGui::GetColorU32(theme.controlAccent);
        case HK_COLOR_WAVEFORM: return ImGui::GetColorU32(ImGuiCol_PlotLines);
        case HK_COLOR_SELECTION: return ImGui::GetColorU32(ImGuiCol_TextSelectedBg);
        case HK_COLOR_RECORD: return IM_COL32(238, 91, 82, 255);
        case HK_COLOR_WARNING: return ImGui::GetColorU32(theme.volumeClipColor);
        case HK_COLOR_LINE: return ImGui::GetColorU32(ImGuiCol_Separator);
        default: return 0;
        }
    }
    bool Button(const char* label, float width, float height, bool primary) override {
        return aura::ui::ActionButton(label, ImVec2(width, height),
                                      primary ? aura::ui::ButtonVariant::PrimarySearch : aura::ui::ButtonVariant::Secondary);
    }
    int Ask(const std::string& id, const std::string& title, const std::string& text,
            const std::vector<std::string>& buttons) override {
        if (!g_pluginQuestion.Begin(id.c_str(), title.c_str())) return 0;
        if (!text.empty()) {
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + aura::ui::dpi::Px(420.0f));
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopTextWrapPos();
        }
        return g_pluginQuestion.End(buttons);
    }

    std::uint64_t Image(std::uint64_t image, std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba) override {
        auto texture = static_cast<GLuint>(image);
        if (image && !textures_.count(texture)) return 0;
        if (!image) {
            glGenTextures(1, &texture);
            if (!texture) return 0;
            textures_.insert(texture);
        }
        GLint previous = 0;
        glGetIntegerv(GL_TEXTURE_BINDING_2D, &previous);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, static_cast<GLsizei>(width), static_cast<GLsizei>(height), 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previous));
        return texture;
    }
    // This frame may still draw it, so it goes when the next one starts.
    void FreeImage(std::uint64_t image) override {
        if (textures_.erase(static_cast<GLuint>(image))) freed_.push_back(static_cast<GLuint>(image));
    }
    bool DragFiles(const std::string& plugin, const std::vector<std::string>& paths, std::uint32_t targets,
                   const hp::DragCard& card) override {
        PluginPlace place;
        FileDragInside inside{[&](POINT pointer) { return (place = PluginPlaceAt(state_, pointer, targets)).target != 0; }};
        const auto origin = CardOrigin(card);
        ImGui::ClearActiveID();
        if (StartFileDrag(paths, &origin, 0, &inside)) return true;
        if (inside.dropped) g_pluginLanding = {plugin, place.target, place.id};
        return false;
    }
    void DragInside(const std::string& plugin, std::uint32_t targets, const hp::DragCard& card) override {
        if (!g_pluginCard.empty()) return; // already on its way, UpdatePluginCard does the rest
        g_pluginCard = plugin;
        g_pluginCardTargets = targets;
        ImGui::SetActiveID(g_pluginCardId, ImGui::GetCurrentWindow());
        const auto origin = CardOrigin(card);
        HarkenSearch::AudioDragCard::CardSpec shown;
        shown.fileName = origin.displayName;
        shown.envelope = HarkenSearch::AudioDragCard::BuildDragCardEnvelope(
            origin.peaks, origin.peakChannels, HarkenSearch::AudioDragCard::kWaveBars);
        shown.hasSourceRect = origin.hasSourceRect;
        shown.sourceLeft = origin.sourceRect.left;
        shown.sourceTop = origin.sourceRect.top;
        shown.sourceWidth = origin.sourceRect.right - origin.sourceRect.left;
        shown.sourceHeight = origin.sourceRect.bottom - origin.sourceRect.top;
        shown.animationsEnabled = Platform::Animation::ClientAreaAnimationEnabled();
#if defined(__APPLE__)
        g_insideCard = std::move(shown);
#else
        HarkenSearch::AudioDragCard::BeginDrag(shown);
#endif
    }
    float SpectrogramShare() override { return GetReadableSpectrogramPreset().blend; }

    static std::string ProfileFolder(const std::string& name) {
#if defined(__APPLE__)
        return Platform::PluginModule::SharedFolder(name);
#else
        return Platform::GetAppDataDir() + "/" + name;
#endif
    }
    std::string DataFolder(const std::string& plugin) override { return ProfileFolder("plugins/" + plugin); }
    std::string DefaultExportFolder(const std::string& name) override {
        if (!state_.settings.defaultExportPath.empty()) return state_.settings.defaultExportPath;
#if !ARIS_PREVIEW_ISOLATION
        static const auto music = Platform::PluginModule::MusicFolder();
        if (!music.empty()) return (std::filesystem::u8path(music) / std::filesystem::u8path(name)).u8string();
#endif
        return ProfileFolder("Exports/" + name);
    }
    std::string AskSave(const std::string& suggestedName) override {
        const auto dot = suggestedName.rfind('.');
        const auto extension = dot == std::string::npos ? std::string{} : suggestedName.substr(dot + 1);
        return Platform::SaveFileDialog(g_hwnd, L(Main_SaveBtn2), extension.empty() ? "" : extension + "|*." + extension, "", true, suggestedName);
    }
    std::string AskFolder() override { return OpenFolderDialog(g_hwnd); }

    std::string Library() override {
        return state_.database.isOpen() && !state_.dbSwitchInProgress ? state_.database.getMainDbPath() : std::string{};
    }
    int AddFiles(const std::string& library, const std::vector<std::string>& paths, std::int64_t playlist) override {
        if (library.empty() || library != Library()) return 0;
        std::vector<std::int64_t> ids;
        for (const auto& path : paths) {
            const auto file = std::filesystem::u8path(path).make_preferred();
            auto id = state_.database.getFileByPath(file.u8string()).id;
            if (id <= 0) {
                AudioRecord record;
                record.filePath = file.u8string();
                record.fileName = file.filename().u8string();
                record.extension = ToLowerCopySimple(file.extension().u8string());
                record.fileSize = static_cast<std::int64_t>(Platform::FileSystem::ProbeRegularFile(record.filePath).sizeBytes);
                state_.database.probeAudioFileInfo(record.filePath, record.sampleRate, record.channels,
                                                   record.totalFrames, record.durationSeconds);
                if (record.totalFrames && state_.database.addExplicitLibraryFile(record, true)) {
                    id = state_.database.getFileByPath(record.filePath).id;
#if defined(__APPLE__)
                    libraryChanged = true;
#endif
                }
            }
            if (id > 0) ids.push_back(id);
        }
        if (ids.empty()) return 0;
        int added = static_cast<int>(ids.size());
        if (playlist > 0) {
            const auto result = state_.database.addManyToPlaylist(playlist, ids);
            RefreshPlaylistTargetAfterDrop(state_, playlist, result.addedFiles);
            added = result.addedFiles + result.alreadyInPlaylist;
        }
        RefreshSearchResults(state_, true);
        return added;
    }
    bool PlaylistAt(std::uint32_t index, std::int64_t& id, std::string& name) override {
        for (const auto& playlist : state_.playlists) {
            if (!TakesFiles(state_, playlist) || index-- > 0) continue;
            id = playlist.id;
            name = playlist.name;
            return true;
        }
        return false;
    }

    void Play(const std::string& path, bool start) override {
        state_.pluginAudition = std::filesystem::u8path(path).make_preferred().u8string();
        state_.currentFileId = 0;
        state_.audioEngine.loadFileAsync(state_.pluginAudition, start);
    }
    std::string Loaded() override { return state_.audioEngine.getLoadedFilePath(); }
    std::string OutputName() override { return state_.audioEngine.getCurrentOutputDeviceName(); }
    float WaveformScale() override { return state_.waveformAmplitudeScale; }

private:
    AppState& state_;
    std::set<GLuint> textures_;
    std::vector<GLuint> freed_;
};

struct Plugins {
    explicit Plugins(AppState& state)
        : services(state), host(services, hp::Store(Folder(), {Key()}), hp::ParseVersion(SOUNDMANAGER_VERSION_STRING).value_or(hp::Version{})) {}

    // Builds that take unsigned plugins keep them apart, so none of those ends up in a release.
    static std::string Folder() {
#if ARIS_PREVIEW_ISOLATION
        return Platform::HarkenUserData::PreviewIsolationRootUtf8() + "/plugins";
#elif defined(ARIS_BOOTSTRAP_PACKAGE_PUBLIC_KEY_HEX)
        return Platform::PluginModule::SharedFolder("HarkenSearchPlugins");
#else
        return Platform::PluginModule::SharedFolder("HarkenSearchPlugins-dev");
#endif
    }
    static std::string Key() {
#if defined(ARIS_BOOTSTRAP_PACKAGE_PUBLIC_KEY_HEX) && !ARIS_PREVIEW_ISOLATION
        return ARIS_BOOTSTRAP_PACKAGE_PUBLIC_KEY_HEX;
#else
        return {};
#endif
    }

    HarkenForPlugins services;
    hp::Host host;
    int frame = -1;
};
std::unique_ptr<Plugins> g_plugins;

#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
std::map<std::string, std::pair<int, ImVec4>> g_pluginPanelDrawn; // frame and screen rectangle
#endif

void DrawPluginPanel(const std::string& id) {
    auto* plugin = g_plugins->host.Find(id);
    const ImVec2 position = ImGui::GetCursorScreenPos(), size = ImGui::GetContentRegionAvail();
#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
    g_pluginPanelDrawn[id] = {ImGui::GetFrameCount(), ImVec4(position.x, position.y, position.x + size.x, position.y + size.y)};
#endif
    if (!plugin || size.x < 1.0f || size.y < 1.0f) return;
    ReadingTextScope reading;
    g_plugins->host.Draw(*plugin, {position.x, position.y, size.x, size.y}, aura::ui::dpi::UiScale());
}

PluginPanel& AddPluginPanel(AppState& state, const hp::Plugin& plugin) {
    auto& panel = state.pluginPanels.emplace_back();
    panel.module = "mod-plugin-" + plugin.id;
    panel.draw = [id = plugin.id] { DrawPluginPanel(id); };
    const auto& wish = *plugin.manifest.panel;
    const float scale = aura::ui::dpi::UiScale();
    panel.state.visible = false;
    panel.state.dockSide = wish.side == hp::PanelSide::Left ? DockSide::Left : wish.side == hp::PanelSide::Right ? DockSide::Right
                         : wish.side == hp::PanelSide::Top ? DockSide::Top : DockSide::Bottom;
    panel.state.dockedWidth = wish.width;
    panel.state.dockedHeight = wish.height * scale;
    panel.state.floatW = wish.width * scale;
    panel.state.floatH = wish.height * scale;
    auto& values = state.settings.pluginValues;
    std::unordered_map<std::string, std::string> saved(values.begin(), values.end());
    LoadPanelState(saved, PluginPanelKey(panel), panel.state);
    // From here on the panel itself knows best.
    for (auto value = values.begin(); value != values.end();)
        value = value->first.rfind(PluginPanelKey(panel) + "_", 0) == 0 ? values.erase(value) : std::next(value);
    panel.wanted = panel.state.visible;
    panel.state.visible = false;
    return panel;
}

void UpdatePluginPanels(AppState& state) {
    auto& host = g_plugins->host;
    for (const auto& plugin : host.Plugins()) {
        const auto& wish = plugin.manifest.panel;
        if (!wish) continue;
        auto* panel = FindPluginPanel(state, "mod-plugin-" + plugin.id);
        if (!panel) panel = &AddPluginPanel(state, plugin);
        panel->title = plugin.manifest.name.In(PluginLanguage());
        aura::ui::dock::PluginModuleMinimums()[panel->module] = {wish->minWidth, wish->minHeight};
    }
    for (auto& panel : state.pluginPanels) {
        auto* plugin = host.Find(std::string_view(panel.module).substr(std::strlen("mod-plugin-")));
        const bool running = plugin && plugin->Running() && plugin->manifest.panel;
        if (running != panel.running) {
            panel.running = running;
            if (running) panel.state.visible = panel.wanted;
            else panel.wanted = std::exchange(panel.state.visible, false);
        }
        if (std::exchange(panel.open, panel.state.visible) && !panel.open && running) host.PanelClosed(*plugin);
    }
}

void StartPlugins(AppState& state) {
    if (g_plugins) return;
    g_plugins = std::make_unique<Plugins>(state);
    g_plugins->host.Start();
    UpdatePluginPanels(state);
    // A tab may still remember a plugin that has been removed in the meantime.
    for (const auto& group : std::vector(state.dockTabGroups.All()))
        for (const auto& member : group.members)
            if (member.rfind("mod-plugin-", 0) == 0 && !FindPluginPanel(state, member)) state.dockTabGroups.Detach(member);
}

std::string PluginProblemText(const hp::Plugin* plugin, const hp::Manifest& manifest, hp::Problem problem) {
    const auto harken = hp::ParseVersion(SOUNDMANAGER_VERSION_STRING).value_or(hp::Version{});
    char text[256]{};
    switch (problem) {
    case hp::Problem::None: return plugin && plugin->Stopping() ? L(Plugins_Stopping) : "";
    case hp::Problem::Broken: return L(Plugins_Broken);
    case hp::Problem::NotSigned: return L(Plugins_NotSigned);
    case hp::Problem::NeedsHarken:
        if (!(harken < manifest.minHarken)) return L(Plugins_NeedsNewerHarken);
        std::snprintf(text, sizeof(text), L(Plugins_NeedsHarkenFmt), manifest.minHarken.Text().c_str());
        return text;
    case hp::Problem::TooOld: return L(Plugins_TooOld);
    case hp::Problem::OtherSystem: return L(Plugins_OtherSystem);
    case hp::Problem::NotWritable: return L(Plugins_NotWritable);
    case hp::Problem::Crashed: return L(Plugins_Crashed);
    case hp::Problem::WouldNotStart: return L(Plugins_WouldNotStart);
    }
    return {};
}

// Installed files that no longer check out. Only installing the plugin again helps.
bool PluginDamaged(hp::Problem problem) { return problem == hp::Problem::Broken || problem == hp::Problem::NotSigned; }

std::string PluginPublisher() { return Plugins::Key().empty() ? L(Plugins_Unsigned) : "X.D. Network Inc."; }

std::string PluginUses(const hp::Manifest& manifest) {
    const std::pair<const char*, const char*> known[]{
        {"system-audio", L(Plugins_UsesSystemAudio)}, {"export", L(Plugins_UsesExport)},
        {"library", L(Plugins_UsesLibrary)}, {"player", L(Plugins_UsesPlayer)}};
    std::string text;
    for (const auto& use : manifest.uses) {
        const auto found = std::find_if(std::begin(known), std::end(known), [&](const auto& item) { return use == item.first; });
        text += (text.empty() ? "" : L(Plugins_UsesSeparator)) + (found == std::end(known) ? use : std::string(found->second));
    }
    return text;
}

// "label   value" lines, the values below each other.
void PluginFacts(const std::vector<std::pair<const char*, std::string>>& facts, float right) {
    float column = 0.0f;
    for (const auto& [label, value] : facts) column = std::max(column, ImGui::CalcTextSize(label).x);
    const float left = ImGui::GetCursorPosX();
    for (const auto& [label, value] : facts) {
        if (value.empty()) continue;
        ImGui::SetCursorPosX(left);
        ImGui::TextDisabled("%s", label);
        ImGui::SameLine(left + column + aura::ui::dpi::Px(20.0f));
        ImGui::PushTextWrapPos(right);
        ImGui::TextUnformatted(value.c_str());
        ImGui::PopTextWrapPos();
    }
}

// True when the user asked to update Harken, because the package wants a newer one.
bool AskAboutPackage() {
    auto& host = g_plugins->host;
    const auto* offer = host.Pending();
    if (!offer) return false;
    const auto& checked = offer->staged.checked;
    const auto& manifest = checked.manifest;
    const bool possible = checked.problem == hp::Problem::None;
    const auto name = manifest.name.In(PluginLanguage());
    // The same version over damaged files. A damaged plugin.json leaves no version to compare.
    const auto* there = host.Find(manifest.id);
    const bool repair = offer->installed && there && PluginDamaged(there->problem) &&
                        (*offer->installed == manifest.version || there->manifest.id.empty());
    const bool outdated = checked.problem == hp::Problem::NeedsHarken;
    char title[256];
    std::snprintf(title, sizeof(title),
                  !possible ? "%s" : repair ? L(Plugins_ReinstallTitleFmt) : offer->installed ? L(Plugins_UpdateTitleFmt) : L(Plugins_InstallTitleFmt),
                  possible ? name.c_str() : L(Plugins_CannotInstall));
    if (!g_pluginQuestion.Begin("###plugin-package", title)) return false;
    const float right = ImGui::GetCursorPosX() + aura::ui::dpi::Px(420.0f);
    int answer = 0;
    if (possible) {
        auto version = manifest.version.Text();
        if (offer->installed && !repair && !(*offer->installed == manifest.version)) version = offer->installed->Text() + " \xE2\x86\x92 " + version;
        PluginFacts({{L(Plugins_Version), version}, {L(Plugins_Publisher), PluginPublisher()}, {L(Plugins_Uses), PluginUses(manifest)}}, right);
        answer = g_pluginQuestion.End({L(Cancel), repair ? L(Plugins_Reinstall) : offer->installed ? L(Plugins_Update) : L(Plugins_Install)});
    } else {
        ImGui::PushTextWrapPos(right);
        if (!name.empty()) ImGui::TextUnformatted((name + " " + manifest.version.Text()).c_str());
        ImGui::TextUnformatted(PluginProblemText(nullptr, manifest, checked.problem).c_str());
        ImGui::PopTextWrapPos();
        answer = outdated ? g_pluginQuestion.End({L(Close), L(Plugins_UpdateHarken)}) : g_pluginQuestion.End({L(Close)});
    }
    if (answer) host.Answer(possible && answer == 2);
    return outdated && answer == 2;
}

// Follows a card picked up with the right button until it lands or is let go elsewhere.
void UpdatePluginCard(AppState& state) {
    if (g_pluginCard.empty()) return;
    const auto* plugin = g_plugins->host.Find(g_pluginCard);
    const auto mouse = ImGui::GetMousePos();
    const auto screen = WaveformScreenRect(mouse.x, mouse.y, 0.0f, 0.0f);
    const bool cancelled = !plugin || !plugin->Running() || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    const auto place = cancelled ? PluginPlace{} : PluginPlaceAt(state, {screen.left, screen.top}, g_pluginCardTargets);
    if (!cancelled && ImGui::IsMouseDown(ImGuiMouseButton_Right)) {
        ImGui::KeepAliveID(g_pluginCardId);
        if (place.target)
            ImGui::GetForegroundDrawList(place.window->Viewport)->AddRect(place.rect.Min, place.rect.Max,
                ImGui::GetColorU32(ThemeColors::current().waveformSelectionEdge), 0.0f, 0, 1.0f);
#if defined(__APPLE__)
        using namespace HarkenSearch::AudioDragCard;
        auto* viewport = ImGui::FindViewportByPlatformHandle(MacPluginWindowAt(screen.left, screen.top));
        auto* draw = ImGui::GetForegroundDrawList(viewport ? viewport : ImGui::GetMainViewport());
        const ImVec2 at(mouse.x + kCursorGap, mouse.y + kCursorGap);
        draw->AddRectFilled(at, {at.x+kCardWidth,at.y+kCardHeight}, ImGui::GetColorU32(ImGuiCol_PopupBg), kCardRadius);
        draw->AddRect(at, {at.x+kCardWidth,at.y+kCardHeight}, ImGui::GetColorU32(place.target ? ImGuiCol_CheckMark : ImGuiCol_Border), kCardRadius);
        auto& bars = g_insideCard.envelope;
        for (size_t i=0; i<bars.size(); ++i) {
            float x = at.x+kPaddingX+(i+.5f)*(kCardWidth-2*kPaddingX)/bars.size();
            float y = at.y+kPaddingTop+kWaveHeight*.5f;
            float half = std::max(.5f,bars[i]*kWaveHeight*.5f);
            draw->AddLine({x,y-half},{x,y+half},ImGui::GetColorU32(ImGuiCol_PlotLines));
        }
        draw->PushClipRect(at,{at.x+kCardWidth,at.y+kCardHeight});
        draw->AddText(nullptr, 13, {at.x+kPaddingX,at.y+kPaddingTop+kWaveHeight+kCaptionGap},
                      ImGui::GetColorU32(ImGuiCol_Text),WideToUtf8(g_insideCard.fileName).c_str());
        draw->PopClipRect();
#else
        HarkenSearch::AudioDragCard::SetDropIndicator(place.target != 0);
        HarkenSearch::AudioDragCard::UpdateDragPosition();
#endif
        return;
    }
    if (ImGui::GetActiveID() == g_pluginCardId) ImGui::ClearActiveID();
#if defined(__APPLE__)
    g_insideCard = {};
#else
    HarkenSearch::AudioDragCard::EndDrag(place.target != 0);
#endif
    g_pluginLanding = {std::exchange(g_pluginCard, {}), place.target, place.id};
}

// Once per frame, as late as possible and inside Settings while that is open: a question has to
// be drawn within the dialog it appears on top of. True when the user asked to update Harken.
bool RunPlugins(AppState& state) {
    if (!g_plugins || g_plugins->frame == ImGui::GetFrameCount()) return false;
    g_plugins->frame = ImGui::GetFrameCount();
    g_plugins->services.NewFrame();
    g_pluginQuestion.CloseForgotten();
    for (const auto& package : std::exchange(state.pluginPackages, {})) g_plugins->host.Open(package);
    UpdatePluginCard(state);
    if (const auto landing = std::exchange(g_pluginLanding, {}); landing.target)
        g_plugins->host.Dropped(landing.plugin, landing.target, landing.id);
    g_plugins->host.Frame();
    const bool updateHarken = AskAboutPackage();
    UpdatePluginPanels(state);
    return updateHarken;
}

bool PluginHasSettings(const hp::Plugin& plugin) { return plugin.Running() && !plugin.manifest.settings.empty(); }

void OpenPluginPanel(AppState& state, const std::string& id) {
    auto* panel = FindPluginPanel(state, "mod-plugin-" + id);
    if (!panel || !panel->running) return;
    panel->state.visible = true;
    if (const auto* group = state.dockTabGroups.Find(panel->module)) state.dockTabGroups.Select(group->id, panel->module);
    MarkSettingsDirty(state);
}

}

// For the parts of the window that take something from a plugin, every frame.
static void NotePluginPlace(int target, ImRect rect, std::int64_t id = 0) {
#if !(AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION)
    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left) && g_pluginCard.empty()) return;
#endif
    auto* window = ImGui::GetCurrentWindow();
    rect.ClipWith(window->InnerClipRect);
    if (rect.GetWidth() <= 0.0f || rect.GetHeight() <= 0.0f) return;
    auto& places = g_pluginPlaces[ImGui::GetFrameCount() & 1];
    if (std::exchange(places.frame, ImGui::GetFrameCount()) != ImGui::GetFrameCount()) places.list.clear();
    places.list.push_back({target, id, rect, window});
}
// The item drawn last stands for a playlist.
void NotePluginPlaylist(int64_t playlistId) {
    NotePluginPlace(HK_DROP_PLAYLIST, {ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}, playlistId);
}
// The list stands for what it shows: the library, or the playlist that is open.
static void NotePluginList(const AppState& state, const ImRect& rect) {
    if (!state.database.isOpen()) return;
    if (state.viewMode == ViewMode::Database) NotePluginPlace(HK_DROP_LIBRARY, rect);
    if (state.viewMode == ViewMode::Playlist) NotePluginPlace(HK_DROP_PLAYLIST, rect, state.selectedPlaylistId);
}

// Harken wants to close. True while a plugin still has to settle something with the user.
#if defined(__APPLE__)
bool ConsumePluginLibraryChange() {
    return g_plugins && std::exchange(g_plugins->services.libraryChanged, false);
}

void ShutdownMacPlugins() {
    g_pluginLanding = {};
    g_pluginCard.clear();
    g_plugins.reset();
}
#endif
bool HoldExitForPlugins() { return g_plugins && g_plugins->host.HoldExit(); }

#if AURA_BUILD_DIAGNOSTICS && ARIS_PREVIEW_ISOLATION
std::string PluginsForQa(AppState& state, const std::string& raw) {
    if (!g_plugins) return R"({"ok":false,"error":"plugins_not_started"})";
    const auto request = nlohmann::json::parse(raw, nullptr, false);
    if (const auto path = request.is_object() ? request.value("open", std::string{}) : std::string{}; !path.empty())
        state.pluginPackages.push_back(path);
    if (request.is_object() && request.contains("set"))
        for (const auto& item : request["set"].items()) state.settings.pluginValues[item.key()] = item.value().get<std::string>();
    if (request.is_object() && request.value("save", false)) TrySaveAppSettings(state);
    // Frame captures only see the main window, so keep dialogs inside it.
    if (request.is_object() && request.value("single_window", false)) ImGui::GetIO().ConfigFlags &= ~ImGuiConfigFlags_ViewportsEnable;
    // A private desktop has no pointer, so this says where the next file drag goes.
    if (request.is_object() && request.contains("drop_at")) {
        const auto at = WaveformScreenRect(request["drop_at"][0].get<float>(), request["drop_at"][1].get<float>(), 0.0f, 0.0f);
        g_qaDragPointer = POINT{at.left, at.top};
    }
    const auto& host = g_plugins->host;
    auto result = nlohmann::json{{"ok", true}, {"frame", ImGui::GetFrameCount()}, {"folder", Plugins::Folder()},
                                 {"plugins", nlohmann::json::array()}, {"panels", nlohmann::json::array()}, {"offer", nullptr},
                                 {"values", state.settings.pluginValues}, {"edits", harken::settings::SettingsEditor().pluginEdits},
                                 {"places", nlohmann::json::array()}};
    for (const auto& place : g_pluginPlaces[(ImGui::GetFrameCount() - 1) & 1].list)
        result["places"].push_back({{"target", place.target}, {"id", place.id}, {"rect", {place.rect.Min.x, place.rect.Min.y, place.rect.Max.x, place.rect.Max.y}}});
    for (const auto& plugin : host.Plugins())
        result["plugins"].push_back({{"id", plugin.id}, {"folder", plugin.folder}, {"version", plugin.manifest.version.Text()},
            {"enabled", plugin.enabled}, {"running", plugin.Running()}, {"stopping", plugin.Stopping()},
            {"problem", static_cast<int>(plugin.problem)}, {"status", PluginProblemText(&plugin, plugin.manifest, plugin.problem)}});
    for (const auto& panel : state.pluginPanels) {
        const auto drawn = g_pluginPanelDrawn.find(panel.module.substr(std::strlen("mod-plugin-")));
        auto item = nlohmann::json{{"module", panel.module}, {"title", panel.title}, {"running", panel.running},
            {"visible", panel.state.visible}, {"wanted", panel.wanted}, {"floating", panel.state.floating},
            {"side", static_cast<int>(panel.state.dockSide)}, {"docked_height", panel.state.dockedHeight},
            {"docked_width", panel.state.dockedWidth}};
        if (drawn != g_pluginPanelDrawn.end()) {
            const auto& rect = drawn->second.second;
            item["drawn_frame"] = drawn->second.first;
            item["rect"] = {rect.x, rect.y, rect.z, rect.w};
        }
        result["panels"].push_back(std::move(item));
    }
    if (const auto* offer = host.Pending()) {
        const auto& checked = offer->staged.checked;
        result["offer"] = {{"id", checked.manifest.id}, {"version", checked.manifest.version.Text()},
            {"problem", static_cast<int>(checked.problem)}, {"installed", offer->installed ? offer->installed->Text() : ""}};
    }
    return result.dump();
}
#endif

#endif
