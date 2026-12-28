#pragma once

#include "platform/process_launch.h"
#include <filesystem>
#include <string>
#include <vector>

namespace Platform::ReaperMac {
std::filesystem::path ResolveExecutable(const std::filesystem::path& configured);
std::filesystem::path ResourceDirectory();
enum class SendStatus { Sent, Offline, Unconfirmed, Failed };
SendStatus SendProjects(const std::vector<std::string>& paths, std::string& detail,
                        const std::filesystem::path& resourceDirectory);
ProcessRunResult RunRender(const std::filesystem::path& executable, const std::filesystem::path& job);
} // namespace Platform::ReaperMac
