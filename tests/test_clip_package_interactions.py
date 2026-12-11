from pathlib import Path
import re


ROOT = Path(__file__).resolve().parents[1]
TRACK_VIEW = (ROOT / "src/clippackage/TrackView.cpp").read_text(encoding="utf-8")
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")


def test_main_audio_lists_keep_drag_inside_app_for_track_drops():
    assert MAIN.count("dragDist > 10.0f && !KeepAudioRowDragInApplication(state)") == 2
    assert 'ImGui::SetDragDropPayload("AUDIO_FILES"' in MAIN
    assert "ImGui::SetDragDropPayload(harken::clippackage::kBrowserAudioPathPayload" in MAIN
    assert "data->IsDataType(kBrowserAudioPathPayload)" in TRACK_VIEW
    assert "QueueDraftDrop(state, workbench, std::move(dropped), dropTime, dropTrack)" in TRACK_VIEW


def test_main_waveform_can_drag_to_workbench_without_scrubbing_during_drag():
    wave = MAIN.split('snprintf(hbId, sizeof(hbId), "##WHB_', 1)[1].split("// --- 3-level gray system", 1)[0]
    assert "state.panelClipTracks.visible" in wave
    assert "mouseY < cellMin.y - dragThreshold" in wave
    assert "mouseY > cellMin.y + cellH + dragThreshold" in wave
    assert 'ImGui::SetDragDropPayload("AUDIO_FILES", &record.id, sizeof(record.id), ImGuiCond_Once)' in wave
    assert wave.index("ImGui::BeginDragDropSource()") < wave.index("else if (waveActive || ImGui::IsItemClicked())")


def test_draft_track_controls_get_pointer_before_the_row_background():
    rail = TRACK_VIEW.split("// Track headers, frozen at the left.", 1)[1].split("const ImRect trackHeader", 1)[0]
    background = rail.index('ImGui::InvisibleButton("##track-row"')
    for control in ('DraftTrackToggle("M"', 'DraftTrackToggle("S"', 'DraftTitleIcon("fold"', 'DraftTitleIcon("track-more"'):
        assert rail.index(control) < background


def test_export_rate_is_shared_and_summary_is_hidden():
    dialog = TRACK_VIEW.split("void DrawDraftExport(", 1)[1].split("void DraftFollowEdit", 1)[0]
    assert dialog.count('ImGui::BeginCombo("##draft-sample-rate"') == 1
    assert "if (!workbench.reaperTarget)" not in dialog
    assert "ExportRow(" not in dialog


def test_workbench_playlist_loads_off_thread_and_reuses_filtered_rows():
    loader = TRACK_VIEW.split("void EnsureDraftPlaylistFiles", 1)[1].split("void DrawLeftChevron", 1)[0]
    assert loader.index("std::launch::async") < loader.index("database.getPlaylistFiles(")
    assert loader.index("std::future_status::ready") < loader.index("libraryFilesJob.get()")
    panel = TRACK_VIEW.split("void DrawDraftLibrary", 1)[1].split("PressedDraftAction", 1)[0]
    assert "FilterDraftPlaylistFiles(workbench)" in panel
    assert "for (const auto& record : workbench.libraryFiles)" not in panel


def test_drop_probes_sources_off_thread_and_rejects_stale_results():
    queue = TRACK_VIEW.split("void QueueDraftDrop", 1)[1].split("void PollDraftDrop", 1)[0]
    assert queue.index("std::launch::async") < queue.index("ProbeDraftRecords(")
    poll = TRACK_VIEW.split("void PollDraftDrop", 1)[1].split("DraftTime SnapDraftTime", 1)[0]
    assert poll.index("std::future_status::ready") < poll.index("dropJob.get()")
    assert poll.index("workbench.editor.Revision()") < poll.index("ApplyDraftSources(")


