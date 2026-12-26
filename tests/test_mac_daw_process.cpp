#include "platform/process_query.h"
#include "platform/system.h"
#include "platform/daw_helper_macos.h"
#include "ReaperBridgeVersion.h"
#include <algorithm>
#include <iostream>
#include <unistd.h>

int main(int argc, char** argv) {
    if (argc == 2) return std::string(argv[1]) == "中文 path ' $HOME" ? 23 : 24;
    if (argc != 3 || std::string(argv[1]) != "--module" ||
        !Platform::MatchesReaperModule(argv[2], ARIS_REAPER_BRIDGE_VERSION_STRING,
                                       ARIS_REAPER_BRIDGE_MANIFEST)) return 10;
    const auto path = Platform::ReadProcessImagePath(getpid());
    if (path.status != Platform::ProcessImagePathStatus::Success) return 1;
    const auto ids = Platform::FindProcessIdsByImageName("testmacdawprocess");
    if (std::find(ids.begin(), ids.end(), getpid()) == ids.end()) return 2;
    const auto found = Platform::FindProcessByImageName("TestMacDawProcess.exe", path.pathUtf8);
    if (found.executablePathUtf8 != path.pathUtf8) return 3;
    if (!Platform::FindProcessIdsByImageName("").empty() ||
        !Platform::FindProcessIdsByImageName("TestMacDaw").empty()) return 4;
    using Platform::ProcessRunStatus;
    const auto child = Platform::RunDawHelper(path.pathUtf8, {"中文 path ' $HOME"}, 5000);
    if (child.status != ProcessRunStatus::Completed || child.exitCode != 23) return 5;
    if (Platform::RunDawHelper("relative", {}, 1).status != ProcessRunStatus::LaunchFailed) return 6;
    if (Platform::RunDawHelper("/bin/sleep", {"5"}, 40).status != ProcessRunStatus::TimedOut) return 7;
    if (Platform::DawExecutablePath("/invalid/Unknown.app") != "") return 8;
    if (Platform::MatchesReaperModule(path.pathUtf8, "bogus", "not a REAPER plugin")) return 9;
    std::cout << "PASS: literal UTF-8 arguments, launch failure, timeout and invalid app\n";
    std::cout << "PASS: current process, path, legacy alias and exact matching\n";
}
