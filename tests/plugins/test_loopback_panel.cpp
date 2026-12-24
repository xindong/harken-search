// Harken Loopback as a user meets it: the real plugin in the real host, operated with the mouse.
// Only the sound card is replaced, by loopback_test_capture.cpp.
#include "fake_harken.h"

#include "Analysis.h"

#include <set>

namespace {

constexpr HkRect kArea{100, 100, 400, 150};
constexpr float kMiddle = kArea.y + kArea.h / 2;
constexpr char kId[] = "harken.loopback";

std::string ReadFile(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

// Left samples of an exported 24-bit stereo WAV.
std::vector<int> ReadWave(const fs::path& path) {
    const auto bytes = ReadFile(path);
    const auto data = bytes.find("data");
    std::vector<int> samples;
    CHECK(bytes.compare(0, 4, "RIFF") == 0 && data != bytes.npos);
    if (data == bytes.npos) return samples;
    for (auto at = data + 8; at + 6 <= bytes.size(); at += 6)
        samples.push_back((static_cast<unsigned char>(bytes[at]) | static_cast<unsigned char>(bytes[at + 1]) << 8 |
                           static_cast<signed char>(bytes[at + 2]) * 65536));
    return samples;
}

// Whether the file holds exactly these frames of the test signal.
bool Holds(const fs::path& path, int first, int count) {
    const auto samples = ReadWave(path);
    if (static_cast<int>(samples.size()) != count) return false;
    for (int index = 0; index < count; ++index)
        if (std::abs(samples[index] - static_cast<int>((first + index) / 960000.0 * 8388607)) > 1) return false;
    return true;
}

std::vector<fs::path> FilesIn(const fs::path& folder) {
    std::vector<fs::path> files;
    std::error_code error;
    for (const auto& file : fs::directory_iterator(folder, error))
        if (file.is_regular_file()) files.push_back(file.path());
    return files;
}

struct App {
    FakeHarken harken;
    fs::path folder, data;
    std::unique_ptr<Host> host;
    std::set<std::string> texts; // drawn in the last frame
    std::map<std::string, HkRect> at; // where each of them was last drawn
    int drop = 0;                // let go over this target in the next frame
    std::int64_t dropId = 0;
    HkRect area = kArea;         // of the panel

    App(const char* name, const char* mode, const char* source = "") : folder(root / name), data(folder / "data" / kId) {
        harken.data = (folder / "data").u8string();
        harken.exports = (folder / "exports").u8string();
        harken.library = (folder / "sounds" / "harken.db").u8string();
        fs::create_directories(folder / "sounds");
        harken.values["plugin.harken.loopback.mode"] = mode;
        harken.values["plugin.harken.loopback.source"] = source;
        host = std::make_unique<Host>(harken, Store((folder / "plugins").u8string(), {}), *ParseVersion("999.0.0"));
        host->watchText = [this](const char* text, const HkRect& drawn, const HkRect&) { texts.insert(text); at[text] = drawn; };
        const fs::path source_folder = LOOPBACK_FOLDER;
        Files files{{"plugin.json", ReadFile(source_folder / "plugin.json")}, {"win-x64/HarkenLoopback.dll", ReadFile(LOOPBACK_TEST_PLUGIN)}};
        for (const char* language : {"zh", "en", "ja"}) {
            const auto path = std::string("locale/") + language + ".json";
            files[path] = ReadFile(source_folder / path);
        }
        host->Open(Package(std::string(name) + ".harkenplugin", files));
        for (int turn = 0; turn < 1000 && !host->Pending(); ++turn) {
            Frame();
            Sleep(1);
        }
        host->Answer(true);
        Frame(2);
        CHECK(Running());
    }

    bool Running() { return host->Find(kId) && host->Find(kId)->Running(); }

    void Frame(int count = 1) {
        for (; count > 0; --count) {
            BeginFrame();
            texts.clear();
            ImGui::SetNextWindowPos({0, 0});
            ImGui::SetNextWindowSize({800, 600});
            ImGui::Begin("Panel", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBringToFrontOnFocus);
            if (auto* plugin = host->Find(kId)) host->Draw(*plugin, area, 1);
            ImGui::End();
            if (drop) host->Dropped(kId, std::exchange(drop, 0), dropId);
            host->Frame();
            EndFrame();
        }
    }
    template <class Condition>
    bool Wait(Condition&& condition) {
        for (int turn = 0; turn < 2000; ++turn) {
            if (condition()) return true;
            Frame();
            Sleep(1);
        }
        return false;
    }

    static float X(double fraction) { return static_cast<float>(kArea.x + kArea.w * fraction); }
    void Move(float x, float y = kMiddle) {
        ImGui::GetIO().AddMousePosEvent(x, y);
        Frame(2);
    }
    void Press(int button, bool down) {
        ImGui::GetIO().AddMouseButtonEvent(button, down);
        Frame();
    }
    void Click(float x, float y, int button = 0) {
        Move(x, y);
        Press(button, true);
        Press(button, false);
    }
    void Select(double from, double to) {
        harken.Forget();
        Move(X(from));
        Press(0, true);
        Move(X(to));
        Press(0, false);
    }
    // The buttons at the top right: 0 record, 1 export everything, 2 settings.
    void PressButton(int index) {
        const float side = ImGui::GetFrameHeight();
        Click(kArea.x + kArea.w - side * (2.5f - index) - 8 * (2 - index), kArea.y + side / 2);
    }
    void PressRecord() { PressButton(0); }
    void Drag(float x, float y, int button = 0) {
        Move(x, y);
        Press(button, true);
        Move(x + 10, y);
    }
    void RecordTenSeconds() {
        PressRecord();
        CHECK(harken.Logged("Recording, "));
        PressRecord();
        CHECK(Wait([&] { return harken.Logged("Recorded 480000 frames at 48000 Hz"); }));
    }
    // An entry of the topmost menu.
    void Choose(int row) {
        Frame(2);
        const auto& open = ImGui::GetCurrentContext()->OpenPopupStack;
        const auto* menu = open.empty() ? nullptr : open.back().Window;
        CHECK(menu);
        if (!menu) return;
        const float line = ImGui::GetTextLineHeight() + ImGui::GetStyle().ItemSpacing.y;
        Click(menu->Pos.x + 24, menu->Pos.y + ImGui::GetStyle().WindowPadding.y + line * (row + 0.4f));
    }
};

void DraggingOut() {
    App app("dragging", "0");
    auto& harken = app.harken;
    const auto exports = app.folder / "exports/Harken Loopback";
    app.RecordTenSeconds();
    app.Select(0.25, 0.75);
    CHECK(harken.Logged("Selected 240000 frames from 120000"));
    CHECK(app.Wait([&] { return FilesIn(exports).size() == 1; })); // ready before anybody drags

    // Nobody wants the file: it stays, and can be dragged again from any height.
    harken.taken = false;
    for (const float height : {0.03f, 0.5f, 0.97f}) {
        harken.dragged.clear();
        app.Drag(app.X(0.5), kArea.y + kArea.h * height);
        CHECK(app.Wait([&] { return !harken.dragged.empty(); }));
        app.Press(0, false);
        CHECK(harken.dragTargets == (HK_DROP_LIBRARY | HK_DROP_PLAYLIST) && harken.dragged.size() == 1);
        CHECK(Holds(fs::u8path(harken.dragged.at(0)), 120000, 240000) && FilesIn(exports).size() == 1);
    }
    CHECK(harken.card.title == "Harken Loopback" && harken.card.peaks.size() > 50 && harken.card.source.x == app.X(0.25) && harken.card.source.w == 200);

    // Another program takes it: from now on the file is theirs. The next one goes with its selection.
    harken.taken = true;
    app.Drag(app.X(0.5), kMiddle);
    app.Press(0, false);
    const auto kept = harken.dragged.at(0);
    app.Select(0.1, 0.3);
    CHECK(app.Wait([&] { return FilesIn(exports).size() == 2; }));
    app.Select(0.9, 0.9); // a click only clears the selection
    app.Frame(3);
    CHECK(!harken.Logged("Selected") && FilesIn(exports).size() == 1 && fs::exists(fs::u8path(kept)));

    // The wheel zooms around the pointer, Shift and the wheel move along.
    using namespace harken::loopback;
    auto view = ZoomLoopbackRange({0, 480000}, 480000, 12000, 0.5, 3);
    app.Move(app.X(0.5));
    ImGui::GetIO().AddMouseWheelEvent(0, 3);
    app.Frame(2);
    app.Select(0, 1);
    CHECK(harken.Logged("Selected " + std::to_string(view.Size()) + " frames from " + std::to_string(view.begin)));
    app.Select(0.9, 0.9);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, true);
    app.Frame();
    ImGui::GetIO().AddMouseWheelEvent(0, 1);
    app.Frame(2);
    ImGui::GetIO().AddKeyEvent(ImGuiMod_Shift, false);
    app.Frame();
    app.Select(0, 0.5);
    CHECK(harken.Logged(" frames from " + std::to_string(static_cast<Frame>(view.begin - view.Size() * 0.25))));
}

void IntoTheLibrary() {
    App app("library", "0");
    auto& harken = app.harken;
    harken.playlists = {"Doors", "Rain"};
    app.RecordTenSeconds();
    app.Select(0.5, 1);
    harken.taken = false;
    app.Drag(app.X(0.75), kMiddle);
    CHECK(app.Wait([&] { return !harken.dragged.empty(); }));
    app.drop = HK_DROP_PLAYLIST;
    app.dropId = 7;
    app.Press(0, false);
    CHECK(app.Wait([&] { return !harken.added.empty(); }));
    CHECK(harken.playlist == 7 && harken.added.size() == 1);
    CHECK(fs::u8path(harken.added.at(0)).parent_path() == app.folder / "sounds/Harken Loopback" && Holds(fs::u8path(harken.added.at(0)), 240000, 240000));

    // The menu: into a playlist, and again when the library would not take it.
    harken.added.clear();
    harken.accepts = false;
    app.Click(app.X(0.2), kMiddle, 1);
    app.Choose(3);
    app.Frame(30);
    app.Choose(1);
    CHECK(app.Wait([&] { return app.texts.count("WAV saved, but not added to the library. Right-click to try again.") > 0; }));
    CHECK(harken.playlist == 2 && harken.added.size() == 1);
    const auto saved = harken.added;
    harken.added.clear();
    harken.accepts = true;
    app.Click(app.X(0.2), kMiddle, 1);
    app.Choose(4);
    app.Frame(2);
    CHECK(harken.added == saved && harken.playlist == 2 && app.texts.empty());

    // Without a library there is nothing to add to; saving and listening still work.
    harken.library.clear();
    harken.added.clear();
    app.Click(app.X(0.2), kMiddle, 1);
    app.Choose(2);
    app.Frame(20);
    CHECK(harken.added.empty());
}

void Listening() {
    App app("listening", "60");
    auto& harken = app.harken;
    app.RecordTenSeconds();
    app.Select(0.25, 0.75);

    // With the right button onto the main waveform: loaded, not played.
    app.Drag(app.X(0.5), kMiddle, 1);
    CHECK(harken.carried && harken.card.source.w == 200 && harken.dragTargets == (HK_DROP_PLAYER | HK_DROP_LIBRARY | HK_DROP_PLAYLIST));
    app.drop = HK_DROP_PLAYER;
    app.Press(1, false);
    CHECK(app.Wait([&] { return !harken.loaded.empty(); }));
    const auto first = fs::u8path(harken.loaded);
    CHECK(!harken.playing && first.parent_path() == app.data && Holds(first, 120000, 240000));

    // Without moving it is a click: the menu, whose second entry plays. The first file is not needed any more.
    app.Click(app.X(0.5), kMiddle, 1);
    app.Choose(1);
    CHECK(app.Wait([&] { return harken.playing; }));
    app.Frame(3);
    CHECK(fs::u8path(harken.loaded) != first && fs::exists(fs::u8path(harken.loaded)) && !fs::exists(first));

    // Beside the selection there is only the menu; without one it is everything that was recorded.
    harken.carried = false;
    app.Drag(app.X(0.9), kMiddle, 1);
    app.Press(1, false);
    CHECK(!harken.carried);
    app.Click(app.X(0.1), kMiddle); // closes the menu
    app.Select(0.1, 0.1);
    app.Drag(app.X(0.9), kMiddle, 1);
    CHECK(harken.carried && harken.card.source.x == kArea.x && harken.card.source.w == kArea.w && harken.card.peaks.size() == 1000);
    harken.loaded.clear();
    app.drop = HK_DROP_PLAYER;
    app.Press(1, false);
    CHECK(app.Wait([&] { return !harken.loaded.empty(); }) && Holds(fs::u8path(harken.loaded), 0, 480000));

    // The right button also reaches the library, with the selection or with everything.
    for (const auto& [from, to, first, count] : {std::tuple{0.25, 0.75, 120000, 240000}, {0.1, 0.1, 0, 480000}}) {
        app.Select(from, to);
        harken.added.clear();
        app.Drag(app.X(0.5), kMiddle, 1);
        app.drop = HK_DROP_PLAYLIST;
        app.dropId = 3;
        app.Press(1, false);
        CHECK(app.Wait([&] { return !harken.added.empty(); }) && harken.playlist == 3 && Holds(fs::u8path(harken.added.at(0)), first, count));
    }

    // Escape puts a card back.
    harken.loaded.clear();
    app.Drag(app.X(0.5), kMiddle, 1);
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, true);
    app.Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape, false);
    app.drop = HK_DROP_PLAYER;
    app.Press(1, false);
    for (int turn = 0; turn < 50; ++turn) {
        app.Frame();
        Sleep(2);
    }
    CHECK(harken.loaded.empty());
}

