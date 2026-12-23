#pragma once

// Makes plugin packages for the tests, good and bad ones.
#include "plugins/PluginStore.h"

#include "platform/file_hash.h"
#include "platform/filesystem.h"

#include <direct.h>
#include "../../thirdparty/rlottie/src/lottie/zip/miniz.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>

using namespace harken::plugins;
namespace fs = std::filesystem;
using Files = std::map<std::string, std::string>;

static int failures = 0;
#define CHECK(condition) \
    do { if (!(condition)) { ++failures; std::printf("%s:%d  %s\n", __FILE__, __LINE__, #condition); } } while (0)

static fs::path root;

static void Write(const fs::path& path, const std::string& bytes) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << bytes;
}

static std::string Sha256(const std::string& bytes) {
    Write(root / "hash.tmp", bytes);
    return Platform::Crypto::ComputeSha256File((root / "hash.tmp").u8string()).hexDigest;
}

static std::string ManifestText(const std::string& id, const std::string& version, const std::string& extra = {}) {
    return R"({"schema":1,"id":")" + id + R"(","version":")" + version +
           R"(","name":{"zh":"测试","en":"Test"},"author":"Test","api":"1.0","minHarken":"1.0.0","platforms":{"win-x64":"plugin.dll"})" +
           extra + "}";
}

static std::string Listing(const Files& files) {
    std::string text = R"({"schema":1,"product":"harken-plugin","files":[)";
    for (const auto& [path, bytes] : files)
        text += (text.back() == '[' ? "" : ",") + std::string(R"({"path":")") + path + R"(","size":)" +
                std::to_string(bytes.size()) + R"(,"sha256":")" + Sha256(bytes) + "\"}";
    return text + "]}";
}

static std::string Zip(const std::string& name, const Files& entries) {
    const auto path = (root / name).u8string();
    mz_zip_archive zip{};
    CHECK(mz_zip_writer_init_heap(&zip, 0, 0));
    for (const auto& [entry, bytes] : entries)
        CHECK(mz_zip_writer_add_mem(&zip, entry.c_str(), bytes.data(), bytes.size(), MZ_BEST_SPEED));
    void* data = nullptr;
    std::size_t size = 0;
    CHECK(mz_zip_writer_finalize_heap_archive(&zip, &data, &size));
    Write(fs::u8path(path), std::string(static_cast<const char*>(data), size));
    mz_free(data);
    mz_zip_writer_end(&zip);
    return path;
}

static std::string Package(const std::string& name, Files files) {
    const auto listing = Listing(files);
    files["files.json"] = listing;
    return Zip(name, files);
}

static int RunTests(const char* name, std::initializer_list<void (*)()> tests) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    root = fs::temp_directory_path() / (std::string("harken ") + name + " \xE6\x8F\x92\xE4\xBB\xB6 " +
                                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    root = fs::u8path(root.string());
    fs::create_directories(root);
    try {
        for (const auto test : tests) test();
    } catch (const std::exception& error) {
        ++failures;
        std::printf("%s\n", error.what());
    }
    std::error_code error;
    fs::remove_all(root, error);
    std::printf("%s\n", failures ? "FAILED" : "ok");
    return failures != 0;
}
