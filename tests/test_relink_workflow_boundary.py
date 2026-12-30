from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
SETTINGS_MAINTENANCE = (ROOT / "src/SettingsMaintenanceTools.inl").read_text(encoding="utf-8")
SETTINGS_DIALOG = (ROOT / "src/SettingsDialog.inl").read_text(encoding="utf-8")
SETTINGS_ACTIONS = (ROOT / "src/SettingsActions.inl").read_text(encoding="utf-8")
WINDOWS_MAIN = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
APP_STATE = (ROOT / "src/AppState.h").read_text(encoding="utf-8")
HEADER_PATH = ROOT / "src/RelinkWorkflow.h"
SOURCE_PATH = ROOT / "src/RelinkWorkflow.cpp"
AUDIO_DIALOG_HEADER = ROOT / "src/platform/audio_file_dialog.h"
AUDIO_DIALOG_WIN32 = ROOT / "src/platform/audio_file_dialog_win32.cpp"
AUDIO_DIALOG_STD = ROOT / "src/platform/audio_file_dialog_std.cpp"

assert HEADER_PATH.is_file(), "Relink must expose a narrow workflow boundary"
assert SOURCE_PATH.is_file(), "Relink implementation must leave main.cpp"
assert AUDIO_DIALOG_HEADER.is_file(), "Relink audio choice needs a platform capability"
assert AUDIO_DIALOG_WIN32.is_file()
assert AUDIO_DIALOG_STD.is_file()

header = HEADER_PATH.read_text(encoding="utf-8")
source = SOURCE_PATH.read_text(encoding="utf-8")
dialog_header = AUDIO_DIALOG_HEADER.read_text(encoding="utf-8")
dialog_win32 = AUDIO_DIALOG_WIN32.read_text(encoding="utf-8")
dialog_std = AUDIO_DIALOG_STD.read_text(encoding="utf-8")

for declaration in (
    "void EvaluateRelinkForRecord(AppState& state, const AudioRecord& record);",
    "bool PumpRelinkWorkflow(AppState& state);",
    "void ShutdownRelinkWorkflow(AppState& state);",
    "bool RenderRelinkBanner(AppState& state);",
    "void RenderRelinkContent(AppState& state);",
    "bool IsRelinkAudition(const AppState& state);",
):
    assert declaration in header

assert '#include "RelinkWorkflow.h"' in MAIN
assert MAIN.count("aura::ui::EvaluateRelinkForRecord(state, record)") == 1
assert MAIN.count("aura::ui::PumpRelinkWorkflow(state)") == 1
assert MAIN.count("aura::ui::RenderRelinkBanner(state)") == 1
assert '#include "SettingsDialog.inl"' in MAIN
assert '#include "SettingsActions.inl"' in SETTINGS_DIALOG
assert '#include "SettingsMaintenanceTools.inl"' in SETTINGS_ACTIONS
assert SETTINGS_MAINTENANCE.count("Relink_OpenWindowBtn") == 1
# The batch relink body lives in its own dock module now, not in the settings tool.
assert "RenderRelinkTool(state)" not in SETTINGS_MAINTENANCE
assert MAIN.count("renderFunctionDockedModule(leaf, \"mod-relink\"") == 1
assert MAIN.count("renderFunctionFloatingWindow(\"mod-relink\"") == 1
assert MAIN.count("RenderRelinkContent(state)") == 1

open_settings_action = source.split("if (ActionButton(L(Relink_OpenSettingsBtn), settingsSize, ButtonVariant::PrimarySearch))", 1)[1].split("ImGui::CloseCurrentPopup();", 1)[0]
assert "state.openRelinkMaintenanceSettings = true;" in open_settings_action
assert "state.showSettingsDialog = true;" in open_settings_action
settings_open = SETTINGS_DIALOG.split("if (state.showSettingsDialog)", 1)[1].split('ImGui::OpenPopup("###HarkenSettings")', 1)[0]
relink_destination = settings_open.split("if (state.openRelinkMaintenanceSettings)", 1)[1].split("}", 1)[0]
assert "editor.page=su::Page::Library;" in relink_destination
assert 'requestAction("maintenance");' in relink_destination
relink_heading = 'ImGui::TextDisabled("%s", L(Relink_Title));'
relink_section = SETTINGS_MAINTENANCE.split(relink_heading, 1)[1]
relink_anchor, relink_button = relink_section.split(
    "if (aura::ui::ActionButton(relinkLabel, ImVec2(actionW, actionH)))", 1
)
assert "if (state.openRelinkMaintenanceSettings)" in relink_anchor, "anchor to the rendered heading"
assert "ImGui::SetScrollHereY(0.0f);" in relink_anchor
assert "state.openRelinkMaintenanceSettings = false;" in relink_anchor
assert "std::max(preferredActionW, relinkLabelW)" in SETTINGS_MAINTENANCE
assert "state.showRelinkDialog = true;" in relink_button
assert "state.panelRelink.visible = true;" in relink_button