def test_delete_key_respects_timeline_selection_and_track_confirmation():
    assert "SelectDraftTrack(workbench, index)" in TRACK_VIEW
    assert "SelectDraftTrack(workbench, lane)" in TRACK_VIEW
    assert "*action == DraftAction::Delete && workbench.trackSelected && !workbench.selected" in TRACK_VIEW
    assert "RequestDraftTrackDelete(workbench, workbench.track);" in TRACK_VIEW
    assert "case DraftAction::Delete: editor.Remove(selected); return;" in TRACK_VIEW
    request = TRACK_VIEW.split("void RequestDraftTrackDelete", 1)[1].split("void OpenTrackMenu", 1)[0]
    assert "DraftBranchEnd(content, track)" in request
    assert "content.tracks[track].clips.empty()" in request
    assert "workbench.requestTrackDelete = true;" in request


def test_toolbar_shortcut_table_matches_action_indices():
    actions = re.search(r"enum class DraftAction\s*\{([^}]+)\}", TRACK_VIEW).group(1)
    shortcuts = TRACK_VIEW.split("kDraftBindings[]", 1)[1].split("};", 1)[0]
    assert [action.strip() for action in actions.split(",")] == re.findall(r"\{DraftAction::(\w+),", shortcuts)


def test_trim_hover_and_gesture_share_the_actual_clip_hit_test():
    assert "ClipGestureAt(clip, box, mouse, scale)" in TRACK_VIEW
    assert "hoverGesture" in TRACK_VIEW
    assert "ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW)" in TRACK_VIEW
    assert "L(ClipDraft_DragTrimStart)" in TRACK_VIEW
    assert "L(ClipDraft_DragTrimEnd)" in TRACK_VIEW
    assert "DrawTrimEdge(draw, box, edit.action" in TRACK_VIEW


def test_clip_package_filter_is_persisted_and_clears_with_file_type_chips():
    assert 'kv["showClipPackage"]' in MAIN
    assert '{"showClipPackage", state.showClipPackage ? "1" : "0"}' in MAIN
    assert "state.showClipPackage = true;" in MAIN  # All / clear paths
    chip = MAIN.split("// Check file-type visibility filter.", 1)[1].split("// Check channel filter", 1)[0]
    assert "{state.showClipPackage, L(Filter_ClipPackages)}" in chip
    assert "state.showWv && state.showClipPackage;" in chip


def test_package_import_keeps_source_start_and_uses_a_unique_media_dir():
    writer = (ROOT / "src/clippackage/PackageWriter.cpp").read_text(encoding="utf-8")
    assert 'fail("source-start-unreadable")' in writer
    assert "clip.sourceIn = static_cast<DraftTime>(" in writer
    media = TRACK_VIEW.split("std::string PackageMediaKey(", 1)[1].split("bool OpenPackageAsDraft", 1)[0]
    assert "last_write_time" in media
    assert 'path.stem().u8string() + "-" + PackageMediaKey(path)' in media


def test_detail_waveform_requests_queue_instead_of_cancelling():
    request = TRACK_VIEW.split("void RequestDraftWaveform(", 1)[1].split("float DraftPeakAt(", 1)[0]
    assert "RetireDraftWaveform(workbench);" not in request
    assert "if (workbench.waveformJob.valid())" in request


def test_playlist_cache_key_tracks_database_revision():
    key = TRACK_VIEW.split("struct DraftPlaylistKey {", 1)[1].split("};", 1)[0]
    assert "std::uint64_t revision" in key
    assert "state.database.dataRevision()" in TRACK_VIEW


def test_each_target_can_export_the_clip_package_to_disk():
    dialog = TRACK_VIEW.split("void DrawDraftExport(", 1)[1].split("void DraftFollowEdit", 1)[0]
    reaper = dialog.split("if (workbench.reaperTarget) {", 1)[1].split("} else {", 1)[0]
    assert 'L(ClipDraft_ExportPackage)' in reaper
    assert "StartDraftExport(state, workbench)" in reaper
    assert "DrawWrittenPackage(workbench, false)" in reaper
    assert "DrawWrittenPackage(workbench, true)" in dialog
    # One shared row draws the exported file for both targets.
    row = TRACK_VIEW.split("void DrawWrittenPackage(", 1)[1].split("void DrawDraftExport(", 1)[0]
    assert "L(ClipDraft_Reveal)" in row
    assert "workbench.writtenPath" in row


