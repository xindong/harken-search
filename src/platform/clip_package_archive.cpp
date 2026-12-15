#include "clippackage/ClipPackage.h"

#include <fstream>
#include <map>
#include <memory>

#include <array>
#include <cstring>
#include <stdexcept>

// zlib resources are unpacked with the bundled miniz the product already
// links. Its amalgamated header defines the library wherever it is included,
// so only the entry point used here is declared.
extern "C" int mz_uncompress(unsigned char *dest, unsigned long *destLength, const unsigned char *source,
                             unsigned long sourceLength);

// Container layout, as observed in clip packages exported by the host DAW
// (interoperability reader; all integers are little-endian):
//   header   25 bytes   "Steinberg Resource File\r\n"
//   body                resources stored back to back, raw or as zlib streams
//   index               one record per directory step or resource
//   trailer  48 bytes   32-byte format id, u32 index size, u32 record count,
//                       u32 trailer size (48), "SRF3"
// Index records start with a u32 type and end with a NUL-terminated UTF-8 name:
//   9   directory step  16 reserved bytes; the name ".." leaves the directory
//   10  stored resource u64 offset, u64 size
//   14  zlib resource   u64 offset, u64 stored size, u64 unpacked size
namespace harken::clippackage {

struct Archive::Storage {
    struct Entry {
        uint64_t offset, storedSize, size;
        bool compressed;
    };
    std::ifstream input;
    std::map<std::string, Entry> entries;
};

namespace {
uint32_t U32(const uint8_t *p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}
uint64_t U64(const uint8_t *p) { return U32(p) | (uint64_t(U32(p + 4)) << 32); }
void Require(bool valid) {
    if (!valid)
        throw std::runtime_error("Invalid or unsupported SRF3 clip package");
}
} // namespace
Archive::Archive(const std::filesystem::path &path) : storage_(std::make_unique<Storage>()) {
    storage_->input.open(path, std::ios::binary);
    constexpr char signature[] = "Steinberg Resource File\r\n";
    constexpr size_t headerSize = sizeof(signature) - 1;
    char header[headerSize];
    Require(bool(storage_->input.read(header, sizeof(header))) && std::memcmp(header, signature, headerSize) == 0);
    storage_->input.seekg(0, std::ios::end);
    const auto length = storage_->input.tellg();
    std::array<uint8_t, 48> footer{};
    Require(length >= std::streamoff(headerSize + footer.size()));
    storage_->input.seekg(-std::streamoff(footer.size()), std::ios::end);
    Require(bool(storage_->input.read(reinterpret_cast<char *>(footer.data()), footer.size())));
    Require(std::memcmp(footer.data() + 44, "SRF3", 4) == 0 && U32(footer.data() + 40) == 48);
    const size_t indexSize = U32(footer.data() + 32), count = U32(footer.data() + 36);
    Require(indexSize > 0 && indexSize <= 16 * 1024 * 1024 && count <= indexSize / 21);
    const auto indexStart = std::streamoff(length) - 48 - std::streamoff(indexSize);
    Require(indexStart >= std::streamoff(headerSize));
    std::vector<uint8_t> index(indexSize);
    storage_->input.seekg(indexStart);
    Require(bool(storage_->input.read(reinterpret_cast<char *>(index.data()), indexSize)));
    size_t pos = 0;
    std::vector<std::string> directories;
    std::string prefix;
    for (size_t i = 0; i < count; ++i) {
        Require(indexSize - pos >= 21);
        auto p = index.data() + pos;
        auto type = U32(p);
        Require(type == 9 || type == 10 || type == 14);
        size_t fixed = type == 14 ? 28 : 20;
        Require(indexSize - pos > fixed);
        const char *name = reinterpret_cast<const char *>(p + fixed);
        auto end = static_cast<const char *>(std::memchr(name, 0, indexSize - pos - fixed));
        Require(end && end != name && end - name <= 4096);
        pos += fixed + (end - name) + 1;
        std::string component(name, static_cast<size_t>(end - name));
        if (component.compare(0, 3, "\xef\xbb\xbf") == 0)
            component.erase(0, 3);
        if (type == 9 && component == "..") {
            Require(!directories.empty());
            prefix.resize(prefix.size() - directories.back().size() - 1);
            directories.pop_back();
            continue;
        }
        Require(!component.empty() && component != "." && component != ".." &&
                component.find_first_of("/\\") == std::string::npos && prefix.size() + component.size() < 8192);
        if (type == 9) {
            Require(directories.size() < 128);
            directories.push_back(component);
            prefix += component + "/";
            continue;
        }
        Storage::Entry entry{U64(p + 4), U64(p + 12), type == 14 ? U64(p + 20) : U64(p + 12), type == 14};
        Require(entry.offset >= headerSize && entry.offset <= uint64_t(indexStart) &&
                entry.storedSize <= uint64_t(indexStart) - entry.offset);
        Require(storage_->entries.emplace(prefix + component, entry).second);
    }
    Require(pos == indexSize && directories.empty());
}

Archive::~Archive() = default;

bool Archive::Read(const std::string &resource, size_t limit, std::vector<uint8_t> &data) {
    data.clear();
    auto it = storage_->entries.find(resource);
    if (it == storage_->entries.end())
        return false;
    const auto &entry = it->second;
    if (!entry.size || !entry.storedSize || entry.size > limit || entry.storedSize > limit ||
        entry.size > INT32_MAX || entry.storedSize > INT32_MAX)
        return false;
    storage_->input.clear();
    storage_->input.seekg(static_cast<std::streamoff>(entry.offset));
    std::vector<uint8_t> stored(static_cast<size_t>(entry.storedSize));
    if (!storage_->input.read(reinterpret_cast<char *>(stored.data()), stored.size()))
        return false;
    if (!entry.compressed) {
        data.swap(stored);
        return true;
    }
    std::vector<uint8_t> unpacked(static_cast<size_t>(entry.size));
    auto unpackedSize = static_cast<unsigned long>(unpacked.size());
    if (mz_uncompress(unpacked.data(), &unpackedSize, stored.data(), static_cast<unsigned long>(stored.size())) != 0 ||
        unpackedSize != unpacked.size())
        return false;
    data.swap(unpacked);
    return true;
}
} // namespace harken::clippackage
