#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a plugin says about itself, read from plugin.json and files.json. Pure parsing:
// nothing here touches the disk, loads code or knows about the interface.
namespace harken::plugins {

enum class Problem {
    None,
    Broken,        // incomplete, altered or malformed
    NotSigned,     // intact, but this build only accepts signed plugins
    NeedsHarken,   // asks for a newer Harken
    TooOld,        // written for an interface this Harken no longer has
    OtherSystem,   // no library for this operating system
    NotWritable,   // the plugin folder cannot be written
    Crashed,       // stopped after it failed while running
    WouldNotStart, // loaded, but refused to run
};

struct Version {
    std::array<std::uint32_t, 3> part{};
    friend bool operator<(const Version& a, const Version& b) { return a.part < b.part; }
    friend bool operator==(const Version& a, const Version& b) { return a.part == b.part; }
    std::string Text() const;
};
std::optional<Version> ParseVersion(std::string_view text);

struct LocalText {
    std::string zh, en, ja;
    const std::string& In(std::string_view language) const;
};

enum class SettingKind { Choice, Dynamic, Number, Folder, Info };

struct SettingOption {
    std::string value;
    LocalText label;
};

// What "default" may say for a folder; anything else means the user's export folder.
constexpr std::string_view kNextToLibrary = "library";

struct SettingField {
    std::string key;
    SettingKind kind = SettingKind::Info;
    LocalText group, label;
    std::vector<SettingOption> options; // for a number: what can be chosen instead of one
    std::string fallback;
    int low = 0, high = 0, step = 1; // of a number
    std::string unit;
};
std::optional<int> ParseNumber(std::string_view text); // digits only

enum class PanelSide { Left, Right, Top, Bottom };

struct Panel {
    PanelSide side = PanelSide::Bottom;
    float width = 320.0f, height = 220.0f;
    float minWidth = 200.0f, minHeight = 120.0f;
};

struct Manifest {
    std::string id;
    Version version;
    LocalText name;
    std::string author;
    std::uint32_t apiMajor = 0, apiMinor = 0;
    Version minHarken;
    std::string library; // relative path for this system; empty when there is none
    std::vector<std::string> uses;
    std::optional<Panel> panel;
    std::vector<SettingField> settings;

    bool Uses(std::string_view ability) const;
};

struct ListedFile {
    std::string path;
    std::uint64_t size = 0;
    std::string sha256;
};

constexpr std::size_t kMaxPluginFiles = 64;
constexpr std::uint64_t kMaxPluginBytes = 64ull * 1024 * 1024;

// "win-x64" here; "mac-arm64" once the Mac side exists.
std::string_view CurrentPlatform();

bool IsPluginId(std::string_view text);
bool IsPluginFileName(std::string_view path);

std::optional<Manifest> ParseManifest(std::string_view json, std::string_view platform = CurrentPlatform());
std::optional<std::vector<ListedFile>> ParseFileList(std::string_view json);

// Whether this Harken can run the plugin; None when it can.
Problem CheckCompatible(const Manifest& manifest, const Version& harken,
                        std::uint32_t apiMajor, std::uint32_t apiMinor);

}
