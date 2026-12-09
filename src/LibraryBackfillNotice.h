#pragma once

#include "BackfillQueue.h"

#include <algorithm>

namespace aura::ui {

// Card BUG-20261208-BACKFILL-OVERLAY-COUNT:
// The library task overlay used to show the instantaneous in-flight count while
// the title only looked at queued kinds. Mixed cover/waveform work therefore
// showed a waveform derived number under a "covers" title. The notice keeps the
// title tied to the kinds that actually have queued or in-flight jobs and the
// number tied to the remaining work (queued + in-flight), which is monotonic
// once new enqueues stop.
enum class BackfillNoticeTitle {
    None = 0,
    Covers,
    Waveforms,
    Metadata,
    Assets,
};

struct BackfillNotice {
    bool visible = false;
    BackfillNoticeTitle title = BackfillNoticeTitle::None;
    int queued = 0;
    int inFlight = 0;
    int remaining = 0;
};

inline BackfillNotice BuildBackfillNotice(const BackfillQueue::Snapshot& snapshot) {
    BackfillNotice notice;
    const int coverKind = static_cast<int>(BackfillJobKind::CoverResolveAndThumb);
    const int waveformKind = static_cast<int>(BackfillJobKind::WaveformL1Overview);

    int active[kBackfillJobKindCount] = {0, 0, 0};
    for (int kind = 0; kind < kBackfillJobKindCount; ++kind) {
        const int queued = std::max(0, snapshot.byKind[kind]);
        const int inFlight = std::max(0, snapshot.inFlightByKind[kind]);
        active[kind] = queued + inFlight;
        notice.queued += queued;
        notice.inFlight += inFlight;
    }
    // The runtime queue is a bounded window (4096) over the durable pending
    // rows. Once the worker pool refills that window the queued counter jumps
    // upward even though no new work appeared, so the durable count is the
    // stable "remaining" number. Fall back to the runtime window while the
    // durable estimate is still unknown (-1 before the first refill).
    const int runtimeRemaining = notice.queued + notice.inFlight;
    const int durableRemaining = std::max(0, snapshot.pendingTableRows);
    notice.remaining = std::max(runtimeRemaining, durableRemaining);
    notice.visible = notice.remaining > 0;

    int activeKinds = 0;
    for (int kind = 0; kind < kBackfillJobKindCount; ++kind) {
        if (active[kind] > 0) ++activeKinds;
    }
    if (activeKinds <= 0) {
        notice.title = BackfillNoticeTitle::None;
    } else if (activeKinds > 1) {
        notice.title = BackfillNoticeTitle::Assets;
    } else if (active[coverKind] > 0) {
        notice.title = BackfillNoticeTitle::Covers;
    } else if (active[waveformKind] > 0) {
        notice.title = BackfillNoticeTitle::Waveforms;
    } else {
        notice.title = BackfillNoticeTitle::Metadata;
    }
    return notice;
}

}  // namespace aura::ui
