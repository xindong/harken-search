from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "src/FileTypeVisibilityPolicy.h"
SOURCE = ROOT / "src/FileTypeVisibilityPolicy.cpp"


def test_file_type_visibility_policy_owns_extension_semantics() -> None:
    assert HEADER.is_file(), f"missing header: {HEADER}"
    assert SOURCE.is_file(), f"missing source: {SOURCE}"
    header = HEADER.read_text(encoding="utf-8")
    source = SOURCE.read_text(encoding="utf-8")
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    for token in ("struct FileTypeVisibility", "BuildPolicy(", "isVisible("):
        assert token in header
    for forbidden in ("AppState", "Database", "AudioRecord", "ImGui", "main.cpp", "WindowsMain"):
        assert forbidden not in header
        assert forbidden not in source
    assert "ApplyCurrentFileTypeVisibilityToFilter" not in main
    assert "FilterBatchByFileType" not in main
    assert "FileTypeVisibilityPolicy" in main


def test_wv_filter_ui_and_persistence_are_wired() -> None:
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    locale = (ROOT / "locale/harken.ui.strings.json").read_text(encoding="utf-8")
    app_state_h = (ROOT / "src/AppState.h").read_text(encoding="utf-8")
    app_state_cpp = (ROOT / "src/AppState.cpp").read_text(encoding="utf-8")

    # Show File Types renders a dedicated WV checkbox directly after Other.
    assert "L(Main_ExtWvCheck), &state.showWv" in main
    assert '"Main_ExtWvCheck"' in locale
    # All / Lossless Only presets and the active-filter chip keep WV explicit.
    assert main.count("state.showWv = true;") >= 3
    assert main.count("state.showWv = false;") >= 1
    assert "{state.showWv, \"WV\"}" in main
    # Settings persistence plus per-tab and per-preset copies.
    settings_store = (ROOT / "src/AppSettingsStore.cpp").read_text(encoding="utf-8")
    assert '"showWV"' in settings_store
    assert app_state_h.count("showWv = true;") == 3
    assert "showWv = tab.showWv;" in app_state_cpp
    assert "tab.showWv = showWv;" in app_state_cpp
def test_clip_packages_are_hidden_without_removing_the_saved_filter() -> None:
    policy = (ROOT / "src/FileTypeVisibilityPolicy.cpp").read_text(encoding="utf-8")
    assert 'normalized == "clippackage"' in policy
    assert 'visibility.showClipPackage' in policy
    assert "clipPackagesVisible, {harken::clippackage::Extension}" in policy
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    assert "if constexpr (harken::clippackage::AppEnabled) {" in main
    assert "&state.showClipPackage" in main
    assert "onlyClipPackages" not in main


def test_file_type_changes_request_settings_save() -> None:
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    controls = main.split('typesChanged |= ImGui::Checkbox(L(Filter_ClipPackages)', 1)[1]
    controls = controls.split("// Filters apply immediately", 1)[0]
    assert "if (typesChanged) {" in controls
    assert "MarkSettingsDirty(state);" in controls
