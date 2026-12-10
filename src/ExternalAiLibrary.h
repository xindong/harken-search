#pragma once

#include "nlohmann_json.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace HarkenSearch {

class ExternalAiAuthorization;

class ExternalAiLibrary final {
public:
    ExternalAiLibrary();
    ~ExternalAiLibrary();
    ExternalAiLibrary(const ExternalAiLibrary&) = delete;
    ExternalAiLibrary& operator=(const ExternalAiLibrary&) = delete;

    bool Open(const std::string& databasePath, const std::string& libraryRoot, std::string& error);
    nlohmann::json SearchAudio(const std::string& query, int limit, int offset = 0,
        const ExternalAiAuthorization* authorization = nullptr, std::string_view libraryId = {});
    nlohmann::json FindFolders(const std::string& query, int limit, int offset = 0,
        const ExternalAiAuthorization* authorization = nullptr, std::string_view libraryId = {});
    nlohmann::json FindSimilar(std::int64_t referenceId, int limit, int offset = 0,
        const ExternalAiAuthorization* authorization = nullptr, std::string_view libraryId = {});
    nlohmann::json GetMetadata(std::int64_t fileId,
        const ExternalAiAuthorization* authorization = nullptr, std::string_view libraryId = {});
    bool ApplyMetadata(std::int64_t fileId, const nlohmann::json& fields, std::string& error,
        const ExternalAiAuthorization* authorization = nullptr, std::string_view libraryId = {});

    // Resolves a file ID to a path inside an enabled authorized root. Without an
    // authorization document it stays relative to the launch root. absolutePath,
    // when supplied, receives the stored file path so a later grant check does
    // not rebuild it from the launch root.
    bool RelativePath(std::int64_t fileId, std::string& relativePath,
        const ExternalAiAuthorization* authorization = nullptr, std::string_view libraryId = {},
        std::string* absolutePath = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> implementation_;
};

}
