// Real libraries in a real (windowless) interface: starting, drawing, failing in every way we
// could think of, updating, removing, and closing Harken with something unsaved.
#include "fake_harken.h"

#include "platform/plugin_module.h"

#include <windows.h>

namespace {

std::string Library() {
    static const std::string bytes = [] {
        std::ifstream file(fs::path(PLUGIN_PROBE_PATH), std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    }();
    return bytes;
}

std::string Probe(const std::string& id, const std::string& version, const std::string& extra = {}, const std::string& api = "1.0") {
    auto manifest = ManifestText(id, version,
        R"(,"uses":["player","export"],"panel":{"dock":"bottom"},"settings":[
            {"key":"mode","type":"info","label":"Mode","default":"ok"},
            {"key":"source","type":"dynamic","label":"Source","default":""},
            {"key":"shelf","type":"folder","label":"Shelf","default":"library"},
            {"key":"folder","type":"folder","label":"Folder"},
            {"key":"seconds","type":"number","label":"Seconds","default":"60","min":5,"max":600,"options":[{"value":"0","label":"No limit"}]},
            {"key":"length","type":"choice","label":"Length","default":"60","options":[{"value":"60","label":"60"},{"value":"120","label":"120"}]}])" + extra);
    manifest.replace(manifest.find(R"("api":"1.0")"), 11, R"("api":")" + api + '"');
    return Package(id + version + ".harkenplugin", {{"plugin.json", manifest}, {"plugin.dll", Library()},
        {"locale/en.json", R"({"hello":"Hello"})"}, {"locale/zh.json", R"({"hello":"你好"})"}});
}

void Frame(Host& host, int count = 1) {
    while (count-- > 0) {
        BeginFrame();
        host.Frame();
        ImGui::SetNextWindowSize({400, 300});
        ImGui::Begin("Panel");
        const int clips = ImGui::GetWindowDrawList()->_ClipRectStack.Size;
        for (const auto& plugin : host.Plugins())
            if (auto* running = host.Find(plugin.id)) host.Draw(*running, {100, 100, 200, 100}, 1);
        CHECK(ImGui::GetWindowDrawList()->_ClipRectStack.Size == clips);
        ImGui::TextUnformatted("after"); // whatever the plugin did, Harken's own drawing goes on
        ImGui::End();
        CHECK(ImGui::GetCurrentContext()->CurrentWindowStack.Size == 1 && ImGui::GetCurrentContext()->ColorStack.Size == 0);
        EndFrame();
    }
}

struct Session {
    FakeHarken harken;
    fs::path folder;
    std::unique_ptr<Host> host;

