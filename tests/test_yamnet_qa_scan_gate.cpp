#include "YamnetQaScanGate.h"

#include <cstdlib>
#include <iostream>

static void Check(bool passed, const char* description) {
    if (!passed) {
        std::cerr << description << '\n';
        std::exit(1);
    }
}

int main() {
    using Phase = YamnetQaScanGate::Phase;
    YamnetQaScanGate gate;
    Check(!gate.Enabled() && gate.CurrentPhase() == Phase::Idle, "starts off and idle");
    Check(!gate.TryStart("library.db"), "off gate must not start an analysis");
    gate.SetEnabled(true);
    Check(gate.CurrentPhase() == Phase::Idle, "enabling must not start an analysis");
    Check(!gate.TryStart(""), "an isolated library is required");
    Check(gate.TryStart("library.db"), "enabled scan can start");
    Check(!gate.TryStart("library.db"), "only one model task can own the gate");
    Check(gate.SetPaused(true) && !gate.CanProcess(), "pause stops processing");
    gate.SetForegroundBusy(true);
    Check(gate.SetPaused(false) && !gate.CanProcess(), "resume honors foreground work");
    gate.SetForegroundBusy(false);
    Check(gate.CanProcess(), "idle foreground permits processing");
    gate.ObserveLibrary("other.db");
    Check(gate.Cancelled() && !gate.CanProcess(), "switch prevents old task writes");
    Check(!gate.TryStart("other.db"), "cancelled worker retains ownership until cleanup");
    gate.Finish(Phase::Completed);
    Check(gate.CurrentPhase() == Phase::Cancelled, "cancel cannot report a completed scan");
    Check(!gate.Enabled(), "a different library starts disabled");
    gate.SetEnabled(true);
    Check(gate.TryStart("other.db"), "can explicitly start in the other library");
    gate.SetEnabled(false);
    Check(gate.Cancelled() && !gate.CanProcess(), "disable prevents writes");
    gate.Finish(Phase::Failed);
    Check(!gate.TryStart("other.db"), "disable does not persist across new runs");
    gate.SetEnabled(true);
    Check(gate.TryStart("other.db"), "enabled gate can start after resource release");
    gate.Finish(Phase::Completed);
    Check(gate.CurrentPhase() == Phase::Completed, "successful worker signals completion");
    std::cout << "YAMNet QA scan gate checks passed\n";
}
