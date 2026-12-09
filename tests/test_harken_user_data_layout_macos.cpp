#include "platform/harken_user_data_layout.h"

#include <cstdlib>
#include <filesystem>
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
    return Check(Platform::HarkenUserData::WideToUtf8Path(
                     Platform::HarkenUserData::CanonicalRoot(normalizedRoots)) ==
                     expectedNormalized.string(),
                 "CanonicalRoot must normalize relative and symlinked roots") ? 0 : 1;
}
