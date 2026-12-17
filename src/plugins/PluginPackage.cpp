#include "plugins/PluginPackage.h"

#include "ed25519/tweetnacl.h"
#include "platform/file_hash.h"
#include "platform/filesystem.h"
#include "platform/miniz_archive_reader.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <unordered_map>

namespace harken::plugins {
namespace {

namespace files = Platform::FileSystem;

constexpr char kManifest[] = "plugin.json";
constexpr char kListing[] = "files.json";
constexpr char kSignature[] = "files.json.sig";
constexpr std::uint64_t kMaxTextBytes = 256 * 1024;

std::optional<std::string> ReadText(const std::string& path) {
    return files::ReadBinaryFileIfSizeAtMost(std::filesystem::u8path(path), kMaxTextBytes);
}

struct Output {
    std::string bytes;
    std::uint64_t limit = 0;
};

std::size_t ReadPackage(void* opaque, mz_uint64 offset, void* buffer, std::size_t size) {
    const auto& bytes = *static_cast<const std::string*>(opaque);
    if (offset >= bytes.size()) return 0;
    const auto count = static_cast<std::size_t>(std::min<mz_uint64>(size, bytes.size() - offset));
    std::memcpy(buffer, bytes.data() + offset, count);
    return count;
}

std::size_t Append(void* opaque, mz_uint64, const void* data, std::size_t size) {
    auto& output = *static_cast<Output*>(opaque);
    if (size > output.limit - output.bytes.size()) return 0;
    output.bytes.append(static_cast<const char*>(data), size);
    return size;
}

std::optional<std::string> Extract(mz_zip_archive& zip, const char* name, std::uint64_t limit) {
    Output output;
    output.limit = limit;
    if (!mz_zip_reader_extract_file_to_callback(&zip, name, Append, &output, 0)) return std::nullopt;
    return std::move(output.bytes);
}

bool Write(const std::string& folder, const std::string& name, const std::string& bytes) {
    const auto path = folder + "/" + name;
    files::StreamWriter file;
    return files::EnsureDirectoryExists(path.substr(0, path.rfind('/'))) &&
           file.Open(path, false, true) && file.Write(bytes) && file.CloseChecked();
}

std::optional<std::vector<unsigned char>> Bytes(std::string_view hex, std::size_t count) {
    const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    if (hex.size() != count * 2) return std::nullopt;
    std::vector<unsigned char> bytes(count);
    for (std::size_t index = 0; index < count; ++index) {
        const int high = digit(hex[index * 2]), low = digit(hex[index * 2 + 1]);
        if (high < 0 || low < 0) return std::nullopt;
        bytes[index] = static_cast<unsigned char>(high << 4 | low);
    }
    return bytes;
}

bool SignedBy(std::string_view keyHex, std::string_view signatureHex, const std::string& message) {
    while (!signatureHex.empty() && (signatureHex.back() == '\n' || signatureHex.back() == '\r')) signatureHex.remove_suffix(1);
    const auto key = Bytes(keyHex, crypto_sign_PUBLICKEYBYTES);
    auto signedMessage = Bytes(signatureHex, crypto_sign_BYTES);
    if (!key || !signedMessage) return false;
    signedMessage->insert(signedMessage->end(), message.begin(), message.end());
    std::vector<unsigned char> opened(signedMessage->size());
    unsigned long long length = 0;
    return crypto_sign_open(opened.data(), &length, signedMessage->data(), signedMessage->size(), key->data()) == 0;
}

// Exactly the listed files are there, unchanged, and nothing else.
bool MatchesListing(const std::string& folder, const std::vector<ListedFile>& listing) {
    std::unordered_map<std::string, const ListedFile*> expected;
    for (const auto& file : listing) expected.emplace(file.path, &file);

    files::DirectoryIterator entries;
    if (!entries.Open(folder, true, false)) return false;
    files::DirectoryEntry entry;
    std::size_t matched = 0;
    for (;;) {
        const auto status = entries.Next(entry);
        if (status == files::DirectoryReadStatus::End) return matched == listing.size();
        if (status == files::DirectoryReadStatus::Error) return false;
        if (entry.isDirectory) {
            if (!files::IsDirectoryNoFollow(entry.pathUtf8)) return false;
            continue;
        }
        auto name = entry.pathUtf8.substr(folder.size() + 1);
        std::replace(name.begin(), name.end(), '\\', '/');
        if (files::QueryFilePathKind(entry.pathUtf8, files::PathLinkMode::NoFollow) != files::FilePathKind::RegularFile) return false;
        if (name == kListing || name == kSignature) continue;
        const auto file = expected.find(name);
        if (file == expected.end() || entry.fileSize != file->second->size) return false;
        const auto hash = Platform::Crypto::ComputeSha256File(entry.pathUtf8);
        if (hash.status != Platform::Crypto::FileHashStatus::Success || hash.hexDigest != file->second->sha256) return false;
        ++matched;
    }
}

}

// Takes out only what files.json lists, so nothing else in the zip can reach the disk.
bool Unpack(const std::string& package, const std::string& folder) {
    auto bytes = files::ReadBinaryFileIfSizeAtMost(std::filesystem::u8path(package), kMaxPluginBytes);
    if (!bytes) return false;
    mz_zip_archive zip{};
    zip.m_pRead = ReadPackage;
    zip.m_pIO_opaque = &*bytes;
    if (!mz_zip_reader_init(&zip, bytes->size(), 0)) return false;
    const bool unpacked = [&] {
        const auto listing = Extract(zip, kListing, kMaxTextBytes);
        const auto list = listing ? ParseFileList(*listing) : std::nullopt;
        if (!list || !Write(folder, kListing, *listing)) return false;
        if (const auto signature = Extract(zip, kSignature, kMaxTextBytes))
            if (!Write(folder, kSignature, *signature)) return false;
        for (const auto& file : *list) {
            const auto content = Extract(zip, file.path.c_str(), file.size);
            if (!content || !Write(folder, file.path, *content)) return false;
        }
        return true;
    }();
    mz_zip_reader_end(&zip);
    return unpacked;
}

Checked CheckFolder(const std::string& folder, const Trust& trust) {
    Checked result;
    const auto manifest = ReadText(folder + "/" + kManifest);
    const auto parsed = manifest ? ParseManifest(*manifest) : std::nullopt;
    if (parsed) result.manifest = *parsed;

    const auto listing = ReadText(folder + "/" + kListing);
    const auto list = listing ? ParseFileList(*listing) : std::nullopt;
    const auto listed = [&](const std::string& path) {
        return std::any_of(list->begin(), list->end(), [&](const ListedFile& file) { return file.path == path; });
    };
    if (!parsed || !list || !listed(kManifest) || (!parsed->library.empty() && !listed(parsed->library)) ||
        !MatchesListing(folder, *list)) return result;
    result.fingerprint = Platform::Crypto::ComputeSha256File(folder + "/" + kListing).hexDigest.substr(0, 8);
    if (result.fingerprint.size() != 8) return result;

    if (!trust.publicKeyHex.empty()) {
        const auto signature = ReadText(folder + "/" + kSignature);
        if (!signature) {
            result.problem = Problem::NotSigned;
            return result;
        }
        if (!SignedBy(trust.publicKeyHex, *signature, *listing)) return result;
    }
    result.problem = Problem::None;
    return result;
}

}
