#pragma once

// Stop → fade-out → real stop → cursor reset is a small state machine shared by
// AudioEngine::stop(), seekToPosition() and getPlaybackPosition(). Keeping the
// two decisions here makes the ordering testable without an audio device.

namespace AudioStopReset {

// While a fade-out stop is pending, no seek may clear the scheduled stop time:
// that would cancel the stop and bring the sound back (the seek(0) of the
// transport Stop shortcut, but equally a click on the waveform in the same
// ~12 ms window). The seek target is remembered and applied once the backend
// has really stopped.
inline bool ShouldDeferSeekWhileStopPending(bool stopPending, float /*normalizedPos*/) {
    return stopPending;
}

// Sentinel: no user seek was recorded during the pending stop (reset goes to 0).
constexpr unsigned long long kNoPendingSeekFrame = ~0ULL;

// Frame the cursor lands on when the pending stop completes.
inline unsigned long long ResolveStopResetFrame(unsigned long long pendingSeekFrame) {
    return pendingSeekFrame == kNoPendingSeekFrame ? 0ULL : pendingSeekFrame;
}

// play() while the stop's fade-out is still audible: the sound is still
// "playing" from the cursor the fade started at, so it must be restarted from
// the stop-reset frame with a fresh fade-in instead of continuing from the
// faded position (and with the fader left at the fade-out level).
inline bool ShouldRestartDuringFade(bool stopPending, bool backendPlaying) {
    return stopPending && backendPlaying;
}

// The cursor reset is only safe once the backend has actually stopped; while
// the fade is still running the sound keeps playing from its current cursor.
inline bool ShouldCompleteCursorReset(bool stopPending, bool backendPlaying) {
    return stopPending && !backendPlaying;
}

} // namespace AudioStopReset