void Looping() {
    App app("looping", "60");
    auto& harken = app.harken;
    app.PressRecord();
    app.Select(0.05, 0.1); // sixty seconds wide, ten of them recorded so far, and it goes on
    CHECK(harken.Logged("Selected 144000 frames from 144000"));
    app.Select(0.5, 0.6);
    CHECK(!harken.Logged("Selected"));
    app.host->SetEnabled(*app.host->Find(kId), false);
    CHECK(app.Wait([&] { return !app.Running(); }) && harken.asked == 0);

    // Any length from five seconds on. Ten seconds have gone round twice, so the last five are left.
    App brief("brief", "5");
    brief.PressRecord();
    brief.PressRecord();
    CHECK(brief.Wait([&] { return brief.harken.Logged("Recorded 240000 frames"); }));
    brief.Select(0, 1);
    CHECK(brief.harken.Logged("Selected 240000 frames from 240000"));

    // After 70 seconds the head is at the first sixth again: new to its left, the oldest to its right.
    App later("later", "60", "long");
    later.PressRecord();
    later.Select(0.05, 0.1);
    CHECK(later.harken.Logged("Selected 144000 frames from 3024000"));
    later.Select(0.5, 0.6);
    CHECK(later.harken.Logged("Selected 288000 frames from 1440000"));
    later.Select(0.1, 0.3); // never across the head
    CHECK(later.harken.Logged("Selected 192000 frames from 3168000"));
}

