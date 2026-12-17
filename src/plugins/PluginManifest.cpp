#include "plugins/PluginManifest.h"

#include "../../thirdparty/nlohmann_json.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace harken::plugins {
namespace {

using json = nlohmann::json;

bool LowerDigitOrDash(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }

std::string Field(const json& object, const char* key, std::size_t limit = 200) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) return {};
    auto value = found->get<std::string>();
    return value.size() <= limit ? value : std::string{};
}

// Either one string for every language, or an object with zh and en (ja falls back to en).
LocalText Localized(const json& object, const char* key) {
    LocalText text;
    const auto found = object.find(key);
    if (found == object.end()) return text;
    if (found->is_string()) {
        text.zh = text.en = text.ja = Field(object, key);
    } else if (found->is_object()) {
        text.zh = Field(*found, "zh");
        text.en = Field(*found, "en");
        text.ja = Field(*found, "ja");
        if (text.ja.empty()) text.ja = text.en;
    }
    return text;
}

bool Complete(const LocalText& text) { return !text.zh.empty() && !text.en.empty() && !text.ja.empty(); }

float Size(const json& object, const char* key, float fallback, float low, float high) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_number()) return fallback;
    const auto value = found->get<float>();
    return std::isfinite(value) ? std::clamp(value, low, high) : fallback;
}

int Whole(const json& object, const char* key, int fallback) {
    const auto found = object.find(key);
    return found == object.end() ? fallback : found->is_number_unsigned() && *found <= 1000000 ? found->get<int>() : -1;
}

bool IsKey(std::string_view text) {
    return !text.empty() && text.size() <= 40 && std::all_of(text.begin(), text.end(), LowerDigitOrDash);
}

std::optional<std::vector<SettingField>> Settings(const json& root) {
    std::vector<SettingField> fields;
    const auto found = root.find("settings");
    if (found == root.end()) return fields;
    if (!found->is_array() || found->size() > 40) return std::nullopt;
    std::unordered_set<std::string> keys;
    for (const auto& item : *found) {
        if (!item.is_object()) return std::nullopt;
        SettingField field;
        field.key = Field(item, "key");
        field.group = Localized(item, "group");
        field.label = Localized(item, "label");
        field.fallback = Field(item, "default");
        const auto kind = Field(item, "type");
        if (kind == "choice") field.kind = SettingKind::Choice;
        else if (kind == "dynamic") field.kind = SettingKind::Dynamic;
        else if (kind == "number") field.kind = SettingKind::Number;
        else if (kind == "folder") field.kind = SettingKind::Folder;
        else if (kind == "info") field.kind = SettingKind::Info;
        else return std::nullopt;
        if (!IsKey(field.key) || !keys.insert(field.key).second || !Complete(field.label)) return std::nullopt;
        if (const auto options = item.find("options"); options != item.end()) {
            if (!options->is_array() || options->size() > 40) return std::nullopt;
            for (const auto& entry : *options) {
                if (!entry.is_object() || !entry.contains("value") || !entry["value"].is_string()) return std::nullopt;
                SettingOption option{Field(entry, "value"), Localized(entry, "label")};
                if (!Complete(option.label)) return std::nullopt;
                field.options.push_back(std::move(option));
            }
        }
        if (field.kind == SettingKind::Choice &&
            std::none_of(field.options.begin(), field.options.end(),
                         [&](const SettingOption& option) { return option.value == field.fallback; }))
            return std::nullopt;
        if (field.kind == SettingKind::Number) {
            field.low = Whole(item, "min", 0);
            field.high = Whole(item, "max", 1000000);
            field.step = Whole(item, "step", 1);
            field.unit = Field(item, "unit", 12);
            const auto within = [&](const std::string& text) {
                const auto number = ParseNumber(text);
                return number && *number >= field.low && *number <= field.high;
            };
            if (field.low < 0 || field.high <= field.low || field.step < 1 || !within(field.fallback) ||
                field.options.size() > 1 || (!field.options.empty() && within(field.options[0].value)))
                return std::nullopt;
        }
        if (field.kind == SettingKind::Folder && !field.fallback.empty() && field.fallback != "export" &&
            field.fallback != kNextToLibrary)
            return std::nullopt;
        fields.push_back(std::move(field));
    }
    return fields;
}

}

