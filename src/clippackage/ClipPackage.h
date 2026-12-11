#pragma once

#include "ClipPackageFormat.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace harken::clippackage {

// Resource holding the rendered mix that the package ships for auditioning.
inline constexpr char Preview[] = "AudioPreview/audiopreview.ogg";

// Largest audio resource the readers accept, stored or unpacked. Resources are
// read whole into memory, so this bounds what a malformed package can allocate.
inline constexpr std::size_t MaxResourceBytes = std::size_t{128} << 20;

// Read-only view of the resource container a clip package is stored in. The
// package file is never opened for writing. Construction throws
// std::runtime_error when the container directory is missing or inconsistent.
class Archive {
  public:
    explicit Archive(const std::filesystem::path &path);
    // Replaces `data` with the resource bytes. Returns false when the resource
    // is absent, empty, larger than `limit`, or fails to unpack.
    bool Read(const std::string &resource, std::size_t limit, std::vector<uint8_t> &data);

  private:
    struct Entry {
        uint64_t offset, storedSize, size;
        bool compressed;
    };
    std::ifstream input_;
    std::map<std::string, Entry> entries_;
};

} // namespace harken::clippackage
