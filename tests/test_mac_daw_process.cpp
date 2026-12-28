#include "platform/process_query.h"
#include "SettingsDawTargets.h"
#include "platform/system.h"
#include "platform/reaper_module_macos.h"
#include "ReaperBridgeVersion.h"
#include <algorithm>
#include <iostream>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc != 3 || std::string(argv[1]) != "--module" ||
        !Platform::MatchesReaperModule(argv[2], ARIS_REAPER_BRIDGE_VERSION_STRING,
                                       ARIS_REAPER_BRIDGE_MANIFEST)) return 10;
    using namespace harken::settings;
    for (const auto& preset : kSettingsDawPresets) {
        DawTarget target = preset.MakeTarget();
        if (IsMacReaperTarget(target) != (preset.id == "daw-reaper")) return 11;
        target.mode = DawSendMode::NamedPipe;
        if (IsMacReaperTarget(target) != (preset.id == "daw-reaper")) return 12;
    }
    std::cout << "PASS: legacy targets cannot masquerade as REAPER by changing send mode\n";
    auto portable = kSettingsDawPresets.front().MakeTarget();
    portable.name = "REAPER Portable";
    portable.enabled = true;
    if (!IsMacReaperTarget(portable)) return 13;
    portable.processName = "REAPER";
    const std::vector<DawTarget> migrated{kSettingsDawPresets[1].MakeTarget(), portable};
    if (FindSettingsDawTarget(migrated, kSettingsDawPresets.front()) != migrated.begin() + 1) return 14;
    portable.processName = "REAPERHelper";
    if (IsMacReaperTarget(portable)) return 15;
    std::cout << "PASS: custom name and host alias retained, helper rejected\n";
    const auto path = Platform::ReadProcessImagePath(getpid());
    if (path.status != Platform::ProcessImagePathStatus::Success) return 1;
    const auto ids = Platform::FindProcessIdsByImageName("testmacdawprocess");
    if (std::find(ids.begin(), ids.end(), getpid()) == ids.end()) return 2;
    const auto found = Platform::FindProcessByImageName("TestMacDawProcess.exe", path.pathUtf8);
    if (found.executablePathUtf8 != path.pathUtf8) return 3;
    if (!Platform::FindProcessIdsByImageName("").empty() ||
        !Platform::FindProcessIdsByImageName("TestMacDaw").empty()) return 4;
    if (Platform::MatchesReaperModule(path.pathUtf8, "bogus", "not a REAPER plugin")) return 9;
    std::cout << "PASS: bundled REAPER module accepted, non-module rejected\n";
    std::cout << "PASS: current process, path, legacy alias and exact matching\n";
}
