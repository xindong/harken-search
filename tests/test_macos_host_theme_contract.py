"""Source contract: both hosts paint from the product theme, not from their own colours.

The macOS host used to call ImGui::StyleColorsDark() and stop there, so the
product palette never reached the screen: panels kept ImGui's blue-grey default,
accents stayed cyan and the waveform fell back to ImGui's plot colour. These
checks keep both hosts on the single shared entry (ApplyThemeForSettings) and
keep host code free of colour literals, so the two platforms cannot drift.
"""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
MACOS_HOST = ROOT / "src" / "platform" / "macos_app_host.mm"
WINDOWS_HOST = ROOT / "src" / "WindowsMain.cpp"
MAIN = ROOT / "src" / "main.cpp"
THEME_APPLY = ROOT / "src" / "AppThemeApply.cpp"
UIRENDERER_H = ROOT / "src" / "UIRenderer.h"

SHARED_ENTRY = "void ApplyThemeForSettings(const AppState& state, float scale) {"

# A host may not name a colour: no packed constants, no ImVec4(...) literals,
# no "#rrggbb" strings. Colours belong to ThemeColors / BuiltinThemeScheme.
COLOR_LITERAL_PATTERNS = (
    re.compile(r"IM_COL32\s*\("),
    re.compile(r"ImVec4\s*\(\s*-?[0-9]*\.?[0-9]+f?\s*,"),
    re.compile(r'"#[0-9a-fA-F]{6,8}"'),
    re.compile(r"\b0x[0-9a-fA-F]{6,8}\b"),
)


class MacosHostThemeContract(unittest.TestCase):
    def test_host_declares_no_colour_literals(self):
        text = MACOS_HOST.read_text(encoding="utf-8")
        for pattern in COLOR_LITERAL_PATTERNS:
            match = pattern.search(text)
            self.assertIsNone(
                match,
                "macos_app_host.mm must not name colours; got %r. Theme colours come "
                "from ThemeColors (src/Theme.cpp)." % (match.group(0) if match else ""),
            )

    def test_host_applies_the_product_theme_from_settings(self):
        text = MACOS_HOST.read_text(encoding="utf-8")
        self.assertIn("harken::theme_schedule::Initialize(g_appSettingsPathUtf8);", text)
        startup = text[text.index("LoadAppSettings(*_appState);"):text.index("- (void)renderFrame {")]
        self.assertIn("UpdateImGuiUiScaleSchemeB(*_appState,", startup)

    def test_both_hosts_preview_before_new_frame_and_restore_before_persistence(self):
        for path, entry, backend in [(MACOS_HOST, "- (void)renderFrame {", "ImGui_ImplOSX_NewFrame"),
                                     (WINDOWS_HOST, "while (running)", "ImGui_ImplWin32_NewFrame")]:
            frame = path.read_text(encoding="utf-8").split(entry, 1)[1]
            steps = ["theme_schedule::Tick(", "settings::BeginAppearancePreview(",
                     "UpdateImGuiUiScaleSchemeB(", "ImGui_ImplOpenGL3_NewFrame()",
                     backend, "ImGui::NewFrame()", "RenderUI(state);",
                     "settings::EndAppearancePreview(state);", "GuardInfoMetadataContext(state);",
                     "GetThemeClearColor()", "glClearColor("]
            positions = [frame.index(step) for step in steps]
            self.assertEqual(positions, sorted(positions), path)
            if path == MACOS_HOST:
                self.assertLess(positions[7], frame.index("FlushSettingsDirty(state);"))

    def test_shared_update_uses_both_font_sizes_families_scale_and_theme_background(self):
        shared = (ROOT / "src/AppearanceFrame.h").read_text(encoding="utf-8")
        for part in ("state.settings.readingFontSize", "state.settings.listFontSize",
                     "state.settings.uiFontFamilies", "if (needFontRebuild)",
                     "ResolveInterfaceScalePercent(state.settings.uiScalePercent)",
                     "SetInterfaceScalePercent(interfacePercent)", "FontScaleMain = interfaceScale",
                     "ApplyThemeForSettings(state, chromeScale)", "ThemeColors::current().mainWindowBG"):
            self.assertIn(part, shared)
        for host in [MACOS_HOST, WINDOWS_HOST]:
            self.assertIn('#include "AppearanceFrame.h"', host.read_text(encoding="utf-8"))

    def test_host_baseline_matches_windows_startup(self):
        # StyleColorsDark() may only seed ImGui's unset colour slots, exactly as
        # the Windows host does; the product scheme must be applied right after.
        text = MACOS_HOST.read_text(encoding="utf-8")
        seed_at = text.find("ImGui::StyleColorsDark();")
        self.assertGreaterEqual(seed_at, 0, "startup baseline call disappeared")
        product_at = text.find("ApplyTheme(AppTheme::Dark);", seed_at)
        self.assertGreater(product_at, seed_at)

    def test_shared_entry_is_defined_once(self):
        text = MAIN.read_text(encoding="utf-8") + THEME_APPLY.read_text(encoding="utf-8")
        self.assertEqual(text.count(SHARED_ENTRY), 1)
        header = UIRENDERER_H.read_text(encoding="utf-8")
        self.assertIn("void ApplyThemeForSettings(const AppState& state, float scale);", header)

    def test_windows_host_uses_the_same_entry(self):
        text = WINDOWS_HOST.read_text(encoding="utf-8")
        self.assertIn("ApplyThemeForSettings(state, scale);", text)