std::string Version::Text() const {
    return std::to_string(part[0]) + "." + std::to_string(part[1]) + "." + std::to_string(part[2]);
}

std::optional<Version> ParseVersion(std::string_view text) {
    Version version;
    std::size_t begin = 0;
    for (std::size_t index = 0; index < 3; ++index) {
        const auto end = index == 2 ? text.size() : text.find('.', begin);
        if (end == std::string_view::npos || end <= begin || end - begin > 6) return std::nullopt;
        const auto digits = text.substr(begin, end - begin);
        if (digits.size() > 1 && digits.front() == '0') return std::nullopt;
        for (const char digit : digits) {
            if (digit < '0' || digit > '9') return std::nullopt;
            version.part[index] = version.part[index] * 10 + static_cast<std::uint32_t>(digit - '0');
        }
        begin = end + 1;
    }
    return version;
}

std::optional<int> ParseNumber(std::string_view text) {
    if (text.empty() || text.size() > 7) return std::nullopt;
    int number = 0;
    for (const char digit : text) {
        if (digit < '0' || digit > '9') return std::nullopt;
        number = number * 10 + (digit - '0');
    }
    return number;
}

const std::string& LocalText::In(std::string_view language) const {
    return language == "en" ? en : language == "ja" ? ja : zh;
}

bool Manifest::Uses(std::string_view ability) const {
    return std::find(uses.begin(), uses.end(), ability) != uses.end();
}

std::string_view CurrentPlatform() {
#if defined(_WIN32)
    return "win-x64";
#elif defined(__APPLE__)
    return "mac-arm64";
#else
    return "other";
#endif
}

bool IsPluginId(std::string_view text) {
    const auto dot = text.find('.');
    if (text.size() > 48 || dot == std::string_view::npos || text.find('.', dot + 1) != std::string_view::npos) return false;
    const auto author = text.substr(0, dot), name = text.substr(dot + 1);
    const auto word = [](std::string_view part) {
        return !part.empty() && part.front() != '-' && part.back() != '-' &&
               std::all_of(part.begin(), part.end(), LowerDigitOrDash);
    };
    return word(author) && word(name);
}

// Deliberately narrower than what Windows allows, so a package unpacks the same everywhere.
bool IsPluginFileName(std::string_view path) {
    if (path.empty() || path.size() > 160) return false;
    std::size_t begin = 0;
    for (;;) {
        const auto end = std::min(path.find('/', begin), path.size());
        const auto part = path.substr(begin, end - begin);
        if (part.empty() || part.front() == '.' || part.back() == '.') return false;
        for (const char c : part)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                  c == '-' || c == '_' || c == '.')) return false;
        std::string stem(part.substr(0, part.find('.')));
        std::transform(stem.begin(), stem.end(), stem.begin(), [](char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        });
        if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul" ||
            (stem.size() == 4 && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) &&
             stem[3] >= '0' && stem[3] <= '9')) return false;
        if (end == path.size()) return true;
        begin = end + 1;
    }
}

