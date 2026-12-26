#pragma once
#include "process_launch.h"
#include <string>
#include <vector>

namespace Platform {
ProcessLaunchResult StartDawHelper(const std::string& path, const std::vector<std::string>& args);
ProcessRunResult RunDawHelper(const std::string& path, const std::vector<std::string>& args,
                              uint32_t timeoutMs);
bool MatchesReaperModule(const std::string& path, const std::string& version, const std::string& manifest);
std::string DawExecutablePath(const std::string& bundleOrExecutable);
}
