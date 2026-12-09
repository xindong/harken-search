// Card BUG-20261208-BACKFILL-OVERLAY-COUNT: the library task overlay title and
// the remaining number must follow the actual queued + in-flight kinds.
#include "LibraryBackfillNotice.h"

#include <cstdio>

namespace {

int g_failed = 0;

void check(bool condition, const char* label) {
    std::printf("%s: %s\n", condition ? "PASS" : "FAIL", label);
    if (!condition) ++g_failed;
}

aura::BackfillQueue::Snapshot makeSnapshot(int coverQueued, int coverInFlight,
                                           int waveformQueued, int waveformInFlight,
                                           int metadataQueued = 0, int metadataInFlight = 0) {
    aura::BackfillQueue::Snapshot snapshot{};
    snapshot.byKind[static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb)] = coverQueued;
    snapshot.byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] = waveformQueued;
    snapshot.byKind[static_cast<int>(aura::BackfillJobKind::MetadataRefresh)] = metadataQueued;
    snapshot.inFlightByKind[static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb)] = coverInFlight;
    snapshot.inFlightByKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] = waveformInFlight;
    snapshot.inFlightByKind[static_cast<int>(aura::BackfillJobKind::MetadataRefresh)] = metadataInFlight;
    snapshot.inFlight = coverInFlight + waveformInFlight + metadataInFlight;
    return snapshot;
}

}  // namespace

int main() {
    using aura::ui::BackfillNoticeTitle;

    {
        const auto notice = aura::ui::BuildBackfillNotice(makeSnapshot(0, 0, 0, 0));
        check(!notice.visible, "empty queue hides the notice");
        check(notice.remaining == 0, "empty queue has zero remaining");
        check(notice.title == BackfillNoticeTitle::None, "empty queue has no title");
    }
    {
        const auto notice = aura::ui::BuildBackfillNotice(makeSnapshot(12, 0, 0, 0));
        check(notice.visible, "queued covers keep the notice visible");
        check(notice.title == BackfillNoticeTitle::Covers, "queued covers title");
        check(notice.remaining == 12, "queued covers remaining");
    }
    {
        // Waveform work only in flight (covers already drained): the title must
        // follow the in-flight kind instead of reporting "covers".
        const auto notice = aura::ui::BuildBackfillNotice(makeSnapshot(0, 0, 0, 7));
        check(notice.visible, "in-flight waveforms keep the notice visible");
        check(notice.title == BackfillNoticeTitle::Waveforms, "in-flight waveforms title");
        check(notice.remaining == 7, "in-flight waveforms count as remaining");
    }
    {
        const auto notice = aura::ui::BuildBackfillNotice(makeSnapshot(0, 0, 0, 0, 0, 3));
        check(notice.title == BackfillNoticeTitle::Metadata, "in-flight metadata title");
        check(notice.remaining == 3, "in-flight metadata remaining");
    }
    {
        // The bug scene: waveform jobs are executing while cover jobs wait.
        const auto notice = aura::ui::BuildBackfillNotice(makeSnapshot(477, 0, 0, 6));
        check(notice.title == BackfillNoticeTitle::Assets, "mixed kinds use the combined title");
        check(notice.remaining == 483, "remaining counts queued covers plus in-flight waveforms");
        check(notice.inFlight == 6, "in-flight is reported separately");
    }
    {
        const auto notice = aura::ui::BuildBackfillNotice(makeSnapshot(4, 2, 3, 5, 1, 1));
        check(notice.title == BackfillNoticeTitle::Assets, "three active kinds use the combined title");
        check(notice.remaining == 16, "remaining sums every queued and in-flight kind");
    }
    {
        // The worker pool refills the bounded runtime window from the durable
        // table; the displayed number must be the durable remaining instead of
        // jumping when a refill widens the window.
        auto snapshot = makeSnapshot(120, 2, 0, 0);
        snapshot.pendingTableRows = 900;
        const auto notice = aura::ui::BuildBackfillNotice(snapshot);
        check(notice.remaining == 900,
              "durable pending rows define the remaining number while refills run");
        snapshot.pendingTableRows = -1;
        const auto unknown = aura::ui::BuildBackfillNotice(snapshot);
        check(unknown.remaining == 122,
              "unknown durable estimate falls back to the runtime queue");
    }
    {
        auto snapshot = makeSnapshot(5, 5, 0, 0);
        snapshot.byKind[0] = -3;  // defensive: never trust negative counters
        const auto notice = aura::ui::BuildBackfillNotice(snapshot);
        check(notice.queued >= 0 && notice.remaining >= notice.inFlight,
              "negative queued counters are clamped");
    }

    if (g_failed == 0) {
        std::printf("All backfill notice checks passed.\n");
        return 0;
    }
    std::printf("%d backfill notice checks failed.\n", g_failed);
    return 1;
}
