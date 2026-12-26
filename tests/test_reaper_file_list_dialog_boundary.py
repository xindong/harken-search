from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
HEADER_PATH = ROOT / "src/platform/reaper_file_list_dialog.h"
WIN32_PATH = ROOT / "src/platform/reaper_file_list_dialog_win32.cpp"
MAC_PATH = ROOT / "src/platform/reaper_file_list_dialog_macos.mm"
MAC = MAC_PATH.read_text(encoding="utf-8")
RESULT_UI = (ROOT / "src/ReaperFileListImportUI.inl").read_text(encoding="utf-8")
PORTABLE_PATH = ROOT / "src/platform/reaper_file_list_dialog_std.cpp"

assert HEADER_PATH.is_file()
assert WIN32_PATH.is_file()
assert PORTABLE_PATH.is_file()

MAIN = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
HEADER = HEADER_PATH.read_text(encoding="utf-8")
WIN32 = WIN32_PATH.read_text(encoding="utf-8")
PORTABLE = PORTABLE_PATH.read_text(encoding="utf-8")
CMAKE = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
BEHAVIOR = (ROOT / "cmake/harken_search_behavior_tests.cmake").read_text(encoding="utf-8")
RULES = (ROOT / "docs/architecture/stage-4-dependency-rules.json").read_text(
    encoding="utf-8"
)
STAGE7 = (ROOT / "tools/stage7_api_contract_audit.py").read_text(encoding="utf-8")

assert "std::string OpenReaperFileListDialogUtf8(void* ownerWindow);" in HEADER
for token in ("windows.h", "commdlg.h", "HWND", "OPENFILENAMEW"):
    assert token not in HEADER
for forbidden in (
    '#include "main.cpp"',
    '#include "WindowsMain.h"',
    '#include "Database.h"',
    '#include "AppState.h"',
):
    assert forbidden not in WIN32
    assert forbidden not in PORTABLE
    assert forbidden not in MAC

for required in (
    "OPENFILENAMEW ofn = {};",
    'wchar_t szFileName[MAX_PATH] = L"";',
    "ofn.hwndOwner = static_cast<HWND>(ownerWindow);",
    'ofn.lpstrFilter = filterBuf.c_str();',
    'Lw(Dlg_FilterReaperList)',
    'Lw(Dlg_FilterAllFilesPat)',
    "ofn.lpstrFile = szFileName;",
    "ofn.nMaxFile = MAX_PATH;",
    "OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST",
    'ofn.lpstrDefExt = L"ReaperFileList";',
    'ofn.lpstrTitle = titleBuf.c_str();',
    'Lw(Dlg_TitleImportReaperList)',
    "GetOpenFileNameW(&ofn)",
    "TextEncoding::WideToUtf8(std::wstring(szFileName))",
):
    assert required in WIN32
assert "OFN_NOCHANGEDIR" not in WIN32
assert 'return "";' in PORTABLE

qualified_call = "Platform::ReaperDialogs::OpenReaperFileListDialogUtf8(g_hwnd)"
assert MAIN.count(qualified_call) == 1
assert "static std::string OpenReaperFileListDialogUtf8(HWND owner)" not in MAIN
assert MAIN.count("OpenReaperFileListDialogUtf8(") == 1

menu = MAIN.index('ImGui::MenuItem(reaperImportLabel)')
guard = MAIN.rindex("#if defined(_WIN32) || defined(__APPLE__)", 0, menu)
labels = MAIN[guard:menu]
assert "ImGui::BeginDisabled(state.isScanning.load())" in labels
assert "#ifdef _WIN32" in labels and "L(Main_ImportReaperList)" in labels
assert "#else" in labels and "L(PL_ReaperImportMenu)" in labels
assert labels.rstrip().endswith("#endif\n            if (")
for token in ("NSOpenPanel", "canChooseDirectories = NO", "allowsMultipleSelection = NO",
              '@"ReaperFileList"', "NSModalResponseOK", "panel.URL.isFileURL", "UTF8String"):
    assert token in MAC
assert "set(AURO_REAPER_FILE_LIST_DIALOG_SOURCE src/platform/reaper_file_list_dialog_macos.mm)" in CMAKE
assert MAIN.count("#if defined(_WIN32) || defined(__APPLE__)\n    PumpReaperFileListImportResult(state);") == 2
assert "reaperImportResultReady.exchange(false" in RESULT_UI
assert RESULT_UI.index("state.database.bumpDataRevision();") < RESULT_UI.index("ActivatePlaylistView(state, result.playlistId")
assert "Platform::ShowMessageBox" in RESULT_UI and "Lw(MB_ReaperImportTitle)" in RESULT_UI
assert "aura::ui::BeginAlertDialog" in RESULT_UI
assert "ImGui::TextUnformatted(state.reaperImportFeedback.c_str())" in RESULT_UI
assert "DrawReaperImportResultPopup(state);" in MAIN
alert = RESULT_UI.split("if (aura::ui::BeginAlertDialog", 1)[1].split("aura::ui::EndAlertDialog();", 1)[0]
assert "{ { ReadingTextScope reading;" in " ".join(alert.split())
assert alert.count("{") == alert.count("}") + 1
after_scan = RESULT_UI.split("ResetScanDialogResult(state);", 1)[1]
assert "state.needsDatabaseRefresh = false;" in after_scan and "state.reaperImportTitlePending = true;" in after_scan
assert "if (state.reaperImportTitlePending)" in (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
assert "DrawReaperImportResultPopup" not in MAIN.split("void PumpHiddenFrame(AppState& state) {", 1)[1]
call = MAIN.index(qualified_call, menu)
empty_check = MAIN.index("if (!importPath.empty())", call)
snapshot = MAIN.index("state.playlists = state.database.getAllPlaylists();", empty_check)
stem = MAIN.index("PathToUtf8Main(Utf8ToPathMain(importPath).stem())", snapshot)
names = MAIN.index("std::unordered_set<std::string> existingNames;", stem)
suffix = MAIN.index("existingNames.count(playlistName)", names)
start = MAIN.index(
    "aura::reaper_import::Start(state, importPath, playlistName);", suffix
)
guard_end = MAIN.index("#endif", start)
assert guard < menu < call < empty_check < snapshot < stem < names < suffix < start < guard_end

assert "AURO_REAPER_FILE_LIST_DIALOG_SOURCE" in CMAKE
assert CMAKE.count("${AURO_REAPER_FILE_LIST_DIALOG_SOURCE}") == 1
assert "NAME TestReaperFileListDialogBoundary" in BEHAVIOR
assert "tests/test_reaper_file_list_dialog_boundary.py" in BEHAVIOR
assert '"src/platform/reaper_file_list_dialog.h"' in RULES
assert (
    '"src/platform/reaper_file_list_dialog.h": '
    '"tests/test_reaper_file_list_dialog_boundary.py"'
    in STAGE7
)
