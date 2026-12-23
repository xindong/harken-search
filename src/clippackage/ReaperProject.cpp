#include "ReaperProject.h"

#include "nlohmann_json.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <unordered_set>

namespace harken::reaper_project {
namespace {

namespace fs = std::filesystem;
using Json = nlohmann::json;

struct Publication {
    fs::path project;
    fs::path assets;
    fs::path manifest;
    Json json;
};

void Check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

bool IsBelow(const fs::path& root, const fs::path& path) {
    const auto parents = std::mismatch(root.begin(), root.end(), path.begin(), path.end());
    return parents.first == root.end() && parents.second != path.end();
}

Publication OpenPublication(const fs::path& path) {
    const auto name = path.filename().u8string();
    Check(IsProjectPath(name) && !IsInternalPath(path.u8string()), "Not a library REAPER project");
    const auto parent = fs::canonical(fs::absolute(path).parent_path());
    Publication publication;
    publication.project = fs::canonical(path);
    Check(publication.project.parent_path() == parent && fs::is_regular_file(publication.project),
          "Project file is missing or outside its directory");
    publication.assets = fs::canonical(parent / Sidecar);
    Check(publication.assets == parent / Sidecar && fs::is_directory(publication.assets),
          "Preview directory is missing or redirected");
    publication.manifest = fs::canonical(publication.assets / "preview.json");
    Check(publication.manifest == publication.assets / "preview.json" && fs::is_regular_file(publication.manifest),
          "Preview manifest is missing or redirected");
    constexpr uintmax_t maxManifestBytes = 4 * 1024 * 1024;
    const auto size = fs::file_size(publication.manifest);
    Check(size > 0 && size <= maxManifestBytes, "Invalid preview manifest size");
    std::ifstream file(publication.manifest, std::ios::binary);
    std::string bytes(static_cast<size_t>(size), '\0');
    Check(static_cast<bool>(file.read(bytes.data(), static_cast<std::streamsize>(size))),
          "Cannot read preview manifest");
    publication.json = Json::parse(bytes, [](int depth, Json::parse_event_t, Json&) {
        Check(depth <= 12, "Preview manifest exceeds nesting limit");
        return true;
    });
    Check(publication.json.at("schemaVersion").is_number_integer() &&
          publication.json.at("schemaVersion") == 1, "Unsupported preview manifest version");
    Check(publication.json.at("projectFile").get<std::string>() == name, "Preview belongs to a different project");
    return publication;
}

fs::path ResolveWave(const fs::path& root, const std::string& relative) {
    Check(!relative.empty() && relative.find_first_of("\\:\0", 0, 3) == std::string::npos,
          "Preview path must be relative");
    const auto path = fs::u8path(relative);
    Check(!path.has_root_path() && path.extension() == ".wav", "Invalid preview WAV path");
    for (const auto& part : path)
        Check(part != "." && part != ".." && !part.empty(), "Preview path escapes its directory");
    const auto resolved = fs::canonical(root / path);
    Check(IsBelow(root, resolved) && fs::is_regular_file(resolved), "Preview WAV is missing or outside its directory");
    return resolved;
}

uint32_t ReadLE(const unsigned char* data, size_t width) {
    uint32_t value = 0;
    for (size_t index = 0; index < width; ++index)
        value |= static_cast<uint32_t>(data[index]) << (8 * index);
    return value;
}

void CheckWave(const fs::path& path, uint32_t sampleRate, uint64_t frames) {
    std::ifstream file(path, std::ios::binary);
    std::array<unsigned char, 40> bytes{};
    const auto read = [&file, &bytes](size_t size) {
        Check(static_cast<bool>(file.read(reinterpret_cast<char*>(bytes.data()), size)), "Truncated preview WAV");
    };
    const auto tag = [&bytes](size_t offset) {
        return std::string_view(reinterpret_cast<const char*>(bytes.data() + offset), 4);
    };
    read(12);
    Check(tag(0) == "RIFF" && tag(8) == "WAVE", "Preview is not a RIFF WAV");
    const uint64_t end = 8ull + ReadLE(bytes.data() + 4, 4);
    Check(end >= 12 && end <= fs::file_size(path), "Truncated preview WAV");
    uint16_t stride = 0;
    bool foundData = false;
    for (uint64_t offset = 12; offset + 8 <= end;) {
        file.seekg(static_cast<std::streamoff>(offset));
        read(8);
        const uint64_t size = ReadLE(bytes.data() + 4, 4);
        const uint64_t next = offset + 8 + size + (size & 1);
        Check(next <= end, "Truncated preview WAV chunk");
        if (tag(0) == "fmt ") {
            Check(stride == 0 && size >= 16, "Invalid preview WAV format");
            read(size >= 40 ? 40 : 16);
            const uint32_t encoding = ReadLE(bytes.data(), 2);
            const uint32_t bits = ReadLE(bytes.data() + 14, 2);
            stride = static_cast<uint16_t>(ReadLE(bytes.data() + 12, 2));
            const bool pcm = encoding == 1 || (encoding == 65534 && size >= 40 && ReadLE(bytes.data() + 24, 4) == 1);
            const bool float32 = encoding == 3 && bits == 32;
            Check((pcm || float32) && (bits == 16 || bits == 24 || bits == 32) &&
                  ReadLE(bytes.data() + 2, 2) == 2 && ReadLE(bytes.data() + 4, 4) == sampleRate &&
                  stride == 2 * (bits / 8) && ReadLE(bytes.data() + 8, 4) == sampleRate * stride,
                  "Preview WAV rate, channels or encoding does not match");
        } else if (tag(0) == "data") {
            Check(!foundData && stride > 0 && size == frames * stride, "Preview WAV frame count does not match");
            foundData = true;
            break;
        }
        offset = next;
    }
    Check(foundData, "Preview WAV has no audio data");
}

uint64_t UnsignedField(const Json& json, const char* key, uint64_t maximum) {
    const auto& value = json.at(key);
    Check(value.is_number_integer() && (value.is_number_unsigned() || value.get<int64_t>() >= 0),
          "Invalid preview integer");
    const auto result = value.get<uint64_t>();
    Check(result <= maximum, "Preview field is out of range");
    return result;
}

double TimeField(const Json& json, const char* key) {
    const auto& value = json.at(key);
    Check(value.is_number(), "Invalid preview time");
    const auto result = value.get<double>();
    Check(std::isfinite(result) && std::abs(result) < 1.0e8, "Invalid preview time");
    return result;
}

std::string ReadId(const Json& json, std::unordered_set<std::string>& ids) {
    auto id = json.at("id").get<std::string>();
    Check(!id.empty() && id.size() <= 100 && ids.insert(id).second, "Duplicate or invalid preview ID");
    return id;
}

}

bool IsPublished(const fs::path& path) noexcept {
    try {
        OpenPublication(path);
        return true;
    } catch (...) {
        return false;
    }
}

bool IsIndexable(const fs::path& path) noexcept {
    return AppEnabled && IsPublished(path);
}

std::filesystem::path NativeTransferPath(const fs::path& path) noexcept {
    try {
        return OpenPublication(path).project;
    } catch (...) {
        return {};
    }
}

Preview ReadPreview(const fs::path& path) {
    try {
        const auto publication = OpenPublication(path);
        const auto& json = publication.json;
        Check(UnsignedField(json, "projectBytes", UINT64_MAX) == fs::file_size(publication.project) &&
              fs::last_write_time(publication.project) <= fs::last_write_time(publication.manifest),
              "Project changed; export the preview again");
        Preview preview;
        preview.renderStart = TimeField(json, "renderStartSeconds");
        preview.renderEnd = TimeField(json, "renderEndSeconds");
        preview.sampleRate = static_cast<uint32_t>(UnsignedField(json, "sampleRate", 192000));
        preview.frames = UnsignedField(json, "frames", UINT32_MAX / 4);
        Check(preview.renderEnd > preview.renderStart && preview.sampleRate >= 8000 && preview.frames > 0 &&
              std::abs((preview.renderEnd - preview.renderStart) * preview.sampleRate - preview.frames) <= 1.0,
              "Invalid shared preview clock");
        preview.mix = ResolveWave(publication.assets, json.at("mix").get<std::string>());
        CheckWave(preview.mix, preview.sampleRate, preview.frames);
        const auto& tracks = json.at("tracks");
        Check(tracks.is_array() && !tracks.empty() && tracks.size() <= 512, "Invalid preview track list");
        std::unordered_set<std::string> ids;
        std::unordered_set<fs::path> waves{preview.mix};
        size_t totalItems = 0;
        for (const auto& entry : tracks) {
            Track track;
            track.id = ReadId(entry, ids);
            track.name = entry.at("name").get<std::string>();
            Check(track.name.size() <= 4096 && track.name.find('\0') == std::string::npos, "Invalid track name");
            track.stem = ResolveWave(publication.assets, entry.at("stem").get<std::string>());
            Check(waves.insert(track.stem).second, "Preview stems must be distinct");
            CheckWave(track.stem, preview.sampleRate, preview.frames);
            const auto& items = entry.at("items");
            Check(items.is_array() && !items.empty() && items.size() <= 20000 - totalItems, "Invalid preview item list");
            totalItems += items.size();
            for (const auto& source : items) {
                Item item;
                item.id = ReadId(source, ids);
                item.projectStart = TimeField(source, "startSeconds");
                item.length = TimeField(source, "lengthSeconds");
                item.sourceOffset = TimeField(source, "sourceOffsetSeconds");
                Check(item.length > 0, "Invalid preview item length");
                const double start = std::clamp(item.projectStart - preview.renderStart, 0.0, preview.Duration());
                const double end = std::clamp(item.projectStart + item.length - preview.renderStart, 0.0, preview.Duration());
                item.start = start;
                item.duration = end - start;
                track.items.push_back(std::move(item));
            }
            preview.tracks.push_back(std::move(track));
        }
        return preview;
    } catch (const std::exception& error) {
        throw std::runtime_error(error.what());
    }
}

}