def test_the_export_package_label_exists_in_all_three_languages():
    import json

    ledger = json.loads((ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8"))
    rows = ledger["entries"]
    entry = next(item for item in rows if item["id"] == "ClipDraft_ExportPackage")
    for key in ("zh", "en", "ja"):
        assert entry[key].strip()


def test_editor_writeback_is_bound_only_after_a_package_opens_successfully():
    open_package = TRACK_VIEW.split("bool OpenPackageAsDraft(", 1)[1].split("DraftTime SecondsToDraft", 1)[0]
    assert open_package.index("if (!SwitchDraft(") < open_package.index("workbench.openPackage.emplace")
    assert "workbench.openPackage" not in open_package.split("if (!SwitchDraft(", 1)[0]
    writeback = TRACK_VIEW.split("bool StartOpenPackageWrite(", 1)[1].split("void PollOpenPackageWrite", 1)[0]
    assert "viewerPackage" not in writeback
    assert "PackDraft(path, content, {}, 0, stamp)" in writeback


def test_workbench_follows_new_package_selection_before_drawing_editor():
    render = TRACK_VIEW.split('void RenderTrackWindowContent(', 1)[1]
    assert render.index('FollowSelectedPackage(state, workbench, selected)') < render.index('DrawWorkbench(')
    follow = TRACK_VIEW.split('void FollowSelectedPackage(', 1)[1].split('DraftTime SecondsToDraft', 1)[0]
    assert 'selected.path != workbench.selectedPackage' in follow
    assert 'workbench.editing && !workbench.openPackage' in follow
    assert follow.index('OpenPackageIsDirty(workbench)') < follow.index('OpenPackageAsDraft(')
    assert follow.index('workbench.followPackageSelection = false;') < follow.index('OpenPackageAsDraft(')


def test_exit_stays_open_when_open_package_write_fails():
    assert TRACK_VIEW.index("} // namespace") < TRACK_VIEW.index("bool FlushOpenPackageBeforeExit(")
    flush = TRACK_VIEW.split("bool FlushOpenPackageBeforeExit(", 1)[1].split(
        "void OpenRecordsInWorkbench", 1)[0]
    assert "discardIfStillUnsaved" in flush
    assert "L(ClipDraft_ExitBlocked)" in flush
    assert flush.index("return false") > flush.index("L(ClipDraft_ExitBlocked)")
    windows = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
    request = windows.split("void RequestHarkenSearchExit(", 1)[1].split(
        "void MaybeShowTrayMinimizeHint", 1)[0]
    assert request.index("FlushOpenPackageBeforeExit(") < request.index("DestroyWindow(")
    mac = (ROOT / "src/platform/windowsmain_macos.mm").read_text(encoding="utf-8")
    mac_request = mac.split("void RequestHarkenSearchExit(", 1)[1].split(
        "void ApplyShowManagerGlobalHotkey", 1)[0]
    assert mac_request.index("FlushOpenPackageBeforeExit(") < mac_request.index("[NSApp terminate:nil]")
    host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
    close = host.split("- (BOOL)windowShouldClose:", 1)[1].split("- (void)applicationWillTerminate:", 1)[0]
    assert close.index("FlushOpenPackageBeforeExit(") < close.index("[NSApp terminate:nil]")
    assert "return NO" in close
    should = host.split("- (NSApplicationTerminateReply)applicationShouldTerminate:", 1)[1].split(
        "- (void)applicationWillTerminate:", 1)[0]
    assert "FlushOpenPackageBeforeExit(" in should
    assert "NSTerminateCancel" in should
    strings = (ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8")
    assert "ClipDraft_ExitBlocked" in strings


def test_package_save_ticks_without_the_workbench_panel_and_has_no_draft_dialog():
    render = MAIN.split("void RenderUI(AppState& state) {", 1)[1]
    assert render.index("TickTrackWindowEdits(state)") < render.index("RenderTrackWindowContent(state)")
    assert ".harkendraft" not in TRACK_VIEW
    assert "SaveDraftFromWindow" not in TRACK_VIEW
    assert "ClipDraft_FileType" not in (ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8")
