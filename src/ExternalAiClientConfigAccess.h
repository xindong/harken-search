#pragma once

#include "platform/filesystem.h"
#ifdef _WIN32
#include "platform/protected_config_file_win32.h"
#else
#include "platform/protected_config_file_posix.h"
#endif

#include <filesystem>
#include <string>
#include <string_view>

namespace HarkenSearch::ClientConfigAccess {

using Platform::FileSystem::ProtectedConfig::Access;
using Platform::FileSystem::ProtectedConfig::Inspect;
using Platform::FileSystem::ProtectedConfig::Publish;
using Platform::FileSystem::ProtectedConfig::SameAccess;
using Platform::FileSystem::ProtectedConfig::State;
using Platform::FileSystem::ProtectedConfig::WritePending;

struct Snapshot {
    Access access;
    State state = State::Unverifiable;
    std::string bytes;
};

inline bool ReadSnapshot(const std::filesystem::path& path, Snapshot& snapshot) {
    snapshot.state = Inspect(path, snapshot.access, &snapshot.bytes);
    return snapshot.state != State::Unverifiable;
}

inline bool BackupMatches(const Snapshot& source, const std::filesystem::path& backup) {
    Access copy;
    return source.state == State::Safe && Inspect(backup, copy) == State::Safe &&
        SameAccess(source.access, copy);
}

inline bool StillMatches(const std::filesystem::path& path, const Snapshot& source) {
    Snapshot current;
    return ReadSnapshot(path, current) && source.state == current.state &&
        (source.state == State::Missing ||
         (SameAccess(source.access, current.access) && source.bytes == current.bytes));
}

inline bool Write(const std::filesystem::path& target, const std::filesystem::path& pending,
                  std::string_view content, bool replace, const Snapshot* source = nullptr) {
    Access existing;
    const auto state = source ? source->state : Inspect(target, existing);
    if (state == State::Unverifiable || (!replace && state != State::Safe)) return false;
    if (source && replace && !StillMatches(target, *source)) return false;
    const auto* original = state == State::Safe ? (source ? &source->access : &existing) : nullptr;
    bool created = false;
    const bool written = WritePending(pending, content, original, created) &&
        (!source || !replace || StillMatches(target, *source)) &&
        Publish(pending, target, replace && state == State::Safe);
    if (created && !written) {
        Platform::FileSystem::RemoveFile(pending.u8string());
    }
    return written;
}

}
