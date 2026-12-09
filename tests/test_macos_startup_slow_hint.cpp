#include "platform/macos_startup_progress.h"

#include <chrono>
#include <cstdio>

int main() {
    using Platform::MacOS::StartupProgress;
    using namespace std::chrono_literals;

    const auto start = StartupProgress::Clock::time_point{};
    StartupProgress progress;
    const auto check = [](bool condition, const char* name) {
        std::printf("%s: %s\n", name, condition ? "PASS" : "FAIL");
        return condition;
    };

    bool ok = check(!progress.showSlowHint(start + 10s), "Inactive never shows a hint");
    progress.start(start);
    progress.presented(start + 1s);
    ok &= check(!progress.showSlowHint(start + 4999ms), "No hint before five seconds");
    ok &= check(progress.showSlowHint(start + 5s), "Hint appears at exactly five seconds");
    progress.presented(start + 6s);
    ok &= check(progress.showSlowHint(start + 6s), "Redraw keeps the current phase timer");
    progress.advance(start + 6s);
    ok &= check(!progress.showSlowHint(start + 6s), "Phase change clears the hint immediately");
    ok &= check(!progress.showSlowHint(start + 10999ms), "New phase has a fresh timeout");
    ok &= check(progress.showSlowHint(start + 11s), "Next slow phase shows the hint");

    while (progress.phase() != StartupProgress::Phase::WarmCovers) progress.advance(start + 12s);
    ok &= check(progress.showSlowHint(start + 17s), "Warm covers can show a hint");
    ok &= check(!progress.finishWarmup(false, false, start + 17s), "Unsettled warmup keeps the phase");
    ok &= check(progress.showSlowHint(start + 17s), "Unsettled warmup keeps the hint");
    ok &= check(progress.finishWarmup(true, false, start + 18s), "Settled warmup enters ready");
    ok &= check(!progress.showSlowHint(start + 24s), "Ready does not show a hint");
    progress.cancel();
    ok &= check(!progress.showSlowHint(start + 24s), "Cancel clears the hint");
    progress.start(start + 25s);
    ok &= check(!progress.showSlowHint(start + 25s), "Restart starts a fresh timer");
    return ok ? 0 : 1;
}
