#include "clippackage/ReaperProject.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
namespace project = harken::reaper_project;

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void Write(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out) throw std::runtime_error("fixture write failed");
}

void AppendLE(std::string& bytes, uint32_t value, size_t width) {
    for (size_t index = 0; index < width; ++index)
        bytes += static_cast<char>((value >> (index * 8)) & 255);
}

void WriteWave(const fs::path& path, uint32_t frames) {
    const uint32_t dataBytes = frames * 4;
    std::string wave = "RIFF";
    AppendLE(wave, 36 + dataBytes, 4);
    wave += "WAVEfmt ";
    AppendLE(wave, 16, 4);
    AppendLE(wave, 1, 2);
    AppendLE(wave, 2, 2);
    AppendLE(wave, 48000, 4);
    AppendLE(wave, 192000, 4);
    AppendLE(wave, 4, 2);
    AppendLE(wave, 16, 2);
    wave += "data";
    AppendLE(wave, dataBytes, 4);
    wave.resize(wave.size() + dataBytes, '\0');
    Write(path, wave);
}

bool Rejects(const fs::path& path) {
    try {
        project::ReadPreview(path);
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--exported") {
            for (const auto& entry : fs::recursive_directory_iterator(fs::u8path(argv[2]))) {
                if (!entry.is_regular_file() || !project::IsProjectPath(entry.path().u8string())) continue;
                const auto preview = project::ReadPreview(entry.path());
                std::cout << preview.tracks.size() << " tracks, " << preview.frames << " frames\n";
                return 0;
            }
            throw std::runtime_error("Published fixture not found");
        }
        Require(argc == 2, "fixture root argument required");
        fs::create_directories(fs::u8path(argv[1]));
        const auto run = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        const auto folder = fs::u8path(argv[1]) / run;
        const auto rpp = folder / fs::u8path(u8"机械冲击.RPP");
        const auto assets = folder / ".harken-reaper";
        const auto manifest = assets / "preview.json";
        fs::create_directories(assets / "tracks");
        Write(rpp, "<REAPER_PROJECT fixture\n>\n");
        Require(!project::IsPublished(rpp), "raw project must not be indexed");
        Require(project::IsInternalPath((assets / "media" / "some.wav").u8string()), "copied media must be hidden");
        Require(project::IsInternalPath((folder / ".HARKEN-REAPER-INCOMING" / "temp.wav").u8string()),
                "staged exports must be hidden");
        Require(!project::IsInternalPath((folder / ".harken-reaper-extra" / "user.wav").u8string()),
                "only reserved names are internal");
        WriteWave(assets / "mix.wav", 240000);
        WriteWave(assets / "tracks/01.wav", 240000);
        WriteWave(assets / "tracks/02.wav", 240000);
        WriteWave(assets / "tracks/03.wav", 240000);
        const std::string clear = R"({"schemaVersion":1,"projectFile":"机械冲击.RPP","projectBytes":)"
            + std::to_string(fs::file_size(rpp))
            + R"(,"renderStartSeconds":1,"renderEndSeconds":6,"sampleRate":48000,"frames":240000,"mix":"mix.wav","tracks":[
                {"id":"t1","name":"冲击","stem":"tracks/01.wav","items":[{"id":"e1","startSeconds":1.25,"lengthSeconds":0.5,"sourceOffsetSeconds":0}]},
                {"id":"t2","name":"机械","stem":"tracks/02.wav","items":[{"id":"e2","startSeconds":2.5,"lengthSeconds":1,"sourceOffsetSeconds":0.375}]},
                {"id":"t3","name":"尾音","stem":"tracks/03.wav","items":[{"id":"e3","startSeconds":4,"lengthSeconds":0.75,"sourceOffsetSeconds":0.5}]}
            ]})";
        Write(manifest, clear);
        Require(project::IsPublished(rpp), "published snapshot must be recognized");
#if defined(__APPLE__) || defined(_WIN32)
        Require(project::IsIndexable(rpp), "published projects must reach the library scanner");
#endif
        const auto preview = project::ReadPreview(rpp);
        Require(preview.frames == 240000 && preview.sampleRate == 48000 && preview.tracks.size() == 3,
                "layers must share one five-second clock");
        Require(preview.tracks[0].items[0].start == 0.25 && preview.tracks[1].items[0].start == 1.5 &&
                preview.tracks[2].items[0].start == 3.0, "timeline uses project position, not source offset");
        Require(preview.tracks[1].items[0].sourceOffset == 0.375, "original source offset kept separately");
        Require(preview.mix == fs::canonical(assets / "mix.wav"), "mix resolves under exported assets");
        Require(project::NativeTransferPath(rpp) == fs::canonical(rpp), "transfer is the native project, not a WAV");

        auto corrupt = clear;
        corrupt.replace(corrupt.find("tracks/01.wav"), 13, "../mix.wav");
        Write(manifest, corrupt);
        Require(Rejects(rpp), "parent traversal must be rejected");
        corrupt = clear;
        corrupt.replace(corrupt.find("tracks/01.wav"), 13, "C:/outside.wav");
        Write(manifest, corrupt);
        Require(Rejects(rpp), "absolute paths must be rejected");
        corrupt = clear;
        corrupt.replace(corrupt.find("e2"), 2, "e1");
        Write(manifest, corrupt);
        Require(Rejects(rpp), "duplicate item IDs must be rejected");
        corrupt = clear;
        corrupt.replace(corrupt.find("2.5"), 3, "1e999");
        Write(manifest, corrupt);
        Require(Rejects(rpp), "non-finite position must be rejected");
        Write(manifest, clear);
        WriteWave(assets / "tracks/02.wav", 239999);
        Require(Rejects(rpp), "unequal stem lengths must be rejected");
        WriteWave(assets / "tracks/02.wav", 240000);
        fs::resize_file(assets / "mix.wav", 80);
        Require(Rejects(rpp), "truncated PCM payload must be rejected");
        WriteWave(assets / "mix.wav", 240000);
        fs::last_write_time(rpp, fs::last_write_time(manifest) + std::chrono::seconds(1));
        Require(Rejects(rpp), "same-size project re-save invalidates older previews");
        Write(manifest, clear);
        fs::last_write_time(rpp, fs::last_write_time(manifest) - std::chrono::seconds(1));
        Require(!Rejects(rpp), "republished preview is readable");
        fs::remove(assets / "tracks/03.wav");
        Require(Rejects(rpp), "missing stem must not play as a complete preview");
        fs::remove(rpp);
        Require(project::NativeTransferPath(rpp).empty(), "missing source must not return a transfer path");
        std::cout << "REAPER project library fixture passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
