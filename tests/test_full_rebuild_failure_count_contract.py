"""BUG-20261221-FULL-REBUILD-SLOW: a full rebuild's own read failures count on its
progress line ("fail: N"); before, only files skipped up front were counted, so a
rebuild over unreadable files showed fail: 0.

The runtime records and retains failures when the frame loop drains results.
This contract keeps the app's counting and completion UI wired to that runtime."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def test_worker_marks_full_rebuild_results():
    header = (ROOT / "src/AsyncWorker.h").read_text(encoding="utf-8")
    source = (ROOT / "src/AsyncWorker.cpp").read_text(encoding="utf-8")
    result = header.split("struct WaveformResult {", 1)[1].split("\n};", 1)[0]
    assert "bool fullRebuild = false;" in result
    assert "result.fullRebuild = req.fullRebuild;" in source


def test_failed_full_rebuild_result_reaches_the_completion_notice():
    main = "\n".join(
        (ROOT / "src" / name).read_text(encoding="utf-8")
        for name in ("main.cpp", "WaveformRebuildControl.cpp", "WaveformRebuildJobs.cpp")
    )
    task_ui = (ROOT / "src/LibraryTaskProgressUi.cpp").read_text(encoding="utf-8")
    frame = (ROOT / "src/AppFrameLoop.cpp").read_text(encoding="utf-8")
    recorder = main.split("void RecordWaveformRebuildFailure(", 1)[1].split("\n}", 1)[0]
    assert main.count("g_waveformRebuildRuntimeState.RecordFailure(") == 1
    assert "g_waveformRebuildRuntimeState.RecordFailure(state, result);" in recorder
    assert "if (!result.success && result.fullRebuild) RecordWaveformRebuildFailure(state, result);" in frame
    assert (
        "RecordWaveformRebuildFailure(state, res);\n"
        "                state.waveformFailed.insert(res.filePath);"
    ) in main
    assert main.count("g_waveformRebuildRuntimeState.Complete(state);") == 1
    assert "LibraryTaskKind::Waveform, Phase::Failed" in task_ui
    assert "const auto& [path, code] = failures[" in main


def test_rebuild_does_not_close_before_the_last_result_is_read():
    # The frame reads worker results before it pumps the rebuild. A file that
    # finished in between used to let the rebuild close with its result unread,
    # so the last failure never reached the count.
    jobs = (ROOT / "src/WaveformRebuildJobs.cpp").read_text(encoding="utf-8")
    assert (
        "(size_t)state.waveformWorker.pendingCount() +\n"
        "            (size_t)state.waveformWorker.undeliveredResultCount();"
    ) in jobs
    source = (ROOT / "src/AsyncWorker.cpp").read_text(encoding="utf-8")
    body = source.split("int WaveformWorker::undeliveredResultCount() const {", 1)[1].split("\n}", 1)[0]
    assert "m_resultQueue.size()" in body
