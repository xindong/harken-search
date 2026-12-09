#include "platform/harken_user_data_layout.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << message << '\n';
    return condition;
}

}

int main() {
    const char* home = std::getenv("HOME");
    if (!Check(home && home[0] != '\0', "HOME must be set for the macOS layout test")) {
        return 1;
    }

    const auto roots = Platform::HarkenUserData::ResolveRoots();
    const std::wstring expectedSupport =
        Platform::HarkenUserData::Utf8ToWidePath(
            std::string(home) + "/Library/Application Support");
    if (!Check(roots.localAppData == expectedSupport,
               "localAppData must resolve below the user's Application Support")) {
        return 1;
    }
    if (!Check(roots.roamingAppData == expectedSupport,
               "roamingAppData must share macOS Application Support")) {
        return 1;
    }

    const std::wstring expectedRoot = expectedSupport + L"/ArisAudio";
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

    namespace fs = std::filesystem;
    const fs::path fixture = fs::temp_directory_path() / "harken-user-data-layout-mac";
    const fs::path realRoot = fixture / "real";
    const fs::path linkedRoot = fixture / "linked";
    std::error_code error;
    fs::remove_all(fixture, error);
    fs::create_directories(realRoot, error);
    if (!Check(!error, "failed to create the path normalization fixture")) return 1;
    fs::create_directory_symlink(realRoot, linkedRoot, error);
    if (!Check(!error, "failed to create the symlink normalization fixture")) return 1;
    const fs::path relativeRoot = fs::relative(linkedRoot, fs::current_path(), error);
    if (!Check(!error, "failed to create a relative normalization fixture")) return 1;

    Platform::HarkenUserData::Roots normalizedRoots;
    normalizedRoots.localAppData =
        Platform::HarkenUserData::Utf8ToWidePath(relativeRoot.string());
    const fs::path expectedNormalized = fs::weakly_canonical(realRoot) / "ArisAudio";
    if (!Check(Platform::HarkenUserData::WideToUtf8Path(
                   Platform::HarkenUserData::CanonicalRoot(normalizedRoots)) ==
                   expectedNormalized.string(),
               "CanonicalRoot must normalize relative and symlinked roots")) {
        fs::remove_all(fixture, error);
        return 1;
    }
    fs::remove_all(fixture, error);
    return 0;
}
