from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
ADAPTER_H = (ROOT / "src" / "PlaybackHistoryStateAdapter.h").read_text(
    encoding="utf-8"
)
ADAPTER_CPP = (ROOT / "src" / "PlaybackHistoryStateAdapter.cpp").read_text(
    encoding="utf-8"
)
WINDOWS_MAIN = (ROOT / "src" / "WindowsMain.cpp").read_text(encoding="utf-8")
FRAME_LOOP = (ROOT / "src" / "AppFrameLoop.cpp").read_text(encoding="utf-8")
MAC_HOST = (ROOT / "src" / "platform" / "macos_app_host.mm").read_text(encoding="utf-8")
RELINK = (ROOT / "src" / "RelinkWorkflow.cpp").read_text(encoding="utf-8")
CMAKE = (ROOT / "cmake" / "harken_search_behavior_tests.cmake").read_text(encoding="utf-8")


def _extract_if_block(source: str, condition_snippet: str) -> str:
    hit = source.find(condition_snippet)
    assert hit != -1, condition_snippet
    open_brace = source.find("{", hit)
    assert open_brace != -1
    depth = 0
    for index in range(open_brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[open_brace : index + 1]
    raise AssertionError("unbalanced block for " + condition_snippet)


def test_mark_file_played_does_not_write_play_stats_columns():
    assert "incrementPlayCount" not in ADAPTER_CPP
    assert "updateLastPlayed" not in ADAPTER_CPP
    mark_body = ADAPTER_CPP.split("void MarkFilePlayed(", 1)[1].split("{", 1)[1]
    mark_body = mark_body.split("bool IsFilePlayed", 1)[0]
    assert "incrementPlayCount" not in mark_body
    assert "updateLastPlayed" not in mark_body


def test_failed_load_never_records_play_stats_on_either_host():
    pump = _extract_if_block(FRAME_LOOP, "bool PumpAudioLoad(AppState& state)")
    assert "state.loadErrorToast.clear();" in pump
    assert "state.loadErrorToastUntil = 0.0;" in pump
    for host in (WINDOWS_MAIN, MAC_HOST):
        failure = _extract_if_block(host, "if (!harken::frame::PumpAudioLoad(state))")
        assert "aura::ui::PumpAudioLoadFailure(state);" in failure
        assert "RecordSuccessfulPlayStats(" not in failure
        assert "getLastLoadError()" not in host
    else_block = _extract_if_block(RELINK, "void PumpAudioLoadFailure(AppState& state)")
    assert "RecordSuccessfulPlayStats(" not in else_block
    assert "incrementPlayCount" not in else_block
    assert "updateLastPlayed" not in else_block


def test_failed_audition_preserves_inflight_targets_and_only_relinks_missing_paths():
    body = _extract_if_block(RELINK, "void PumpAudioLoadFailure(AppState& state)")
    assert body.count("getLastLoadError()") == 1
    read = body.index("state.audioEngine.getLastLoadError()")
    idle = body.index("if (loadErr.empty()) return;")
    path = body.index("failedPath = state.pendingAudioTargetPath")
    clear = body.index("state.clearPendingAudioTarget()")
    probe = body.index("!failedPath.empty()")
    assert read < idle < path < clear < probe
    assert "ProbePath(failedPath) == Platform::FileSystem::PathStatus::Missing" in " ".join(body.split())
    missing = _extract_if_block(body, "if (missingOnDisk)")
    assert "missingRecord.filePath = failedPath;" in missing
    assert "candidate.filePath == failedPath" in missing
    assert "missingRecord = candidate;" in missing
    assert "EvaluateRelinkForRecord(state, missingRecord);" in missing
    assert "loadErrorToast" not in missing
    other = _extract_if_block(body.split(missing, 1)[1], "else")
    assert "state.loadErrorToast = std::move(loadErr);" in other
    assert "state.loadErrorToastUntil = ImGui::GetTime() + 5.0;" in other


def test_docked_mac_waveform_keeps_load_feedback_visible_without_focus():
    main = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")
    toast = _extract_if_block(main, "if (showDockedWaveform && !state.loadErrorToast.empty()")
    assert "state.loadErrorToastUntil > ImGui::GetTime()" in main.split(
        "if (showDockedWaveform && !state.loadErrorToast.empty()", 1
    )[1].split("{", 1)[0]
    assert "ImGui::GetForegroundDrawList(viewport)" in toast
    assert "state.loadErrorToast.c_str()" in toast
    assert "draw->AddText(" in toast
    assert "ImGui::Begin(" not in toast


def test_play_stats_recorder_is_owned_by_playback_history_adapter():
    assert "struct PlayStatsEvent" in ADAPTER_H
    assert "struct PlayStatsGate" in ADAPTER_H
    assert "RecordSuccessfulPlayStats(" in ADAPTER_H
    assert "TestPlayStatsRecorder" in CMAKE
    assert "tests/test_play_stats_recorder.cpp" in CMAKE
    assert "tests/test_play_stats_recorder_boundary.py" in CMAKE


def test_both_hosts_use_the_same_successful_load_and_play_stats_path():
    for host in (WINDOWS_MAIN, MAC_HOST):
        assert host.count("harken::frame::PumpAudioLoad(state)") == 1
        assert "RecordSuccessfulPlayStats(" not in host
        assert "MarkStartedPlaybackPlayed(" not in host

    pump = _extract_if_block(FRAME_LOOP, "bool PumpAudioLoad(AppState& state)")
    pending = pump.index("if (!state.audioEngine.pumpLoadFileIfPending()) return false;")
    loaded = pump.index("OnAudioLoadPumped(state);")
    started = pump.index("state.audioEngine.playIfLoadReady();")
    marked = pump.index("aura::playback::MarkStartedPlaybackPlayed(")
    recorded = pump.index("RecordSuccessfulPlayStats(")
    assert pending < loaded < started < marked < recorded
    mark_call = pump[marked : pump.index(";", marked)]
    assert "state.audioEngine.isPlaying()" in mark_call
    assert "state.audioEngine.getLoadedFilePath()" in mark_call
    assert "state.currentFileId" in pump[started:marked]
    assert "state.audioEngine.isPlaying()" in pump[recorded:]
    assert "updateCachedCount(state.searchResults)" in pump[recorded:]
    assert FRAME_LOOP.count("RecordSuccessfulPlayStats(") == 1
    assert FRAME_LOOP.count("MarkStartedPlaybackPlayed(") == 1
    assert "RecordFilePlayed(state, path, id, false);" in ADAPTER_CPP
