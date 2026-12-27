#include "plugins/PluginHost.h"

#include "../../thirdparty/nlohmann_json.hpp"
#include "platform/plugin_module.h"
#include "platform/system.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cstring>
#include <filesystem>

namespace harken::plugins {
namespace {

constexpr char kDisabled[] = "plugins.disabled";
constexpr char kCrashed[] = "plugins.crashed"; // folders, so that an update starts with a clean slate
constexpr std::size_t kMaxValue = 4000;

double Now() { return Platform::MonotonicMilliseconds() / 1000.0; }

std::string Key(const Plugin& plugin, const std::string& key) { return "plugin." + plugin.id + "." + key; }

const SettingField* Declared(const Plugin& plugin, const std::string& key) {
    for (const auto& field : plugin.manifest.settings)
        if (field.key == key) return &field;
    return nullptr;
}

const void* GetCapability(const HkHost* host, const char* name) {
    return host && name ? Capability(*host->plugin, name) : nullptr;
}

void LogFromPlugin(const HkHost* host, std::int32_t level, const char* text) {
    if (host && text) host->owner->services().Log(level, host->plugin->id + ": " + text);
}

}

Host::Host(Services& services, Store store, Version harken)
    : services_(services), store_(std::move(store)), harken_(harken) {}

Host::~Host() {
    for (auto& plugin : plugins_) Stop(plugin);
}

// Runs a call into a plugin. The first calls of a session are noted on disk while they last:
// if they take Harken down in a way nobody can catch, the next start leaves that plugin out.
template <class Call>
bool Host::Run(Plugin& plugin, bool first, Call&& call) {
    if (first) store_.NoteRisk(plugin.folder);
    std::uint32_t code = 0;
    const bool survived = Platform::PluginModule::Guarded(call, &code);
    if (first) store_.ClearRisk();
    if (!survived) Failed(plugin, code);
    return survived;
}

void Host::Failed(Plugin& plugin, std::uint32_t code) {
    char text[64];
    std::snprintf(text, sizeof(text), "crashed (0x%08X), switched off", static_cast<unsigned>(code));
    services_.Log(HK_LOG_ERROR, plugin.id + " " + plugin.manifest.version.Text() + " " + text);
    plugin.instance = nullptr; // its state can no longer be trusted, not even to clean up
#ifdef __APPLE__
    plugin.worker.reset();
#endif
    plugin.problem = Problem::Crashed;
    List(kCrashed, plugin.folder, true);
}

void Host::Start() {
    store_.CleanUp();
    if (const auto folder = store_.TakeRisk(); !folder.empty()) List(kCrashed, folder, true);
    for (const auto& folder : store_.List()) {
        auto& plugin = plugins_.emplace_back();
        plugin.id = folder.substr(0, folder.find('/'));
        plugin.folder = folder;
        plugin.enabled = !Listed(kDisabled, plugin.id);
        if (const auto manifest = store_.Describe(folder)) plugin.manifest = *manifest;
        if (Listed(kCrashed, folder)) plugin.problem = Problem::Crashed;
        else if (plugin.enabled) Launch(plugin);
    }
}

Plugin* Host::Find(std::string_view id) {
    const auto found = std::find_if(plugins_.begin(), plugins_.end(), [&](const Plugin& plugin) { return plugin.id == id; });
    return found == plugins_.end() ? nullptr : &*found;
}

void Host::Launch(Plugin& plugin) {
    Platform::PluginModule::Module module;
    const auto described = store_.Describe(plugin.folder);
    plugin.problem = described ? CheckCompatible(*described, harken_, HARKEN_PLUGIN_API_MAJOR, HARKEN_PLUGIN_API_MINOR)
                               : Problem::Broken;
    if (plugin.problem != Problem::None) return;
    // Held from before the check until it is loaded, so nothing can be swapped in between.
    if (!module.Pin(store_.Path(plugin.folder) + "/" + described->library)) {
        plugin.problem = Problem::Broken;
        return;
    }
    const auto checked = store_.Check(plugin.folder);
    plugin.problem = checked.problem;
    if (plugin.problem != Problem::None) return;
    plugin.manifest = checked.manifest;

    plugin.self = {this, &plugin};
    plugin.api = {sizeof(HkHostApi), HARKEN_PLUGIN_API_MAJOR, HARKEN_PLUGIN_API_MINOR, &plugin.self, GetCapability, LogFromPlugin};
    plugin.calls = {};
    plugin.frames = plugin.ticks = 0;
    plugin.seen.clear();
    for (const auto& field : plugin.manifest.settings) plugin.seen[field.key] = Value(plugin, field.key);
    ReadTexts(plugin);
    Run(plugin, true, [&] {
#ifdef __APPLE__
        module.StartWorker(plugin);
#else
        const auto entry = reinterpret_cast<HkPluginEntry>(module.Load(HARKEN_PLUGIN_ENTRY_NAME));
        const auto* calls = entry ? entry(HARKEN_PLUGIN_API_MAJOR, HARKEN_PLUGIN_API_MINOR) : nullptr;
        if (!calls) return;
        // An older plugin has a shorter table; what it does not know about stays empty.
        std::memcpy(&plugin.calls, calls, std::min<std::size_t>(calls->size, sizeof(plugin.calls)));
        if (plugin.calls.create && plugin.calls.destroy && (plugin.calls.draw_panel || !plugin.manifest.panel))
            plugin.instance = plugin.calls.create(&plugin.api);
#endif
    });
    if (plugin.problem == Problem::None && !plugin.instance) plugin.problem = Problem::WouldNotStart;
}

void Host::Stop(Plugin& plugin) {
    if (plugin.Running() && Run(plugin, false, [&] { plugin.calls.destroy(plugin.instance); })) plugin.instance = nullptr;
#ifdef __APPLE__
    plugin.worker.reset();
#endif
}

// Whether the plugin is ready to go away. Saying no counts only when the user said so, and
// taking its time only while the user is being asked: a plugin cannot keep Harken open.
bool Host::Agrees(Plugin& plugin, int reason, bool& cancelled) {
    if (!plugin.Running() || !plugin.calls.stop || plugin.agreed) return true;
    if (plugin.stopUntil == 0) {
        plugin.stopUntil = Now() + stopSeconds;
        plugin.answered = false;
    }
    plugin.asking = false;
    std::int32_t answer = HK_STOPPED;
    if (!Run(plugin, false, [&] { answer = plugin.calls.stop(plugin.instance, reason); })) answer = HK_STOPPED;
    if (plugin.asking) plugin.stopUntil = Now() + stopSeconds;
    if (answer == HK_STOP_WAIT && Now() < plugin.stopUntil) return false;
    const bool stays = answer == HK_STOP_CANCELLED && plugin.answered;
    if (answer != HK_STOPPED && !stays)
        services_.Log(HK_LOG_WARNING, plugin.id + " did not stop when asked");
    plugin.stopUntil = 0;
    plugin.agreed = !stays;
    cancelled = cancelled || stays; // one of them is enough when all are asked
    return plugin.agreed;
}

void Host::Continue(Plugin& plugin) {
    const int reason = plugin.next == Plugin::Next::Update ? HK_STOP_UPDATE
                     : plugin.next == Plugin::Next::Remove ? HK_STOP_REMOVE : HK_STOP_DISABLE;
    bool cancelled = false;
    if (!Agrees(plugin, reason, cancelled)) {
        if (!cancelled) return;
        store_.Discard(plugin.update);
        plugin.update = {};
        plugin.next = Plugin::Next::Nothing;
        return;
    }
    Stop(plugin);
    plugin.agreed = false;
    const auto next = plugin.next;
    plugin.next = Plugin::Next::Nothing;
    if (next == Plugin::Next::Disable) {
        plugin.enabled = false;
        List(kDisabled, plugin.id, true);
    } else if (next == Plugin::Next::Update) {
        Update(plugin);
    } else if (next == Plugin::Next::Remove && store_.Remove(plugin.id)) {
        List(kDisabled, plugin.id, false);
        List(kCrashed, plugin.folder, false);
        plugin.next = next; // Frame() takes it off the list
    } else {
        plugin.problem = Problem::NotWritable;
    }
}

void Host::Update(Plugin& plugin) {
    const auto folder = store_.Commit(plugin.update);
    if (folder.empty()) {
        Offer failed{std::move(plugin.update), std::nullopt};
        failed.staged.checked.problem = Problem::NotWritable;
        plugin.update = {};
        if (!offer_) offer_ = std::move(failed);
        if (plugin.folder.empty()) return;
    } else {
        List(kCrashed, plugin.folder, false);
        plugin.folder = folder;
    }
    plugin.update = {};
    plugin.enabled = true;
    List(kDisabled, plugin.id, false);
    Launch(plugin);
}

void Host::Frame() {
    inFrame_ = true;
    if (staging_.valid() && staging_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        Offer offer{staging_.get(), std::nullopt};
        auto& checked = offer.staged.checked;
        if (checked.problem == Problem::None)
            checked.problem = CheckCompatible(checked.manifest, harken_, HARKEN_PLUGIN_API_MAJOR, HARKEN_PLUGIN_API_MINOR);
        if (const auto* plugin = Find(checked.manifest.id)) offer.installed = plugin->manifest.version;
        offer_ = std::move(offer);
    }
    if (!offer_ && !staging_.valid() && !packages_.empty()) {
        staging_ = std::async(std::launch::async, [store = store_, package = packages_.front()] { return store.Stage(package); });
        packages_.pop_front();
    }

    for (auto plugin = plugins_.begin(); plugin != plugins_.end();) {
        if (plugin->Running()) Notify(*plugin);
        if (plugin->Running() && plugin->calls.tick)
            Run(*plugin, plugin->ticks++ == 0, [&] { plugin->calls.tick(plugin->instance); });
        if (plugin->Stopping()) Continue(*plugin);
        const auto current = plugin++;
        if (current->next == Plugin::Next::Remove && !current->Running())
            retired_.splice(retired_.end(), plugins_, current);
    }

    if (closing_) {
        bool ready = true, cancelled = false;
        for (auto& plugin : plugins_) ready = Agrees(plugin, HK_STOP_EXIT, cancelled) && ready;
        if (ready || cancelled) {
            closing_ = false;
            for (auto& plugin : plugins_) {
                if (ready) Stop(plugin);
                plugin.agreed = false;
                plugin.stopUntil = 0;
            }
            if (ready) services_.Exit();
        }
    }
    inFrame_ = false;
}

bool Host::HoldExit() {
    // Usually nobody minds and Harken closes right away. A plugin that needs the user gets
    // its turn in Frame(), where a question can be shown.
    bool ready = true, cancelled = false;
    for (auto& plugin : plugins_) ready = Agrees(plugin, HK_STOP_EXIT, cancelled) && ready;
    closing_ = !ready;
    if (ready)
        for (auto& plugin : plugins_) Stop(plugin);
    return closing_;
}

void Host::SetEnabled(Plugin& plugin, bool enabled) {
    if (!enabled) {
        if (plugin.next == Plugin::Next::Nothing) plugin.next = Plugin::Next::Disable;
        return;
    }
    if (plugin.next == Plugin::Next::Disable) plugin.next = Plugin::Next::Nothing;
    plugin.enabled = true;
    List(kDisabled, plugin.id, false);
    List(kCrashed, plugin.folder, false);
    if (!plugin.Running()) Launch(plugin);
}

void Host::Remove(Plugin& plugin) {
    if (plugin.next != Plugin::Next::Update) plugin.next = Plugin::Next::Remove;
}

void Host::Open(const std::string& package) { packages_.push_back(package); }

void Host::Answer(bool install) {
    if (!offer_) return;
    auto offer = std::move(*offer_);
    offer_.reset();
    if (!install || offer.staged.checked.problem != Problem::None) {
        store_.Discard(offer.staged);
        return;
    }
    const auto& id = offer.staged.checked.manifest.id;
    auto* plugin = Find(id);
    if (!plugin) {
        plugin = &plugins_.emplace_back();
        plugin->id = id;
        plugin->manifest = offer.staged.checked.manifest;
        plugin->update = std::move(offer.staged);
        Update(*plugin);
        if (plugin->folder.empty()) plugins_.pop_back();
        return;
    }
    plugin->update = std::move(offer.staged);
    plugin->next = Plugin::Next::Update;
}

void Host::Draw(Plugin& plugin, const HkRect& area, float scale) {
    if (!plugin.Running() || !plugin.calls.draw_panel) return;
    const HkPanelFrame frame{sizeof(HkPanelFrame), area, scale, ++plugin.frames};
    ImGuiErrorRecoveryState before;
    ImGui::ErrorRecoveryStoreState(&before);
    plugin.drawing = inFrame_ = true;
    const bool survived = Run(plugin, plugin.frames == 1, [&] { plugin.calls.draw_panel(plugin.instance, &frame); });
    plugin.drawing = inFrame_ = false;
    for (; plugin.clips > 0; --plugin.clips) ImGui::PopClipRect();
    if (!survived) {
        auto& io = ImGui::GetIO();
        const bool asserts = io.ConfigErrorRecoveryEnableAssert;
        io.ConfigErrorRecoveryEnableAssert = false;
        ImGui::ErrorRecoveryTryToRecoverState(&before);
        io.ConfigErrorRecoveryEnableAssert = asserts;
    }
}

void Host::Dropped(const std::string& id, int target, std::int64_t targetId) {
    auto* plugin = Find(id);
    if (plugin && plugin->Running() && plugin->calls.dropped)
        Run(*plugin, false, [&] { plugin->calls.dropped(plugin->instance, target, targetId); });
}

void Host::PanelClosed(Plugin& plugin) {
    if (plugin.Running() && plugin.calls.panel_closed) Run(plugin, false, [&] { plugin.calls.panel_closed(plugin.instance); });
}

std::string Host::Value(const Plugin& plugin, const std::string& key) const {
    const auto& values = services_.Values();
    const auto found = values.find(Key(plugin, key));
    const auto* field = Declared(plugin, key);
    if (found != values.end()) {
        const auto& value = found->second;
        // An update may have dropped a choice or allow less than before.
        if (field && (field->kind == SettingKind::Choice || field->kind == SettingKind::Number)) {
            for (const auto& option : field->options)
                if (option.value == value) return value;
            if (const auto number = ParseNumber(value); number && field->kind == SettingKind::Number)
                return std::to_string(std::clamp(*number, field->low, field->high));
        } else if (!field || field->kind != SettingKind::Folder || !value.empty()) {
            return value;
        }
    }
    if (!field) return {};
    if (field->kind != SettingKind::Folder) return field->fallback;
    const auto& name = plugin.manifest.name.en;
    const auto library = field->fallback == kNextToLibrary ? services_.Library() : std::string{};
    if (library.empty()) return services_.DefaultExportFolder(name);
    return (std::filesystem::u8path(library).parent_path() / std::filesystem::u8path(name)).make_preferred().u8string();
}

void Host::SetValue(Plugin& plugin, const std::string& key, const std::string& value) {
    if (value.size() > kMaxValue || value.find_first_of("\r\n") != std::string::npos) {
        services_.Log(HK_LOG_ERROR, plugin.id + ": " + key + " was not saved, a value is one line of up to 4000 bytes");
        return;
    }
    if (Declared(plugin, key)) plugin.seen[key] = value;
    auto& stored = services_.Values()[Key(plugin, key)];
    if (stored == value) return;
    stored = value;
    services_.Save();
}

void Host::Notify(Plugin& plugin) {
    if (plugin.language != services_.Language()) ReadTexts(plugin);
    for (const auto& field : plugin.manifest.settings) {
        const auto value = Value(plugin, field.key);
        auto& seen = plugin.seen[field.key];
        if (seen == value) continue;
        seen = value;
        if (plugin.calls.setting_changed &&
            !Run(plugin, false, [&] { plugin.calls.setting_changed(plugin.instance, field.key.c_str(), value.c_str()); })) return;
    }
}

void Host::ReadTexts(Plugin& plugin) {
    plugin.language = services_.Language();
    plugin.texts.clear();
    const auto root = nlohmann::json::parse(store_.ReadText(plugin.folder, "locale/" + plugin.language + ".json"), nullptr, false);
    if (!root.is_object()) return;
    for (const auto& item : root.items())
        if (item.value().is_string()) plugin.texts[item.key()] = item.value().get<std::string>();
}

std::vector<std::pair<std::string, std::string>> Host::Options(Plugin& plugin, const SettingField& field) {
    std::vector<std::pair<std::string, std::string>> options;
    for (const auto& option : field.options) options.emplace_back(option.value, option.label.In(services_.Language()));
    if (field.kind != SettingKind::Dynamic || !plugin.Running() || !plugin.calls.setting_option) return options;
    for (std::uint32_t index = 0; index < 100 && plugin.Running(); ++index) {
        char value[1024]{}, label[512]{};
        std::int32_t more = 0;
        Run(plugin, false, [&] {
            more = plugin.calls.setting_option(plugin.instance, field.key.c_str(), index, value, sizeof(value), label, sizeof(label));
        });
        if (!more) break;
        value[sizeof(value) - 1] = label[sizeof(label) - 1] = 0;
        options.emplace_back(value, label);
    }
    return options;
}

std::string Host::Info(Plugin& plugin, const SettingField& field) {
    char text[1024]{};
    if (plugin.Running() && plugin.calls.setting_text)
        Run(plugin, false, [&] { plugin.calls.setting_text(plugin.instance, field.key.c_str(), text, sizeof(text)); });
    text[sizeof(text) - 1] = 0;
    return text;
}

// Comma separated; neither ids nor folders contain a comma.
bool Host::Listed(const char* list, const std::string& item) const {
    const auto& values = services_.Values();
    const auto found = values.find(list);
    return found != values.end() && ("," + found->second + ",").find("," + item + ",") != std::string::npos;
}

void Host::List(const char* list, const std::string& item, bool on) {
    if (Listed(list, item) == on) return;
    auto& text = services_.Values()[list];
    if (on) {
        text += (text.empty() ? "" : ",") + item;
    } else {
        const auto all = "," + text + ",";
        const auto at = all.find("," + item + ",");
        const auto left = all.substr(0, at) + all.substr(at + item.size() + 1);
        text = left.size() > 2 ? left.substr(1, left.size() - 2) : std::string{};
    }
    services_.Save();
}

}
