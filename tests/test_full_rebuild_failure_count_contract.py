"""BUG-20261221-FULL-REBUILD-SLOW: a full rebuild's own read failures count on its
progress line ("fail: N"); before, only files skipped up front were counted, so a
rebuild over unreadable files showed fail: 0.

The counting sits in the app's frame loop, which has no unit seam; the real-app run
with injected read faults is in the card's evidence. This contract keeps the wiring."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]


def test_worker_marks_full_rebuild_results():
    header = (ROOT / "src/AsyncWorker.h").read_text(encoding="utf-8")
    source = (ROOT / "src/AsyncWorker.cpp").read_text(encoding="utf-8")
    result = header.split("struct WaveformResult {", 1)[1].split("\n};", 1)[0]
    assert "bool fullRebuild = false;" in result
    assert "result.fullRebuild = req.fullRebuild;" in source


def test_failed_full_rebuild_result_counts_once_and_not_when_cancelled():
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    match = re.search(
        r"if \(res\.fullRebuild && state\.waveformRebuildActive && state\.waveformRebuildFullMode &&\s*"
        r"res\.errorCode != \"cancelled\"\) \{\s*\+\+state\.waveformRebuildFailed;\s*\}\s*"
        r"state\.waveformFailed\.insert\(res\.filePath\);",
        main,
    )
    assert match, "failed full-rebuild results must add to waveformRebuildFailed before being recorded"
    assert main.count("++state.waveformRebuildFailed;") == 1


def test_rebuild_does_not_close_before_the_last_result_is_read():
    # The frame reads worker results before it pumps the rebuild. A file that
    # finished in between used to let the rebuild close with its result unread,
    # so the last failure never reached the count.
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    assert (
        "(size_t)state.waveformWorker.pendingCount() +\n"
        "            (size_t)state.waveformWorker.undeliveredResultCount();"
    ) in main
    source = (ROOT / "src/AsyncWorker.cpp").read_text(encoding="utf-8")
    body = source.split("int WaveformWorker::undeliveredResultCount() const {", 1)[1].split("\n}", 1)[0]
    assert "m_resultQueue.size()" in body
