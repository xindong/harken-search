// Plugin packages: what is accepted, what is refused, and what the install folder looks like
// after installing, updating and removing.
#include "package_fixture.h"

static Files Small(const std::string& id, const std::string& version, const std::string& library = "library") {
    return {{"plugin.json", ManifestText(id, version)}, {"plugin.dll", library}, {"locale/zh.json", "{}"}};
}

static void Manifests() {
    const auto parse = [](const std::string& text) { return ParseManifest(text, "win-x64"); };
    const auto good = parse(ManifestText("cindy.loopback", "1.2.3",
        R"(,"uses":["export"],"panel":{"dock":"right","minWidth":5,"width":99999},"settings":[
            {"key":"mode","type":"choice","label":"模式","default":"a","options":[{"value":"a","label":"A"},{"value":"b","label":"B"}]}])"));
    CHECK(good && good->id == "cindy.loopback" && good->version.Text() == "1.2.3" && good->library == "plugin.dll");
    CHECK(good && good->name.In("zh") == "测试" && good->name.In("ja") == "Test" && good->Uses("export") && !good->Uses("player"));
    CHECK(good && good->panel && good->panel->side == PanelSide::Right && good->panel->minWidth == 120 && good->panel->width == 1600);
    CHECK(good && good->settings.size() == 1 && good->settings[0].options.size() == 2);
    const auto seconds = parse(ManifestText("a.b", "1.0.0", R"(,"settings":[{"key":"k","type":"number","label":"L","default":"60","min":5,"max":600,"step":5,"unit":"s",
        "options":[{"value":"0","label":"No limit"}]}])"));
    CHECK(seconds && seconds->settings[0].low == 5 && seconds->settings[0].high == 600 && seconds->settings[0].step == 5 && seconds->settings[0].unit == "s");

    for (const char* id : {"loopback", "Cindy.loopback", "cindy.", ".x", "a.b.c", "cindy.loop_back", "cindy.-x", "../x.y"})
        CHECK(!parse(ManifestText(id, "1.0.0")));
    for (const char* version : {"1.0", "1.0.0.0", "01.0.0", "1.0.x", "", "1..0", "9999999.0.0"})
        CHECK(!parse(ManifestText("a.b", version)));
    for (const char* extra : {R"(,"settings":[{"key":"k","type":"choice","label":"L","default":"missing","options":[]}])",
                              R"(,"settings":[{"key":"k","type":"slider","label":"L"}])",
                              R"(,"settings":[{"key":"k","type":"folder","label":"L","default":"C:/somewhere"}])",
                              R"(,"settings":[{"key":"k","type":"number","label":"L","min":5,"max":60}])",
                              R"(,"settings":[{"key":"k","type":"number","label":"L","default":"4","min":5,"max":60}])",
                              R"(,"settings":[{"key":"k","type":"number","label":"L","default":"9","min":9,"max":9}])",
                              R"(,"settings":[{"key":"k","type":"number","label":"L","default":"9","min":-1}])",
                              R"(,"settings":[{"key":"k","type":"number","label":"L","default":"9","options":[{"value":"8","label":"Eight"}]}])",
                              R"(,"settings":[{"key":"k","type":"info","label":{"zh":"只有中文"}}])",
                              R"(,"settings":[{"key":"k","type":"info","label":"L"},{"key":"k","type":"info","label":"L"}])",
                              R"(,"panel":{"dock":"middle"})", R"(,"uses":["Export"])"})
        CHECK(!parse(ManifestText("a.b", "1.0.0", extra)));
    CHECK(!parse("not json") && !parse("[]") && !parse(R"({"schema":2})"));

    for (const char* name : {"../x", "a/../b", "/x", "a//b", "C:/x", "a\\b", ".hidden", "con", "a/NUL.txt", "com1", "x.", "中文.txt", ""})
        CHECK(!IsPluginFileName(name));
    for (const char* name : {"plugin.dll", "locale/zh.json", "icons/a-b_c.2.png", "console.dll"}) CHECK(IsPluginFileName(name));

    const auto problem = [&](const char* api, const char* harken, const char* platform = "win-x64") {
        auto text = ManifestText("a.b", "1.0.0");
        text.replace(text.find(R"("api":"1.0")"), 11, std::string(R"("api":")") + api + '"');
        text.replace(text.find(R"("minHarken":"1.0.0")"), 19, std::string(R"("minHarken":")") + harken + '"');
        return CheckCompatible(*ParseManifest(text, platform), *ParseVersion("1.4.0"), 1, 2);
    };
    CHECK(problem("1.0", "1.4.0") == Problem::None && problem("1.2", "1.0.0") == Problem::None);
    CHECK(problem("1.3", "1.0.0") == Problem::NeedsHarken && problem("2.0", "1.0.0") == Problem::NeedsHarken);
    CHECK(problem("1.0", "1.4.1") == Problem::NeedsHarken && problem("0.9", "1.0.0") == Problem::TooOld);
    CHECK(problem("1.0", "1.0.0", "mac-arm64") == Problem::OtherSystem);
}

static void Packages() {
    int number = 0;
    const auto check = [&](const std::string& package, const Trust& trust = {}, const std::function<void(const fs::path&)>& change = {}) {
        const auto folder = root / ("unpacked" + std::to_string(++number));
        if (!Unpack(package, folder.u8string())) return Problem::Broken;
        if (change) change(folder);
        return CheckFolder(folder.u8string(), trust).problem;
    };
    const auto good = Package("good.zip", Small("test.good", "1.0.0"));
    CHECK(check(good) == Problem::None);
    CHECK(check(good, {}, [](const fs::path& folder) { Write(folder / "plugin.dll", "Library"); }) == Problem::Broken);
    CHECK(check(good, {}, [](const fs::path& folder) { Write(folder / "plugin.dll", "library and more"); }) == Problem::Broken);
    CHECK(check(good, {}, [](const fs::path& folder) { Write(folder / "extra.dll", "x"); }) == Problem::Broken);
    CHECK(check(good, {}, [](const fs::path& folder) { fs::remove(folder / "locale/zh.json"); }) == Problem::Broken);
    CHECK(check(good, {}, [](const fs::path& folder) { fs::remove(folder / "files.json"); }) == Problem::Broken);

    // Only what files.json lists comes out of the zip.
    auto files = Small("test.extra", "1.0.0");
    files["files.json"] = Listing(files);
    files["../escaped.txt"] = "x";
    files["unlisted.dll"] = "x";
    CHECK(check(Zip("extra.zip", files)) == Problem::None);
    CHECK(!fs::exists(root / "escaped.txt") && !fs::exists(root / ("unpacked" + std::to_string(number)) / "unlisted.dll"));

    // A file that unpacks to more than it says is refused before it fills the disk.
    files = Small("test.bomb", "1.0.0");
    files["files.json"] = Listing(files);
    files["plugin.dll"] = std::string(8 * 1024 * 1024, 'x');
    CHECK(check(Zip("bomb.zip", files)) == Problem::Broken);

    auto noLibrary = Small("test.nolib", "1.0.0");
    noLibrary.erase("plugin.dll");
    CHECK(check(Package("nolib.zip", noLibrary)) == Problem::Broken);
    Write(root / "text.zip", "this is not a zip");
    CHECK(check((root / "text.zip").u8string()) == Problem::Broken && check((root / "missing.zip").u8string()) == Problem::Broken);

    // Signed with a key that exists only for this test.
    const Trust trust{"ea4a6c63e29c520abef5507b132ec5f9954776aebebe7b92421eea691446d22c"};
    const std::string signature =
        "efa66d8b9e023ab020200eade3cf4658880c2ab4d55f2431e1a2827e526870bd6685932eff28823e4b30775867949df8ef9fdc9a890baa9c0402d09d76f44804";
    Files signedFiles{{"plugin.json", R"({"schema":1,"id":"test.signed","version":"1.0.0","name":"Signed","author":"Test","api":"1.0","minHarken":"1.0.0","platforms":{"win-x64":"signed.dll"}})"},
                      {"signed.dll", "library"}};
    signedFiles["files.json"] = R"({"schema":1,"product":"harken-plugin","files":[{"path":"plugin.json","size":150,"sha256":"4837fc5ff4729b16fb17d783e0ce21c9281e592080114f129bfac47bb6c07734"},{"path":"signed.dll","size":7,"sha256":"b718f1354f7247312eca086d9a024afe5fa717ddea5adeddd6f12bcf945b2e8c"}]})";
    CHECK(check(Zip("unsigned.zip", signedFiles), trust) == Problem::NotSigned);
    CHECK(check(Zip("unsigned.zip", signedFiles)) == Problem::None);
    signedFiles["files.json.sig"] = signature + "\n";
    const auto package = Zip("signed.zip", signedFiles);
    CHECK(check(package, trust) == Problem::None);
    CHECK(check(package, trust, [](const fs::path& folder) { Write(folder / "signed.dll", "Library"); }) == Problem::Broken);
    CHECK(check(package, {"8a88e3dd7409f195fd52db2d3cba5d72ca6709bf1d94121bf3748801b40f6f5c"}) == Problem::Broken);
    signedFiles["files.json.sig"] = "0" + signature.substr(1);
    CHECK(check(Zip("badsig.zip", signedFiles), trust) == Problem::Broken);
}

static void Installing() {
    const auto folder = root / "plugins";
    const Store store(folder.u8string(), {});
    const auto folders = [&] {
        std::size_t count = 0;
        for (const auto& entry : fs::directory_iterator(folder / "test.one")) count += entry.is_directory();
        return count;
    };
    const auto install = [&](const Files& files) { return store.Commit(store.Stage(Package("package.zip", files))); };

    store.CleanUp();
    CHECK(store.List().empty() && !fs::exists(folder)); // nothing is created until something is installed

    const auto first = install(Small("test.one", "1.0.0"));
    CHECK(first.rfind("test.one/1.0.0-", 0) == 0 && store.List() == std::vector<std::string>{first});
    CHECK(store.Check(first).problem == Problem::None && fs::is_empty(folder / ".staging"));
    CHECK(install(Small("test.one", "1.0.0")) == first && folders() == 1);

    // A rebuilt plugin with the same version replaces the one before it.
    const auto rebuilt = install(Small("test.one", "1.0.0", "library 2"));
    CHECK(rebuilt != first && store.List() == std::vector<std::string>{rebuilt} && folders() == 2);
    const auto newer = install(Small("test.one", "1.10.0"));
    CHECK(store.List() == std::vector<std::string>{newer});
    store.CleanUp();
    CHECK(folders() == 1 && store.List() == std::vector<std::string>{newer} && !fs::exists(folder / "removed.txt"));

    // Going back to an older version, then installing that very version again.
    const auto older = install(Small("test.one", "1.9.0"));
    CHECK(store.List() == std::vector<std::string>{older});
    CHECK(install(Small("test.one", "1.10.0")) == newer && store.List() == std::vector<std::string>{newer});
    store.CleanUp();
    CHECK(folders() == 1);

    // Killed halfway: both are there and nothing says which one stays.
    fs::create_directories(folder / "test.one" / "1.9.0-00000000");
    CHECK(store.List() == std::vector<std::string>{newer});

    // A damaged copy is replaced by installing the same package again.
    Write(folder / newer / "plugin.dll", "changed");
    CHECK(store.Check(newer).problem == Problem::Broken);
    CHECK(install(Small("test.one", "1.10.0")) == newer && store.Check(newer).problem == Problem::None);

    const auto other = install(Small("test.two", "2.0.0"));
    CHECK(store.List() == (std::vector<std::string>{newer, other}));
    CHECK(store.Remove("test.one") && store.List() == std::vector<std::string>{other});
    Write(folder / "keep.txt", "x");
    Write(folder / "removed.txt", "../plugins\ntest.two/../../x\n\ntest.one/" + newer.substr(9) + "\n");
    store.CleanUp();
    CHECK(!fs::exists(folder / newer) && fs::exists(folder / other) && fs::exists(folder / "keep.txt"));

    // An update that cannot be finished does not come into force with the next start either.
    const auto before = store.List();
    fs::remove(folder / "removed.txt");
    fs::create_directories(folder / "removed.txt");
    const auto unfinished = store.Stage(Package("package.zip", Small("test.two", "9.0.0")));
    CHECK(unfinished.checked.problem == Problem::None && store.Commit(unfinished).empty() && store.List() == before);
    store.Discard(unfinished);
    fs::remove(folder / "removed.txt");
    CHECK(store.List() == before);

    // A folder whose name says something else than its manifest is not that plugin.
    fs::create_directories(folder / "test.three");
    fs::copy(folder / other, folder / "test.three" / other.substr(9), fs::copy_options::recursive);
    CHECK(store.Check("test.three/" + other.substr(9)).problem == Problem::Broken);

    const auto refused = store.Stage((root / "text.zip").u8string());
    CHECK(refused.checked.problem == Problem::Broken && store.Commit(refused).empty());
    store.Discard(refused);
    CHECK(fs::is_empty(folder / ".staging"));
}

int main() { return RunTests("store", {Manifests, Packages, Installing}); }
