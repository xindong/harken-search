#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace Platform::FileSystem::ProtectedConfig {

enum class State { Missing, Safe, Unverifiable };

struct Access {
    Access();
    ~Access();
    Access(const Access&) = delete;
    Access& operator=(const Access&) = delete;

    struct Detail;
    std::unique_ptr<Detail> detail;
};

State Inspect(const std::filesystem::path& path, Access& access, std::string* bytes = nullptr);
bool SameAccess(const Access& source, const Access& copy);
bool WritePending(const std::filesystem::path& path, std::string_view content,
                  const Access* original, bool& created);
bool Publish(const std::filesystem::path& pending, const std::filesystem::path& target, bool replace);

}
