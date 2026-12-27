#pragma once

#include "../../sdk/include/harken_plugin.h"
#include "plugins/PluginStore.h"

#include <cstdint>
#include <functional>
#include <future>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// The UI thread drives plugin callbacks, directly on Windows or via a Mac worker.
// Package inspection runs in the background.
namespace harken::plugins {

class Host;
struct Plugin;

// The small waveform that follows the pointer.
struct DragCard {
    std::string title;
    HkRect source{};
    std::vector<float> peaks;
};

// What the rest of Harken does on behalf of plugins. main.cpp has the real one.
class Services {
public:
    virtual ~Services() = default;

    virtual void Log(int level, const std::string& text) = 0; // any thread
    virtual void Exit() = 0; // every plugin has stopped; Harken may close now

    // One-line values kept with Harken's own settings.
    virtual std::map<std::string, std::string>& Values() = 0;
    virtual void Save() = 0;
    virtual void OpenSettings(const std::string& plugin) = 0;

    virtual const char* Language() = 0; // "zh", "en" or "ja"
    virtual std::uint32_t Color(int role) = 0;
    virtual bool Button(const char* label, float width, float height, bool primary) = 0;
    // The 1-based button, or 0 while the user has not answered.
    virtual int Ask(const std::string& id, const std::string& title, const std::string& text,
                    const std::vector<std::string>& buttons) = 0;
    virtual std::uint64_t Image(std::uint64_t image, std::uint32_t width, std::uint32_t height, const std::uint8_t* rgba) = 0;
    virtual void FreeImage(std::uint64_t image) = 0;
    virtual bool DragFiles(const std::string& plugin, const std::vector<std::string>& paths, std::uint32_t targets,
                           const DragCard& card) = 0;
    virtual void DragInside(const std::string& plugin, std::uint32_t targets, const DragCard& card) = 0;
    virtual float SpectrogramShare() = 0;

    virtual std::string DataFolder(const std::string& plugin) = 0;
    virtual std::string DefaultExportFolder(const std::string& pluginName) = 0;
    virtual std::string AskSave(const std::string& suggestedName) = 0;
    virtual std::string AskFolder() = 0;

    virtual std::string Library() = 0;
    virtual int AddFiles(const std::string& library, const std::vector<std::string>& paths, std::int64_t playlist) = 0;
    virtual bool PlaylistAt(std::uint32_t index, std::int64_t& id, std::string& name) = 0;

    virtual void Play(const std::string& path, bool start) = 0;
    virtual std::string Loaded() = 0;
    virtual std::string OutputName() = 0;
    virtual float WaveformScale() = 0;
};

}

// The opaque handle a plugin passes back with every call.
struct HkHost {
    harken::plugins::Host* owner = nullptr;
    harken::plugins::Plugin* plugin = nullptr;
};

namespace harken::plugins {

struct Plugin {
    std::string id, folder;
    Manifest manifest;
    Problem problem = Problem::None;
    bool enabled = true; // the user's switch

    bool Running() const { return instance != nullptr; }
    bool Stopping() const { return next != Next::Nothing; }

    // What follows belongs to Host.
    enum class Next { Nothing, Disable, Update, Remove };
    Next next = Next::Nothing;
    Store::Staged update;
    double stopUntil = 0;
    bool asking = false, answered = false, agreed = false; // the user, while stopping

#ifdef __APPLE__
    // Owns the helper even if a callback fails before create() returns.
    std::shared_ptr<struct MacWorker> worker;
#endif
    HkHost self;
    HkHostApi api{};
    HkPluginApi calls{};
    HkPlugin* instance = nullptr;
    std::uint64_t frames = 0, ticks = 0;
    bool drawing = false;
    int clips = 0;
    std::string language;
    std::map<std::string, std::string, std::less<>> texts;
    std::map<std::string, std::string> seen; // settings as the plugin last heard them
};

class Host {
public:
    struct Offer {
        Store::Staged staged;
        std::optional<Version> installed;
    };

    Host(Services& services, Store store, Version harken);
    ~Host();

    void Start();
    void Frame(); // once per UI frame, between ImGui's NewFrame and Render

    // Harken wants to close. True when a plugin still has something to settle with the user;
    // Services::Exit follows once it has, unless the user changes their mind.
    bool HoldExit();

    const std::list<Plugin>& Plugins() const { return plugins_; }
    Plugin* Find(std::string_view id);

    void SetEnabled(Plugin& plugin, bool enabled);
    void Remove(Plugin& plugin);

    // Looks at a package in the background, then waits in Pending() for the user's decision.
    void Open(const std::string& package);
    const Offer* Pending() const { return offer_ ? &*offer_ : nullptr; }
    void Answer(bool install);

    void Draw(Plugin& plugin, const HkRect& area, float scale);
    void Dropped(const std::string& id, int target, std::int64_t targetId);
    void PanelClosed(Plugin& plugin);
    bool InFrame() const { return inFrame_; }

    std::string Value(const Plugin& plugin, const std::string& key) const;
    void SetValue(Plugin& plugin, const std::string& key, const std::string& value);
    std::vector<std::pair<std::string, std::string>> Options(Plugin& plugin, const SettingField& field); // value, label
    std::string Info(Plugin& plugin, const SettingField& field);

    // How long a plugin that is not asking the user anything may take to stop.
    double stopSeconds = 10;
    // Every text a panel draws and the area it has to fit in; only the plugin check listens.
    std::function<void(const char* text, const HkRect& area, const HkRect& clip)> watchText;

    Services& services() { return services_; }
    bool OnUiThread() const { return std::this_thread::get_id() == uiThread_; }

private:
    void Launch(Plugin& plugin);
    void Stop(Plugin& plugin);
    bool Agrees(Plugin& plugin, int reason, bool& cancelled);
    void Continue(Plugin& plugin);
    void Update(Plugin& plugin);
    void Notify(Plugin& plugin);
    void ReadTexts(Plugin& plugin);
    void Failed(Plugin& plugin, std::uint32_t code);
    template <class Call>
    bool Run(Plugin& plugin, bool first, Call&& call);

    bool Listed(const char* list, const std::string& item) const;
    void List(const char* list, const std::string& item, bool on);

    Services& services_;
    Store store_;
    Version harken_;
    std::thread::id uiThread_ = std::this_thread::get_id();
    std::list<Plugin> plugins_;
    std::list<Plugin> retired_; // a plugin's threads may still hold its handle
    std::optional<Offer> offer_;
    std::list<std::string> packages_;
    std::future<Store::Staged> staging_;
    bool inFrame_ = false, closing_ = false;
};

// The table behind an ability name, or nullptr when there is none or the plugin did not declare it.
const void* Capability(const Plugin& plugin, std::string_view name);

}