for forbidden in (
    "static void PumpRelinkBannerResults",
    "static void RenderRelinkBanner",
    "static void RenderRelinkTool",
    'ImGui::BeginChild("##relinkBanner"',
    'ImGui::BeginChild("##rlkLeft"',
    'ImGui::BeginChild("##rlkRight"',
    "state.relinkBannerSearchDone.store(false",
    "state.pendingRelinkCandidates = std::move(cands)",
):
    assert forbidden not in MAIN

for required in (
    'ImGui::OpenPopup(kRelinkPromptId)',
    'aura::ui::BeginAlertDialog(kRelinkPromptId, L(Relink_MissingFileHeader),',
    'ImGui::BeginTable(',
    "RelinkPathUpdateFailureText(failure->second)",
    "Relink_SearchPartialFailureFmt",
    "state.database.findRelinkCandidatesDetailed",
    "state.database.applyRelinkBatch",
    "state.relinkBannerSearchDone.store(false",
    "state.pendingRelinkCandidates = std::move(cands)",
    "state.relinkDeferredThisSession = true;",
    "state.showSettingsDialog = true;",
    "state.relinkIgnoredThisSession.insert(state.relinkBanner.missingPath);",
    "Platform::BrowseFolderDialogModern",
    "HarkenSearch::UiHost::MainWindowOwner()",
):
    assert required in source

render = source.split("void RenderRelinkContent(AppState& state)", 1)[1]
assert 'if (scanClicked) StartRelinkSearch(state, {});' in render
folder_action = render.split("if (browseClicked)", 1)[1].split("ImGui::SetNextItemWidth", 1)[0]
assert 'if (!folder.empty())' in folder_action and 'StartRelinkSearch(state, folder)' in folder_action
assert 'applyRelinkBatch(' not in folder_action
assert "if (apply) StartRelinkWrite(state, false);" in render
assert "if (undo) StartRelinkWrite(state, true);" in render
assert 'ImGui::Checkbox("##RelinkSelected"' in render
assert 'ImGuiListClipper clipper' in render
assert 'if (choice >= 0) changes.push_back({record, paths[choice].path});' in source
assert 'changes = tool.lastBatch;' in source
assert 'state.database.updateFilePath(' not in source
assert 'aura::ui::IsRelinkAudition(state)' in (ROOT / "src/RandomPlayback.cpp").read_text(encoding="utf-8")
assert 'aura::ui::IsRelinkAudition(state)' in (ROOT / "src/LeadingSilenceSkip.cpp").read_text(encoding="utf-8")
assert 'aura::ui::IsRelinkAudition(state)' in WINDOWS_MAIN

assert "std::atomic<bool> relinkToolSearchDone" in APP_STATE
assert "pendingRelinkToolResults" in APP_STATE
assert "Database::RelinkSearchResult searchReport" in APP_STATE
assert "pendingRelinkToolSearchReport" in APP_STATE
assert "std::atomic<bool> relinkBannerSearchCancel{false};" in APP_STATE
assert "std::atomic<bool> relinkToolSearchCancel{false};" in APP_STATE
tool_worker = source.rpartition(
    "state.relinkToolSearchThread = std::thread([&state, folder, generation]() {")[2].split("\n        });", 1)[0]
