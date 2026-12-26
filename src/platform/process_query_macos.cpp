#include "process_query.h"
#include "system.h"

#include <algorithm>
#include <cerrno>
#include <libproc.h>
#include <unistd.h>

namespace Platform {
namespace {
// Existing settings store Windows image names. Only fold version suffixes
// for Steinberg hosts, never match a DAW's scanner or helper by substring.
std::string ImageKey(std::string name) {
    name.erase(0, name.find_last_of('/') + 1);
    for (char& c : name) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (name.size() >= 4 && (name.compare(name.size()-4, 4, ".exe") == 0 ||
                             name.compare(name.size()-4, 4, ".app") == 0)) name.resize(name.size()-4);
    if (name == "pro tools") return "protools";
    for (const std::string host : {"cubase", "nuendo"}) {
        if (name.compare(0, host.size(), host) == 0 &&
            name.find_first_not_of(" 0123456789.", host.size()) == std::string::npos) return host;
    }
    return name;
}

std::vector<uint32_t> Match(const std::string& key, int& error) {
    std::vector<uint32_t> found;
    if (key.empty()) return found;
    std::vector<pid_t> pids(512);
    int bytes;
    for (;;) {
        bytes = proc_listpids(PROC_UID_ONLY, getuid(), pids.data(), pids.size()*sizeof(pid_t));
        if (bytes <= 0) { error = errno ? errno : EIO; return {}; }
        if (static_cast<size_t>(bytes) < pids.size()*sizeof(pid_t)) break;
        pids.resize(pids.size()*2);
    }
    pids.resize(bytes/sizeof(pid_t));
    for (pid_t pid : pids) {
        if (pid <= 0) continue;
        auto path = ReadProcessImagePath(pid);
        if (path.status == ProcessImagePathStatus::Success && ImageKey(path.pathUtf8) == key)
            found.push_back(pid);
    }
    return found;
}
} // namespace

ProcessImagePathResult ReadProcessImagePath(uint32_t pid) {
    if (!pid || pid > INT32_MAX) return {ProcessImagePathStatus::InvalidArgument, {}, EINVAL};
    char path[PROC_PIDPATHINFO_MAXSIZE]{};
    if (proc_pidpath(pid, path, sizeof(path)) <= 0) {
        const int error = errno;
        return {error == ESRCH ? ProcessImagePathStatus::NotFound : ProcessImagePathStatus::QueryFailed,
                {}, static_cast<uint32_t>(error)};
    }
    return {ProcessImagePathStatus::Success, path, 0};
}

std::vector<uint32_t> FindProcessIdsByImageName(const std::string& imageName) {
    int error = 0;
    return Match(ImageKey(imageName), error);
}

ProcessImageLookupResult FindProcessByImageName(const std::string& name, const std::string& preferred) {
    if (ImageKey(name).empty()) return {ProcessImageLookupStatus::InvalidArgument, {}, EINVAL};
    int error = 0;
    const auto ids = Match(ImageKey(name), error);
    if (error) return {ProcessImageLookupStatus::QueryFailed, {}, static_cast<unsigned long>(error)};
    ProcessImageLookupResult result{ProcessImageLookupStatus::NotFound, {}, 0};
    for (auto pid : ids) {
        auto path = ReadProcessImagePath(pid);
        if (path.status != ProcessImagePathStatus::Success || ImageKey(path.pathUtf8) != ImageKey(name)) continue;
        if (result.executablePathUtf8.empty() || path.pathUtf8 == preferred)
            result = {ProcessImageLookupStatus::Found, path.pathUtf8, 0};
        if (path.pathUtf8 == preferred) break;
    }
    return result;
}

// Never terminate an unrelated application based on its display name.
ProcessTerminationResult TerminateProcessById(uint32_t, uint32_t, uint32_t) { return {}; }
} // namespace Platform