class MacosHostFinderDragContract(unittest.TestCase):
    def test_window_registers_file_urls_and_draws_hover_feedback(self):
        text = MACOS_HOST.read_text(encoding="utf-8")
        self.assertIn("registerForDraggedTypes:@[NSPasteboardTypeFileURL]", text)
        self.assertIn("NSDragOperationCopy", text)
        self.assertIn("if (self.window.finderDropHover)", text)
        self.assertIn("ImGuiCol_DragDropTarget", text)
        self.assertIn("NSEventTrackingRunLoopMode", text)

    def test_leaving_or_releasing_clears_feedback(self):
        text = MACOS_HOST.read_text(encoding="utf-8")
        for method in ("draggingExited", "draggingEnded", "performDragOperation"):
            with self.subTest(method=method):
                self.assertRegex(text, method + r":[^\n]*\n\s+self\.finderDropHover = NO;")

    def test_finder_drop_routes_supported_items_and_explains_rejections(self):
        text = MACOS_HOST.read_text(encoding="utf-8")
        release = text.split("- (BOOL)performDragOperation:", 1)[1].split("\n}", 1)[0]
        self.assertIn("NSPasteboardURLReadingFileURLsOnlyKey", release)
        self.assertLess(release.index("urls.count == 0"), release.index("isScanning.load()"))
        self.assertLess(release.index("ScanUi_FinderDropBusy"), release.index("NSURLIsDirectoryKey"))
        self.assertLess(release.index("FileBrowser::isAudioFile"), release.index("ScanUi_FinderDropUnsupported"))
        self.assertIn("beginSheetModalForWindow:self", text)
        self.assertLess(release.index("ScanUi_FinderDropUnsupported"), release.index("ShowFinderDropScanConfirmation"))
        self.assertIn("state.scanDialogAutoStart = false;", text)
        self.assertIn("state.showScanDialog = true;", text)
        self.assertIn("Database::readAudioRecordMetadataSnapshot", text)
        self.assertIn("database.addExplicitLibraryFile(record)", text)
        self.assertIn("state.showScanDropNotice = true;", text)
        self.assertIn("return YES;", release)

    def test_large_mixed_drop_queues_files_before_opening_scan_confirmation(self):
        text = MACOS_HOST.read_text(encoding="utf-8")
        release = text.split("- (BOOL)performDragOperation:", 1)[1].split("\n}", 1)[0]
        self.assertRegex(release, r"if \(!folders\.empty\(\) && audioFiles\.size\(\) > kDirectFileDropLimit\)")
        self.assertLess(release.index("std::launch::async"), release.index("ShowFinderDropScanConfirmation"))
        frame = text.split("- (void)renderFrame {", 1)[1].split("\n}", 1)[0]
        self.assertIn("PumpFinderDropImport(state);", frame)


if __name__ == "__main__":
    unittest.main()
