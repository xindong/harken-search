from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
ADAPTER_H = (ROOT / "src" / "PlaybackHistoryStateAdapter.h").read_text(
    encoding="utf-8"
)
ADAPTER_CPP = (ROOT / "src" / "PlaybackHistoryStateAdapter.cpp").read_text(
    encoding="utf-8"
)
WINDOWS_MAIN = (ROOT / "src" / "WindowsMain.cpp").read_text(encoding="utf-8")
MAC_HOST = (ROOT / "src" / "platform" / "macos_app_host.mm").read_text(encoding="utf-8")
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


def test_successful_pump_play_path_records_play_stats_after_play_if_load_ready():
    pump_block = _extract_if_block(
        WINDOWS_MAIN, "state.audioEngine.pumpLoadFileIfPending()"
    )
    play_pos = pump_block.find("state.audioEngine.playIfLoadReady();")
    record_pos = pump_block.find("RecordSuccessfulPlayStats(")
    assert play_pos != -1
    assert record_pos != -1
    assert play_pos < record_pos
    else_block = _extract_if_block(
        WINDOWS_MAIN, "std::string loadErr = state.audioEngine.getLastLoadError();"
    )
    assert "RecordSuccessfulPlayStats(" not in else_block
    assert "incrementPlayCount" not in else_block
    assert "updateLastPlayed" not in else_block


def test_play_stats_recorder_is_owned_by_playback_history_adapter():
    assert "struct PlayStatsEvent" in ADAPTER_H
    assert "struct PlayStatsGate" in ADAPTER_H
    assert "RecordSuccessfulPlayStats(" in ADAPTER_H
    assert "TestPlayStatsRecorder" in CMAKE
    assert "tests/test_play_stats_recorder.cpp" in CMAKE
    assert "tests/test_play_stats_recorder_boundary.py" in CMAKE


def test_mac_host_records_play_stats_only_after_playback_starts():
    pump_block = _extract_if_block(MAC_HOST, "state.audioEngine.pumpLoadFileIfPending()")
    play_pos = pump_block.index("state.audioEngine.playIfLoadReady();")
    record_pos = pump_block.index("RecordSuccessfulPlayStats(")
    assert play_pos < record_pos
    assert "state.audioEngine.isPlaying()" in pump_block[record_pos:]
    assert MAC_HOST.count("RecordSuccessfulPlayStats(") == 1

def test_mac_host_records_once_only_after_a_new_audition_starts():
    frame = _extract_if_block(MAC_HOST, "- (void)renderFrame")
    pump = _extract_if_block(frame, "state.audioEngine.pumpLoadFileIfPending()")
    loaded = pump.index("OnAudioLoadPumped(state);")
    started = pump.index("state.audioEngine.playIfLoadReady();")
    assert "RecordSuccessfulPlayStats(" in pump
    recorded = pump.index("RecordSuccessfulPlayStats(")
    assert loaded < started < recorded
    assert "state.currentFileId" in pump[started:recorded]
    assert "state.audioEngine.isPlaying()" in pump[recorded:]
    assert MAC_HOST.count("RecordSuccessfulPlayStats(") == 1
    assert "updateCachedCount(state.searchResults)" in pump[recorded:]


def test_both_hosts_mark_started_playback_as_played_in_the_load_pump():
    # BUG-20261222-MAC-PLAYED-NAME-NOT-MARKED: the list's played colour reads
    # playedFiles, so every load that starts playback must mark it, not only
    # the click handler's PlaybackAction::Play branch.
    for name, source in (("WindowsMain.cpp", WINDOWS_MAIN), ("macos_app_host.mm", MAC_HOST)):
        pump = _extract_if_block(source, "state.audioEngine.pumpLoadFileIfPending()")
        started = pump.index("state.audioEngine.playIfLoadReady();")
        marked = pump.index("aura::playback::MarkStartedPlaybackPlayed(")
        assert started < marked, name
        call = pump[marked : pump.index(";", marked)]
        assert "state.audioEngine.isPlaying()" in call, name
        assert "state.audioEngine.getLoadedFilePath()" in call, name
        assert source.count("MarkStartedPlaybackPlayed(") == 1, name
    assert "RecordFilePlayed(state, path, id, false);" in ADAPTER_CPP