void Everything() {
    App app("everything", "0", "flowing");
    auto& harken = app.harken;
    app.PressButton(1); // nothing to export yet
    app.PressButton(2);
    CHECK(harken.Logged("settings of harken.loopback"));
    app.PressRecord();

    // The timeline grows all the time, but not while selecting: to hold still is to select nothing.
    app.Select(0.25, 0.5);
    CHECK(harken.Logged("Selected"));
    harken.Forget();
    app.Move(app.X(0.75));
    app.Press(0, true);
    Sleep(50);
    app.Frame(3);
    app.Press(0, false);
    CHECK(!harken.Logged("Selected"));
    app.Select(0.25, 0.5);
    CHECK(harken.Logged("Selected"));

    // The button takes everything up to now, whatever is selected, and recording goes on.
    const auto file = app.folder / "everything.wav";
    harken.savePath = file.u8string();
    app.PressButton(1);
    CHECK(app.Wait([&] { return fs::exists(file); }) && !harken.Logged("Recorded"));
    const auto samples = ReadWave(file);
    CHECK(samples.size() > 480000 && std::abs(samples[240000] - 8388607 / 4) <= 1 && samples.back() == 0);
    app.PressRecord();
    CHECK(app.Wait([&] { return harken.Logged("Recorded"); }));
    app.host->SetEnabled(*app.host->Find(kId), false);
    app.Frame(3);
    CHECK(harken.asked > 0 && app.Running()); // what came afterwards is not saved
    harken.answer = 2;
    CHECK(app.Wait([&] { return !app.Running(); }));
}