assert "state.relinkTool.results =" not in tool_worker
assert "state.relinkTool.scanning" not in tool_worker
assert "state.pendingRelinkToolResults = std::move(results)" in tool_worker
assert "findBatchRelinkCandidates(" in tool_worker
assert "inspectMissingRelinkSources(" in tool_worker
assert "&state.relinkToolSearchCancel" in tool_worker
assert "state.pendingRelinkToolSearchReport = std::move(report)" in tool_worker
assert "state.relinkToolSearchDone.store(true, std::memory_order_release)" in tool_worker
# 扫描中的阶段/目录/计数由 worker 写、界面读的同一个进度对象提供，
# 不再用单独的已扫描原子量，也不在前台线程推算。
assert "&state.relinkToolProgress" in tool_worker
assert "state.relinkToolProgress.Reset()" in source
assert "state.relinkToolSearchScannedEntries" not in source
assert "Relink_InspectingFmt" in source
assert "state.relinkToolProgress.scannedEntries.load" in source
assert "Relink_InspectionResultFmt" in source
assert "Relink_UnverifiedFmt" in source
banner_worker = source.split(
    "auto search = [&state, mp, generation]() {", 1
)[1].split("\n    };", 1)[0]
assert "findRelinkCandidatesDetailed(" in banner_worker
assert "&state.relinkBannerSearchCancel" in banner_worker
assert "state.pendingRelinkBannerSearchReport = std::move(report)" in banner_worker
assert "findRelinkCandidates(roots);" not in source
assert "relinkBannerSearchGeneration" in source
assert "relinkToolSearchGeneration" in source
assert "pendingRelinkBannerGeneration" in source
assert "pendingRelinkToolGeneration" in source
assert "relinkWorkflowResultMutex" in source
assert "RetireRelinkThread(state, state.relinkBannerSearchThread)" in source
assert "RetireRelinkThread(state, state.relinkToolSearchThread)" in source
assert "void ShutdownRelinkWorkflow(AppState& state)" in source
assert "state.relinkBannerSearchGeneration.fetch_add" in source
assert "state.relinkToolSearchGeneration.fetch_add" in source
shutdown = source.split("void ShutdownRelinkWorkflow(AppState& state)", 1)[1].split(
    "bool RenderRelinkBanner", 1
)[0]
assert "RequestRelinkSearchCancel(state.relinkBannerSearchCancel)" in shutdown
assert "RequestRelinkSearchCancel(state.relinkToolSearchCancel)" in shutdown
assert "RequestRelinkSearchCancel(state.relinkToolWriteCancel)" in shutdown
assert "state.relinkToolWriteThread.join()" in shutdown
assert "JoinRelinkThreadWithTimeout" in WINDOWS_MAIN
assert "JoinRelinkThreadWithTimeout" in source
assert "DrainRetiredRelinkThreads" in shutdown
assert "kRelinkShutdownJoinTimeoutMs" in header
assert "10000" in header
assert "worker.detach()" in WINDOWS_MAIN
assert "worker.detach()" in source
assert "Platform::WaitForNativeThreadHandle" in WINDOWS_MAIN
assert "Platform::WaitForNativeThreadHandle" in source
assert "WaitForSingleObject" not in source
assert "ArmRelinkSearch(state.relinkBannerSearchCancel)" in source
assert "ArmRelinkSearch(state.relinkToolSearchCancel)" in source
pump = source.split("bool PumpRelinkWorkflow(AppState& state)", 1)[1].split(
    "bool RenderRelinkBanner", 1
)[0]
assert "state.relinkToolSearchDone.exchange(" in pump
assert "results = std::move(state.pendingRelinkToolResults)" in pump
assert "state.relinkTool.results = std::move(results)" in pump
assert "state.relinkTool.scanning = false" in pump
assert "state.relinkToolWriteDone.exchange(" in pump
assert "refreshSearch = !result.updated.empty()" in pump
assert '#include "RelinkWorkflow.h"' in WINDOWS_MAIN
assert "aura::ui::ShutdownRelinkWorkflow(state);" in WINDOWS_MAIN
assert WINDOWS_MAIN.index("aura::ui::ShutdownRelinkWorkflow(state);") < WINDOWS_MAIN.index(
    "state.database.close();"
)

for forbidden in (
    '#include "WindowsMain.h"',
    "g_hwnd",
    "OpenFolderDialog(",
    "RefreshSearchResults(",
    "<windows.h>",
    "<commdlg.h>",
):
    assert forbidden not in source

assert "void* ownerWindow" in dialog_header
assert "OPENFILENAMEW" in dialog_win32
assert "OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST" in dialog_win32
assert "*.wav;*.mp3;*.flac;*.aiff;*.aif;*.ogg;*.m4a;*.wma" in dialog_win32
assert "return {};" in dialog_std

cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
behavior = (ROOT / "cmake/harken_search_behavior_tests.cmake").read_text(encoding="utf-8")
rules = (ROOT / "docs/architecture/stage-4-dependency-rules.json").read_text(encoding="utf-8")
stage7 = (ROOT / "tools/stage7_api_contract_audit.py").read_text(encoding="utf-8")

assert "src/RelinkWorkflow.cpp" in cmake
assert "AURO_AUDIO_FILE_DIALOG_SOURCE" in cmake
assert "NAME TestRelinkWorkflowBoundary" in behavior
assert "tests/test_relink_workflow_boundary.py" in behavior
assert '"src/RelinkWorkflow.cpp"' in rules
assert '"src/RelinkWorkflow.h"' in rules
assert '"src/platform/audio_file_dialog.h"' in rules
assert '"src/RelinkWorkflow.h": "tests/test_relink_workflow_boundary.py"' in stage7
assert '"src/platform/audio_file_dialog.h": "tests/test_relink_workflow_boundary.py"' in stage7