    explicit Session(const char* name) : folder(root / name) { Restart(); }
    void Restart() {
        host.reset();
        harken.Forget();
        host = std::make_unique<Host>(harken, Store(folder.u8string(), {}), *ParseVersion("2.0.0"));
        host->Start();
    }
    // Opens a package, waits until it has been looked at and says yes.
    Problem Install(const std::string& package) {
        host->Open(package);
        for (int turn = 0; turn < 500 && !host->Pending(); ++turn) {
            Frame(*host);
            Sleep(2);
        }
        if (!host->Pending()) return Problem::WouldNotStart;
        const auto problem = host->Pending()->staged.checked.problem;
        host->Answer(true);
        Frame(*host);
        return problem;
    }
    void Mode(const char* mode) { harken.values["plugin.test.probe.mode"] = mode; }
    Plugin& Probe() { return *host->Find("test.probe"); }
};

void Living() {
    Session session("living");
    auto& harken = session.harken;
    CHECK(session.host->Plugins().empty() && !fs::exists(session.folder) && harken.values.empty());
    CHECK(session.Install(Probe("test.probe", "1.0.0")) == Problem::None);
    auto& probe = session.Probe();
    CHECK(probe.Running() && probe.problem == Problem::None && probe.enabled);
    CHECK(harken.Logged("create ok") && harken.Logged("library no") && harken.Logged("player yes") && harken.Logged("canvas/9 no"));
    CHECK(harken.Logged("test.probe: Hello") && !fs::exists(session.folder / "crashed.txt"));
    CHECK(!harken.Logged("panel closed"));
    session.host->PanelClosed(probe);
    CHECK(harken.Logged("panel closed"));
    harken.click = true;
    Frame(*session.host, 3);
    harken.click = false;
    CHECK(harken.Logged("clicked"));

    // Settings: defaults, a change made in Settings, one made by an update that drops a choice.
    CHECK(session.host->Value(probe, "length") == "60" && session.host->Value(probe, "folder") == "C:/Exports/Test");
    CHECK(harken.Logged("export C:/Exports/Test") && session.host->Value(probe, "shelf") == "C:\\Sounds\\Test");
    harken.Forget();
    harken.library = "D:/More/harken.db"; // another library was opened
    Frame(*session.host);
    CHECK(harken.Logged("setting shelf=D:\\More\\Test"));
    harken.library.clear();
    CHECK(session.host->Value(probe, "shelf") == "C:/Exports/Test");
    session.host->SetValue(probe, "folder", "E:/Mine");
    CHECK(session.host->Value(probe, "folder") == "E:/Mine");
    session.host->SetValue(probe, "folder", ""); // emptied in Settings
    CHECK(session.host->Value(probe, "folder") == "C:/Exports/Test");
    harken.values["plugin.test.probe.length"] = "120";
    Frame(*session.host);
    CHECK(harken.Logged("setting length=120"));
    harken.values["plugin.test.probe.length"] = "90";
    CHECK(session.host->Value(probe, "length") == "60");
    for (const auto& [kept, used] : {std::pair{"", "60"}, {"x", "60"}, {"0", "0"}, {"7", "7"}, {"1", "5"}, {"90000", "600"}}) {
        harken.values["plugin.test.probe.seconds"] = kept;
        CHECK(session.host->Value(probe, "seconds") == used);
    }
    session.host->SetValue(probe, "note", "two\nlines");
    CHECK(!harken.values.count("plugin.test.probe.note"));
    const auto options = session.host->Options(probe, probe.manifest.settings[1]);
    CHECK(options.size() == 2 && options[1].first == "two" && options[1].second == "Two");
    CHECK(session.host->Info(probe, probe.manifest.settings[0]) == "ok");
    harken.language = "zh";
    Frame(*session.host);
    CHECK(probe.texts.find("hello")->second == "你好" && !harken.Logged("has no"));
    harken.language = "ja"; // the package has no Japanese
    Frame(*session.host, 3);
    CHECK(std::count_if(harken.log.begin(), harken.log.end(), [](const auto& line) { return line.find("ja.json has no \"hello\"") != line.npos; }) == 1);

    // Calling Harken from a plugin's own thread is refused, not a crash.
    session.Mode("thread-call");
    Frame(*session.host, 2);
    CHECK(harken.Logged("no colour") && harken.Logged("from its own thread") && probe.Running());

    // Off and on again, and still off after a restart.
    session.host->SetEnabled(probe, false);
    Frame(*session.host);
    CHECK(!probe.Running() && !probe.enabled && harken.Logged("stop 0") && harken.Logged("destroy"));
    session.Restart();
    CHECK(!session.Probe().Running() && !session.Probe().enabled && session.Probe().manifest.name.en == "Test");
    session.host->SetEnabled(session.Probe(), true);
    CHECK(session.Probe().Running());
    session.Restart();
    CHECK(session.Probe().Running());
}

void Failing() {
    for (const char* mode : {"create-crash", "draw-crash", "draw-throw", "draw-overflow", "tick-crash", "stop-crash", "destroy-crash"}) {
        Session session(mode);
        CHECK(session.Install(Probe("test.good", "1.0.0")) == Problem::None);
        CHECK(session.Install(Probe("test.probe", "1.0.0")) == Problem::None);
        session.Mode(mode);
        Frame(*session.host);
        if (session.Probe().Running()) { // the failing part only runs when stopping or starting
            session.host->SetEnabled(session.Probe(), false);
            Frame(*session.host);
            if (std::string(mode) == "create-crash") session.host->SetEnabled(session.Probe(), true);
        }
        CHECK(!session.Probe().Running() && session.Probe().problem == Problem::Crashed);
        CHECK(session.host->Find("test.good")->Running());
        Frame(*session.host, 2);

        // The next start leaves it out until the user asks for it.
        session.Restart();
        CHECK(!session.Probe().Running() && session.Probe().problem == Problem::Crashed && session.host->Find("test.good")->Running());
        session.Mode("ok");
        session.host->SetEnabled(session.Probe(), true);
        CHECK(session.Probe().Running() && session.Probe().problem == Problem::None);
    }

    Session session("refusing");
    session.Mode("create-nothing");
    CHECK(session.Install(Probe("test.probe", "1.0.0")) == Problem::None);
    CHECK(session.Probe().problem == Problem::WouldNotStart);

    // Taken down for good: the note from before the call is still there on the next start.
    session.Mode("ok");
    session.host->SetEnabled(session.Probe(), true);
    Write(session.folder / "crashed.txt", session.Probe().folder + "/plugin.dll");
    session.Restart();
    CHECK(session.Probe().problem == Problem::Crashed && !fs::exists(session.folder / "crashed.txt"));
    // An update starts with a clean slate.
    CHECK(session.Install(Probe("test.probe", "1.0.1")) == Problem::None && session.Probe().Running());

    // Damaged on disk after it was installed.
    const auto library = session.folder / session.Probe().folder / "locale/en.json";
    session.host.reset();
    Write(library, R"({"hello":"Jello"})");
    session.Restart();
    CHECK(!session.Probe().Running() && session.Probe().problem == Problem::Broken);
    CHECK(session.Install(Probe("test.probe", "1.0.1")) == Problem::None && session.Probe().Running());

    // Damaged while Harken is open, after its library was loaded: switching it on again finds out,
    // and installing the same package again repairs it without a restart.
    session.host->SetEnabled(session.Probe(), false);
    Frame(*session.host);
    Write(session.folder / session.Probe().folder / "locale/en.json", R"({"hello":"Jello"})");
    session.host->SetEnabled(session.Probe(), true);
    CHECK(!session.Probe().Running() && session.Probe().problem == Problem::Broken);
    CHECK(session.Install(Probe("test.probe", "1.0.1")) == Problem::None);
    CHECK(session.Probe().Running() && session.Probe().problem == Problem::None);
}

void Compatibility() {
    Session session("compatibility");
    CHECK(session.Install(Probe("test.old", "1.0.0", {}, "0.9")) == Problem::TooOld);
    CHECK(session.Install(Probe("test.new", "1.0.0", {}, "1.99")) == Problem::NeedsHarken);
    CHECK(session.Install((root / "nothing.harkenplugin").u8string()) == Problem::Broken);
    CHECK(session.host->Plugins().empty() && fs::is_empty(session.folder / ".staging"));
}

void Updating() {
    Session session("updating");
    auto& harken = session.harken;
    session.Install(Probe("test.probe", "1.0.0"));
    session.host->SetValue(session.Probe(), "length", "120");
    harken.Forget();
    CHECK(session.Install(Probe("test.probe", "1.1.0")) == Problem::None);
    CHECK(session.Probe().Running() && session.Probe().manifest.version.Text() == "1.1.0" && harken.Logged("stop 1"));
    CHECK(session.host->Value(session.Probe(), "length") == "120" && session.host->Plugins().size() == 1);

    // The user would rather keep recording.
    session.Mode("ask");
    Frame(*session.host);
    harken.answer = 0;
    session.host->stopSeconds = 0.05; // being asked is not the same as hanging
    CHECK(session.Install(Probe("test.probe", "1.2.0")) == Problem::None);
    for (int turn = 0; turn < 20; ++turn) {
        Frame(*session.host);
        Sleep(10);
    }
    CHECK(session.Probe().Running() && session.Probe().Stopping() && harken.asked > 10);
    harken.answer = 1;
    Frame(*session.host);
    CHECK(session.Probe().Running() && !session.Probe().Stopping() && session.Probe().manifest.version.Text() == "1.1.0");
    CHECK(fs::is_empty(session.folder / ".staging"));
    CHECK(session.Install(Probe("test.probe", "1.2.0")) == Problem::None && session.Probe().manifest.version.Text() == "1.1.0");
    harken.answer = 2;
    CHECK(session.Install(Probe("test.probe", "1.2.0")) == Problem::None && session.Probe().manifest.version.Text() == "1.2.0");

    // Neither saying no on its own nor dawdling keeps a plugin alive.
    for (const char* mode : {"refuse", "wait"}) {
        session.Mode(mode);
        Frame(*session.host);
        session.host->SetEnabled(session.Probe(), false);
        for (int turn = 0; turn < 20 && session.Probe().Running(); ++turn) {
            Frame(*session.host);
            Sleep(10);
        }
        CHECK(!session.Probe().Running() && !session.Probe().enabled && harken.Logged("did not stop"));
        session.Mode("ok");
        session.host->SetEnabled(session.Probe(), true);
    }

    session.host->Remove(session.Probe());
    Frame(*session.host);
    CHECK(session.host->Plugins().empty() && harken.values["plugin.test.probe.length"] == "120");
    session.Restart();
    CHECK(session.host->Plugins().empty());
    CHECK(session.Install(Probe("test.probe", "1.0.0")) == Problem::None && session.Probe().Running());
    CHECK(session.host->Value(session.Probe(), "length") == "120");
}

void Closing() {
    Session session("closing");
    auto& harken = session.harken;
    CHECK(!session.host->HoldExit() && harken.exits == 0);
    session.Install(Probe("test.probe", "1.0.0"));
    session.Install(Probe("test.other", "1.0.0"));
    session.Mode("ask");
    Frame(*session.host);
    harken.Forget();
    CHECK(session.host->HoldExit() && harken.asked == 0); // no window to ask in yet
    Frame(*session.host, 3);
    CHECK(harken.exits == 0 && harken.asked == 3);
    harken.answer = 1; // stay
    Frame(*session.host, 3);
    CHECK(harken.exits == 0 && session.Probe().Running() && session.host->Find("test.other")->Running() && !harken.Logged("destroy"));
    // Staying counts, even when another plugin is done in the same moment.
    const auto other = [&](const char* mode) { harken.values["plugin.test.other.mode"] = mode; };
    other("wait");
    harken.answer = 0;
    Frame(*session.host);
    CHECK(session.host->HoldExit());
    Frame(*session.host, 2);
    other("ok");
    harken.answer = 1;
    harken.asked = 0;
    Frame(*session.host, 5);
    CHECK(harken.asked == 1 && harken.exits == 0 && session.Probe().Running() && session.host->Find("test.other")->Running());
    CHECK(session.host->HoldExit());
    harken.answer = 2;
    Frame(*session.host);
    CHECK(harken.exits == 1 && !session.Probe().Running() && !session.host->Find("test.other")->Running());
    CHECK(!session.host->HoldExit());
    session.Restart();
    CHECK(session.Probe().Running());
    session.Mode("ok");
    Frame(*session.host);
    CHECK(!session.host->HoldExit() && !session.Probe().Running());
}

LONG WINAPI CrashHandler(EXCEPTION_POINTERS* info) {
    Platform::PluginModule::NoteCrash(info->ExceptionRecord->ExceptionAddress);
    ExitProcess(77);
}

// Runs in a process of its own: a crash on the plugin's own thread ends Harken.
int CrashOnThread(const char* folder) {
    SetUnhandledExceptionFilter(CrashHandler);
    FakeHarken harken;
    harken.values["plugin.test.probe.mode"] = "thread-crash";
    Host host(harken, Store(folder, {}), *ParseVersion("2.0.0"));
    host.Start();
    ImGui::NewFrame();
    host.Frame();
    return 1;
}

void CrashingElsewhere() {
    const auto folder = fs::temp_directory_path() / ("harken-plugin-thread-" + std::to_string(GetCurrentProcessId()));
    const Store store(folder.u8string(), {});
    const auto installed = store.Commit(store.Stage(Probe("test.probe", "1.0.0")));
    CHECK(!installed.empty());
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    auto command = L"\"" + std::wstring(self) + L"\" --crash \"" + folder.wstring() + L"\"";
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    CHECK(CreateProcessW(self, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process));
    WaitForSingleObject(process.hProcess, 30000);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    CHECK(code == 77);
    FakeHarken harken;
    {
        Host host(harken, store, *ParseVersion("2.0.0"));
        host.Start();
        CHECK(host.Find("test.probe") && host.Find("test.probe")->problem == Problem::Crashed && harken.values["plugins.crashed"] == installed);
    }
    std::error_code error;
    fs::remove_all(folder, error);
}

}

int main(int count, char** arguments) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    CreateInterface();
    if (count == 3 && !strcmp(arguments[1], "--crash")) return CrashOnThread(arguments[2]);
    return RunTests("host", {Living, Failing, Compatibility, Updating, Closing, CrashingElsewhere});
}
