#pragma once
#include <string>

namespace Platform {
bool MatchesReaperModule(const std::string& path, const std::string& version, const std::string& manifest);
}