void Unsaved() {
    App app("unsaved", "0");
    auto& harken = app.harken;
    const auto old = app.data / "before.pcm", recent = app.data / "recent.pcm";
    Write(old, "x");
    Write(recent, "x");
    fs::last_write_time(old, fs::file_time_type::clock::now() - std::chrono::hours(48));
    app.RecordTenSeconds();
    CHECK(!fs::exists(old) && fs::exists(recent)); // what a crash left behind goes after a day
    fs::remove(recent);

    app.host->SetEnabled(*app.host->Find(kId), false);
    app.Frame(3);
    CHECK(harken.asked == 3 && harken.buttons == std::vector<std::string>{"Cancel", "Discard recording", "Export WAV\xE2\x80\xA6"});
    harken.answer = 1;
    app.Frame(3);
    CHECK(app.Running() && !app.host->Find(kId)->Stopping());

    // Recording again asks as well, and begins once that is settled.
    harken.answer = 0;
    harken.Forget();
    app.PressRecord();
    app.Frame(3);
    CHECK(harken.asked > 4 && !harken.Logged("Recording, "));
    harken.savePath = (app.folder / "saved.wav").u8string();
    harken.answer = 3;
    app.Frame();
    harken.answer = 0;
    CHECK(app.Wait([&] { return harken.Logged("Recording, "); }) && Holds(app.folder / "saved.wav", 0, 480000));

    // Closing the panel ends the recording but keeps it.
    harken.Forget();
    app.host->PanelClosed(*app.host->Find(kId));
    CHECK(app.Wait([&] { return harken.Logged("Recorded 480000 frames") && FilesIn(app.data).size() == 1; }));
    harken.answer = 2;
    app.host->SetEnabled(*app.host->Find(kId), false);
    CHECK(app.Wait([&] { return !app.Running(); }) && FilesIn(app.data).empty());

    // Exported while it was still recording: what came after that is not saved yet.
    App growing("growing", "0", "growing");
    growing.harken.savePath = (growing.folder / "so far.wav").u8string();
    growing.PressRecord();
    growing.Click(growing.X(0.5), kMiddle, 1);
    growing.Choose(0);
    CHECK(growing.Wait([&] { return fs::exists(growing.folder / "so far.wav"); }) && Holds(growing.folder / "so far.wav", 0, 480000));
    growing.PressRecord();
    CHECK(growing.Wait([&] { return growing.harken.Logged("Recorded 528000 frames"); }));
    growing.host->SetEnabled(*growing.host->Find(kId), false);
    growing.Frame(3);
    CHECK(growing.harken.asked > 0 && growing.Running());
    growing.harken.savePath = (growing.folder / "all.wav").u8string();
    growing.harken.answer = 3;
    growing.Frame();
    growing.harken.answer = 0;
    CHECK(growing.Wait([&] { return !growing.Running(); }) && ReadWave(growing.folder / "all.wav").size() == 528000);
}

