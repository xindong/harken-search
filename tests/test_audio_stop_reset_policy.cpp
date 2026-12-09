#include "AudioStopResetPolicy.h"

#include <iostream>

namespace {
int g_failures = 0;

void Check(bool condition, const char* message) {
    if (condition) return;
    std::cerr << "FAIL: " << message << '\n';
    ++g_failures;
}
} // namespace

int main() {
    using namespace AudioStopReset;

    Check(ShouldDeferSeekWhileStopPending(true, 0.0f),
          "seek(0) after a scheduled fade stop must not clear the stop time");
    Check(!ShouldDeferSeekWhileStopPending(false, 0.0f),
          "a plain seek(0) without a pending stop is still honoured");
    Check(ShouldDeferSeekWhileStopPending(true, 0.25f),
          "a user seek inside the fade window must not cancel the scheduled stop");
    Check(!ShouldDeferSeekWhileStopPending(false, 0.25f),
          "a plain seek without a pending stop is still honoured");

    Check(ShouldCompleteCursorReset(true, false),
          "pending stop resets the cursor once the backend is not playing");
    Check(!ShouldCompleteCursorReset(true, true),
          "the cursor stays put while the fade is still audible");
    Check(!ShouldCompleteCursorReset(false, false),
          "no reset is done when no stop is pending");

    Check(ResolveStopResetFrame(kNoPendingSeekFrame) == 0ULL,
          "with no recorded seek the stop resets the cursor to 0");
    Check(ResolveStopResetFrame(4800ULL) == 4800ULL,
          "a seek recorded inside the fade window is where the cursor lands");
    Check(ResolveStopResetFrame(0ULL) == 0ULL, "a recorded seek to frame 0 stays 0");

    Check(ShouldRestartDuringFade(true, true),
          "play() inside the fade window restarts instead of resuming the faded position");
    Check(!ShouldRestartDuringFade(true, false),
          "play() after the backend stopped is the ordinary idle reset path");
    Check(!ShouldRestartDuringFade(false, true),
          "play() with no pending stop never restarts the cursor");

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All audio stop/reset ordering checks passed\n";
    return 0;
}

