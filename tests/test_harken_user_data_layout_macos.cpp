#include "platform/harken_user_data_layout.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {

namespace fs = std::filesystem;

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << message << '\n';
    return condition;
}

struct TemporaryDirectory {
    fs::path path;

    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }
};

bool CheckLayoutInitialization(const fs::path& home) {
    fs::create_directory(home);
    if (!Check(::setenv("HOME", home.c_str(), 1) == 0,
               "failed to set the isolated HOME")) {
        return false;
    }

    const fs::path settings = fs::canonical(home) / "Library" / "Application Support" / "ArisAudio";
    const fs::path database = settings / "Database";
    const fs::path cache = database / "Cache";
    if (!Check(!fs::exists(settings), "the isolated layout must start empty")) return false;

    const auto layout = Platform::HarkenUserData::EnsureLayout();
    if (!Check(Platform::HarkenUserData::WideToUtf8Path(layout.activeSettingsDir) ==
                   settings.string(),
               "EnsureLayout must preserve the settings path") ||
        !Check(Platform::HarkenUserData::WideToUtf8Path(layout.activeDatabaseDir) ==
                   database.string(),
               "EnsureLayout must preserve the database path") ||
        !Check(fs::is_directory(settings), "EnsureLayout must create the settings directory") ||
        !Check(fs::is_directory(database), "EnsureLayout must create the database directory") ||
        !Check(fs::is_directory(cache), "EnsureLayout must create the cache directory")) {
        return false;
    }

    for (const auto& directory : {settings, database, cache}) {
        std::ofstream marker(directory / "layout-test");
        marker << "initialized\n";
        marker.close();
        if (!Check(marker.good(), "the data directory must be writable")) return false;
    }

    Platform::HarkenUserData::ResetLayoutCacheForTests();
    const auto repeated = Platform::HarkenUserData::EnsureLayout();
    if (!Check(repeated.activeSettingsDir == layout.activeSettingsDir &&
                   repeated.activeDatabaseDir == layout.activeDatabaseDir,
               "initializing again must preserve the paths")) {
        return false;
    }
    for (const auto& directory : {settings, database, cache}) {
        std::ifstream marker(directory / "layout-test");
        std::string contents;
        std::getline(marker, contents);
        if (!Check(contents == "initialized", "initializing again must preserve existing files")) {
            return false;
        }
    }
    std::cout << "Settings, database and cache are writable; reinitialization preserves all three.\n";
    return true;
}

}

int main() {
    const char* home = std::getenv("HOME");
    if (!Check(home && home[0] != '\0', "HOME must be set for the macOS layout test")) {
        return 1;
    }

    const auto roots = Platform::HarkenUserData::ResolveRoots();
    const std::string supportPath = std::string(home) + "/Library/Application Support";
    const std::wstring expectedSupport = Platform::HarkenUserData::Utf8ToWidePath(supportPath);
    if (!Check(roots.localAppData == expectedSupport,
               "localAppData must resolve below the user's Application Support")) {
        return 1;
    }
    if (!Check(roots.roamingAppData == expectedSupport,
               "roamingAppData must share macOS Application Support")) {
        return 1;
    }

    const fs::path canonicalSupport = fs::weakly_canonical(fs::absolute(supportPath));
    const std::wstring expectedRoot =
        Platform::HarkenUserData::Utf8ToWidePath((canonicalSupport / "ArisAudio").string());
    if (!Check(Platform::HarkenUserData::CanonicalRoot(roots) == expectedRoot,
               "CanonicalRoot must append the product data directory")) {
        return 1;
    }
    if (!Check(Platform::HarkenUserData::CanonicalDatabaseDir(roots) ==
                   expectedRoot + L"/Database",
               "CanonicalDatabaseDir must be below CanonicalRoot")) {
        return 1;
    }
    if (!Check(Platform::HarkenUserData::CanonicalSettingsDir(roots) == expectedRoot,
               "CanonicalSettingsDir must equal CanonicalRoot")) {
        return 1;
    }
    if (!Check(Platform::HarkenUserData::CanonicalUpdatesDir(roots) ==
                   expectedRoot + L"/updates",
               "CanonicalUpdatesDir must be below CanonicalRoot")) {
        return 1;
    }

    Platform::HarkenUserData::Roots emptyRoots;
    if (!Check(Platform::HarkenUserData::CanonicalRoot(emptyRoots).empty(),
               "CanonicalRoot must stay empty without a local root")) {
        return 1;
    }

    std::string fixtureTemplate =
        (fs::absolute(fs::temp_directory_path()) / "harken-user-data-layout-mac.XXXXXX").string();
    const char* fixturePath = ::mkdtemp(fixtureTemplate.data());
    if (!Check(fixturePath != nullptr, "failed to create a unique path normalization fixture")) {
        return 1;
    }
    const TemporaryDirectory fixture{fixturePath};
    const fs::path realRoot = fixture.path / "real";
    const fs::path linkedRoot = fixture.path / "linked";
    std::error_code error;
    fs::create_directory(realRoot, error);
    if (!Check(!error, "failed to create the path normalization fixture")) return 1;
    fs::create_directory_symlink(realRoot.filename(), linkedRoot, error);
    if (!Check(!error, "failed to create the symlink normalization fixture")) return 1;
    // A lexical conversion preserves the link component passed to CanonicalRoot.
    const fs::path relativeRoot = linkedRoot.lexically_relative(fs::current_path());
    if (!Check(relativeRoot.is_relative() && fs::is_symlink(relativeRoot),
               "the relative normalization fixture must still point to the symlink")) {
        return 1;
    }

    Platform::HarkenUserData::Roots normalizedRoots;
    normalizedRoots.localAppData =
        Platform::HarkenUserData::Utf8ToWidePath(relativeRoot.string());
    const fs::path expectedNormalized = fs::weakly_canonical(realRoot) / "ArisAudio";
    if (!Check(Platform::HarkenUserData::WideToUtf8Path(
                     Platform::HarkenUserData::CanonicalRoot(normalizedRoots)) ==
                     expectedNormalized.string(),
                 "CanonicalRoot must normalize relative and symlinked roots")) {
        return 1;
    }
    return CheckLayoutInitialization(fixture.path / "home") ? 0 : 1;
}