void Trouble() {
    {
        App app("trouble", "60", "gone");
        auto& plugin = *app.host->Find(kId);
        const auto& settings = plugin.manifest.settings;
        const auto source = std::find_if(settings.begin(), settings.end(), [](const SettingField& field) { return field.key == "source"; });
        const auto options = app.host->Options(plugin, *source);
        CHECK(options.size() == 4 && options[0].first.empty() && options[2].second == "Second" && options[3].first == "gone" && options[3].second == "Output device unavailable");
        app.PressRecord();
        app.Frame(2);
        constexpr char notice[] = "Recording source unavailable. Choose another one in Settings.";
        CHECK(app.texts.count(notice));
        // Harken's 12 px around the area is the whole margin: the notice starts where the area does.
        CHECK(app.at[notice].x == kArea.x && app.at[notice].y == kArea.y && app.at[notice].w <= kArea.w);
    }
    App app("unplugged", "0", "unplugged");
    app.PressRecord();
    CHECK(app.Wait([&] { return app.texts.count("Output device disconnected. The recording so far is kept; reconnect to record again.") > 0; }));
    app.Select(0.25, 0.75);
    CHECK(app.harken.Logged("Selected 240000 frames from 120000"));

    // Too low for the notice with the buttons over the timeline: the notice ends in an ellipsis, and
    // the buttons stand beside the timeline below it. Nothing is drawn outside the panel.
    app.area = {100, 100, 200, 55};
    app.Frame(3);
    std::string cut;
    for (const auto& text : app.texts)
        if (text.size() > 3 && text.compare(text.size() - 3, 3, "\xE2\x80\xA6") == 0) cut = text;
    CHECK(cut.rfind("Output device", 0) == 0);
    const float side = ImGui::GetFrameHeight(), buttons = 3 * side + 2 * 8;
    const HkRect notice = app.at[cut];
    app.Click(105, app.area.y + app.area.h - 3); // left of the selection: clears it
    app.harken.carried = false;
    app.Drag(105, app.area.y + app.area.h - 3, 1);
    const auto timeline = app.harken.card.source;
    CHECK(app.harken.carried && timeline.x == app.area.x && timeline.w == app.area.w - buttons - 8);
    CHECK(timeline.y >= notice.y + notice.h && timeline.h >= side - 0.5f && timeline.y + timeline.h <= app.area.y + app.area.h + 0.5f);
    app.Press(1, false);
    app.Click(app.area.x + app.area.w - side * 2.5f - 16, timeline.y + side / 2); // record
    CHECK(app.Wait([&] { return app.harken.asked > 0; }));           // what is there is not saved yet
}

}

int main() {
    CreateInterface();
    return RunTests("loopback", {DraggingOut, IntoTheLibrary, Listening, Looping, Everything, Unsaved, Trouble});
}