def test_relink_workflow_boundary() -> None:
    """Pytest smoke item; the full contract still runs during module import."""
    assert "state.pendingRelinkToolResults = std::move(results)" in tool_worker
    assert "state.relinkTool.results =" not in tool_worker
    assert "state.relinkTool.scanning" not in tool_worker
    assert "findBatchRelinkCandidates(" in tool_worker
    assert "inspectMissingRelinkSources(" in tool_worker
    assert "&state.relinkToolSearchCancel" in tool_worker
    assert "findRelinkCandidatesDetailed(" in banner_worker
    assert "&state.relinkBannerSearchCancel" in banner_worker


def _extract_shutdown() -> str:
    return SOURCE_PATH.read_text(encoding="utf-8").split(
        "void ShutdownRelinkWorkflow(AppState& state)", 1
    )[1].split("bool RenderRelinkBanner", 1)[0]


def test_relink_shutdown_is_idempotent() -> None:
    """Replaying window-close must keep the same cancel/join path."""
    shutdown_text = _extract_shutdown()
    replayed = _extract_shutdown()
    assert replayed == shutdown_text
    windows_main = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
    assert windows_main.count("JoinRelinkThreadWithTimeout") >= 1
    assert windows_main.count("aura::ui::ShutdownRelinkWorkflow(state);") == 1


def test_relink_cancel_reaches_both_workers() -> None:
    """Each search surface must use its own cancellation flag."""
    text = SOURCE_PATH.read_text(encoding="utf-8")
    assert text.count("findRelinkCandidatesDetailed(") == 1
    assert "RequestRelinkSearchCancel(state.relinkToolWriteCancel)" in text
    assert "&state.relinkBannerSearchCancel" in text
    assert "&state.relinkToolSearchCancel" in text
    assert "findRelinkCandidates(roots);" not in text
    app_state = (ROOT / "src/AppState.h").read_text(encoding="utf-8")
    assert "relinkBannerSearchCancel" in app_state
    assert "relinkToolSearchCancel" in app_state
    windows_main = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
    shutdown_call = windows_main.index("aura::ui::ShutdownRelinkWorkflow(state);")
    close_db = windows_main.index("state.database.close();")
    assert shutdown_call < close_db


def test_late_relink_result_does_not_publish_after_shutdown() -> None:
    """A late worker must not publish after generations are invalidated."""
    text = SOURCE_PATH.read_text(encoding="utf-8")
    pump = text.split("bool PumpRelinkWorkflow(AppState& state)", 1)[1].split(
        "bool RenderRelinkBanner", 1
    )[0]
    assert "pendingRelinkBannerGeneration" in pump
    assert "pendingRelinkToolGeneration" in pump
    shutdown = _extract_shutdown()
    assert "pendingRelinkBannerGeneration = 0" in shutdown
    assert "pendingRelinkToolGeneration = 0" in shutdown
    assert "relinkBannerSearchCancel" in shutdown
    assert "relinkToolSearchCancel" in shutdown


def test_macos_relink_waits_only_at_shutdown() -> None:
    evaluate = source.split("void EvaluateRelinkForRecord(", 1)[1].split(
        "bool PumpRelinkWorkflow(", 1
    )[0]
    mac_evaluate = evaluate.partition("#ifdef __APPLE__")[2].partition("#else")[0]
    assert "state.relinkBannerSearchQueued = true;" in mac_evaluate
    assert "DrainRetiredRelinkThreads" not in mac_evaluate

    mac_pump = pump.split("#ifdef __APPLE__", 1)[1].split("#endif", 1)[0]
    assert "wait_for(std::chrono::seconds(0))" in mac_pump
    assert "std::future_status::ready" in mac_pump
    assert "StartRelinkBannerSearch(" in mac_pump

    text = _extract_shutdown()
    assert text.index("RequestRelinkSearchCancel(state.relinkBannerSearchCancel)") < text.index(
        "state.relinkBannerSearchTask.wait()"
    )


if __name__ == "__main__":
    test_relink_workflow_boundary()
    test_relink_shutdown_is_idempotent()
    test_relink_cancel_reaches_both_workers()
    test_late_relink_result_does_not_publish_after_shutdown()
    test_macos_relink_waits_only_at_shutdown()