std::optional<Manifest> ParseManifest(std::string_view text, std::string_view platform) {
    const auto root = json::parse(text.begin(), text.end(), nullptr, false);
    if (!root.is_object() || !root.contains("schema") || root["schema"] != 1) return std::nullopt;

    Manifest manifest;
    manifest.id = Field(root, "id");
    manifest.name = Localized(root, "name");
    manifest.author = Field(root, "author");
    const auto version = ParseVersion(Field(root, "version"));
    const auto harken = ParseVersion(Field(root, "minHarken"));
    const auto api = ParseVersion(Field(root, "api") + ".0");
    if (!IsPluginId(manifest.id) || !Complete(manifest.name) || manifest.author.empty() ||
        !version || !harken || !api) return std::nullopt;
    manifest.version = *version;
    manifest.minHarken = *harken;
    manifest.apiMajor = api->part[0];
    manifest.apiMinor = api->part[1];

    const auto platforms = root.find("platforms");
    if (platforms == root.end() || !platforms->is_object() || platforms->empty()) return std::nullopt;
    for (const auto& item : platforms->items())
        if (!item.value().is_string() || !IsPluginFileName(item.value().get<std::string>())) return std::nullopt;
    manifest.library = Field(*platforms, std::string(platform).c_str());

    if (const auto uses = root.find("uses"); uses != root.end()) {
        if (!uses->is_array() || uses->size() > 20) return std::nullopt;
        for (const auto& item : *uses) {
            if (!item.is_string() || !IsKey(item.get<std::string>())) return std::nullopt;
            manifest.uses.push_back(item.get<std::string>());
        }
    }

    if (const auto panel = root.find("panel"); panel != root.end()) {
        if (!panel->is_object()) return std::nullopt;
        Panel value;
        const auto side = Field(*panel, "dock");
        if (side == "left") value.side = PanelSide::Left;
        else if (side == "right") value.side = PanelSide::Right;
        else if (side == "top") value.side = PanelSide::Top;
        else if (side == "bottom" || side.empty()) value.side = PanelSide::Bottom;
        else return std::nullopt;
        value.minWidth = Size(*panel, "minWidth", value.minWidth, 120.0f, 900.0f);
        value.minHeight = Size(*panel, "minHeight", value.minHeight, 80.0f, 700.0f);
        value.width = Size(*panel, "width", std::max(value.width, value.minWidth), value.minWidth, 1600.0f);
        value.height = Size(*panel, "height", std::max(value.height, value.minHeight), value.minHeight, 1200.0f);
        manifest.panel = value;
    }

    auto settings = Settings(root);
    if (!settings) return std::nullopt;
    manifest.settings = std::move(*settings);
    return manifest;
}

std::optional<std::vector<ListedFile>> ParseFileList(std::string_view text) {
    const auto root = json::parse(text.begin(), text.end(), nullptr, false);
    if (!root.is_object() || !root.contains("schema") || root["schema"] != 1 ||
        Field(root, "product") != "harken-plugin") return std::nullopt;
    const auto files = root.find("files");
    if (files == root.end() || !files->is_array() || files->empty() || files->size() > kMaxPluginFiles) return std::nullopt;
    std::vector<ListedFile> result;
    std::unordered_set<std::string> seen;
    std::uint64_t total = 0;
    for (const auto& item : *files) {
        if (!item.is_object() || !item.contains("size") || !item["size"].is_number_unsigned()) return std::nullopt;
        ListedFile file{Field(item, "path"), item["size"].get<std::uint64_t>(), Field(item, "sha256")};
        std::string folded = file.path;
        std::transform(folded.begin(), folded.end(), folded.begin(), [](char c) {
            return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
        });
        const bool hash = file.sha256.size() == 64 && std::all_of(file.sha256.begin(), file.sha256.end(), [](char c) {
            return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        });
        if (!IsPluginFileName(file.path) || !hash || !seen.insert(folded).second || file.size > kMaxPluginBytes) return std::nullopt;
        total += file.size;
        result.push_back(std::move(file));
    }
    return total <= kMaxPluginBytes ? std::optional(std::move(result)) : std::nullopt;
}

Problem CheckCompatible(const Manifest& manifest, const Version& harken,
                        std::uint32_t apiMajor, std::uint32_t apiMinor) {
    if (manifest.library.empty()) return Problem::OtherSystem;
    if (manifest.apiMajor < apiMajor) return Problem::TooOld;
    if (harken < manifest.minHarken || manifest.apiMajor > apiMajor || manifest.apiMinor > apiMinor)
        return Problem::NeedsHarken;
    return Problem::None;
}

}
