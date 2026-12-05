import re
import unittest
from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"


def source_region(filename, start, end):
    source = (SRC / filename).read_text(encoding="utf-8")
    return source.split(start, 1)[1].split(end, 1)[0]


class GlobalClippingSecondaryDialogsTests(unittest.TestCase):
    def assert_fitted_action(self, source, label, minimum=None):
        minimum_arg = "" if minimum is None else rf",\s*{re.escape(minimum)}"
        size = re.search(
            rf"\b(\w+)\s*=\s*(?:aura::ui::)?FittedActionButtonSize\("
            rf"L\({label}\){minimum_arg}\)",
            source,
        )
        self.assertIsNotNone(size, f"{label} should be measured with its full visible label")
        self.assertRegex(source, rf"ActionButton\(L\({label}\),\s*{size[1]}\b")

    def test_new_playlist_dialog_keeps_full_create_and_cancel_labels(self):
        dialog = source_region("main.cpp", "BeginAlertDialog(L(Dlg_NewPlaylist), L(Dlg_NewPlaylist))", "// New folder dialog")
        self.assert_fitted_action(dialog, "Main_CreateBtn", "ImVec2(100, 0)")
        self.assert_fitted_action(dialog, "Cancel", "ImVec2(100, 0)")
        self.assertIn("GetContentRegionAvail().x", dialog)
        self.assertNotRegex(dialog, r"(?m)^\s*ImGui::SameLine\(\);")
        self.assertIn("(canCreate && enterPressed)", dialog)
        self.assertIn("state.database.createPlaylist(state.playlistNameBuffer)", dialog)

    def test_settings_tool_footer_reserves_measured_close_height(self):
        actions = (SRC / "SettingsActions.inl").read_text(encoding="utf-8")
        self.assert_fitted_action(actions, "Main_CloseBtn", "ImVec2(100, 38)")
        self.assertLess(actions.index("toolCloseSize.y"), actions.index('BeginChild("SettingsToolBody"'))
        self.assertNotIn("ImVec2(0,-54)", actions)

    def test_new_sub_playlist_actions_fit_in_reading_font(self):
        for start, end, labels in (
            (
                "if (state.pendingNewSubDialog)",
                "if (state.pendingPromoteOrphanDialog)",
                ("PLQ_NewSubConfirmBtn", "PLQ_NewSubCancelBtn"),
            ),
            (
                "if (state.pendingPromoteOrphanDialog)",
                "if (state.pendingMoveSubDialog)",
                ("PLQ_PromoteConfirmBtn", "PLQ_PromoteCancelBtn"),
            ),
        ):
            with self.subTest(start=start):
                dialog = source_region("PlaylistQuickBar.cpp", start, end)
                for label in labels:
                    self.assert_fitted_action(dialog, label)
                self.assertLess(dialog.index("ReadingTextScope"), dialog.index("FittedActionButtonSize"))
                self.assertIn("GetContentRegionAvail().x", dialog)
                self.assertNotRegex(dialog, r"(?m)^\s*ImGui::SameLine\(\);")

    def test_sub_playlist_dialogs_share_viewport_and_footer_fit(self):
        for start, end in (
            ("if (state.pendingNewSubDialog)", "if (state.pendingPromoteOrphanDialog)"),
            ("if (state.pendingPromoteOrphanDialog)", "if (state.pendingMoveSubDialog)"),
        ):
            with self.subTest(start=start):
                dialog = source_region("PlaylistQuickBar.cpp", start, end)
                self.assertIn("PlacePlaylistActionDialog", dialog)
                self.assertLess(dialog.index("FittedActionButtonSize"), dialog.index("BeginPlaylistActionDetails"))
                self.assertLess(dialog.index("ImGui::EndChild()"), dialog.index("aura::ui::ActionButton"))

    def test_playlist_delete_warning_and_scope_keep_their_text_on_screen(self):
        first = source_region(
            "PlaylistQuickBar.cpp",
            "if (state.pendingDeleteFolderConfirm)",
            "if (state.pendingDeleteFolderSecondConfirm)",
        )
        self.assertRegex(first, r'TextWrapped\("%s", L\(PLQ_CannotUndoWarn\)\)')
        self.assertRegex(
            first,
            r"ImGui::PushTextWrapPos\(0(?:\.0f)?\);\s*"
            r'ImGui::TextDisabled\("%s", L\(PLQ_DeleteScopeNote\)\);\s*ImGui::PopTextWrapPos',
        )

    def test_delete_buttons_wrap_without_combining_the_two_steps(self):
        first = source_region(
            "PlaylistQuickBar.cpp",
            "if (state.pendingDeleteFolderConfirm)",
            "if (state.pendingDeleteFolderSecondConfirm)",
        )
        second = source_region(
            "PlaylistQuickBar.cpp",
            "if (state.pendingDeleteFolderSecondConfirm)",
            "if (state.pendingBulkAddPrompt)",
        )
        for dialog, cancel, confirm, confirm_width in (
            (first, "PLQ_DelFolderCancelBtn", "PLQ_DelFolderConfirmBtn", 110),
            (second, "PLQ_Del2ndCancelBtn", "PLQ_Del2ndConfirmBtn", 150),
        ):
            self.assert_fitted_action(dialog, cancel, "ImVec2(110, 0)")
            self.assert_fitted_action(dialog, confirm, f"ImVec2({confirm_width}, 0)")
            self.assertRegex(dialog, r"if \([^;\n]+\)\s*(?:\{\s*)?ImGui::SameLine\(")
        self.assertIn("state.pendingDeleteFolderSecondConfirm = true;", first)
        self.assertNotIn("state.database.deletePlaylist(", first)
        self.assertIn("state.database.deletePlaylist(fid);", second)

    def test_playlist_delete_keeps_actions_outside_bounded_scrolling_details(self):
        placement = source_region(
            "PlaylistQuickBar.cpp", "static float PlacePlaylistActionDialog(", "void RenderPlaylistQuickBar("
        )
        self.assertIn("ImGui::SetNextWindowViewport(viewport->ID)", placement)
        self.assertIn("viewport->WorkSize.y", placement)
        self.assertIn("ImGuiChildFlags_AutoResizeY", placement)
        self.assertIn("maxDialogHeight - headerHeight - footerHeight", placement)
        for start, end, cancel in (
            ("if (state.pendingDeleteFolderConfirm)", "if (state.pendingDeleteFolderSecondConfirm)", "PLQ_DelFolderCancelBtn"),
            ("if (state.pendingDeleteFolderSecondConfirm)", "if (state.pendingBulkAddPrompt)", "PLQ_Del2ndCancelBtn"),
        ):
            with self.subTest(cancel=cancel):
                dialog = source_region("PlaylistQuickBar.cpp", start, end)
                self.assertIn("ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse", dialog)
                self.assertLess(dialog.index("FittedActionButtonSize"), dialog.index("BeginPlaylistActionDetails"))
                self.assertLess(dialog.index("BeginPlaylistActionDetails"), dialog.index("ImGui::EndChild()"))
                self.assertLess(dialog.index("ImGui::EndChild()"), dialog.index(f"ActionButton(L({cancel})"))

    def test_clear_similarity_actions_keep_baselines_and_confirm_guard(self):
        tools = source_region(
            "SettingsMaintenanceTools.inl",
            "if (editor.clearSimilarConfirm &&",
            "ImGui::BeginDisabled(state.cleanupInvalidRecordsActive)",
        )
        for label, width in (
            ("Set_ClearSimilarAnalysis", "actionW"),
            ("Set_ConfirmClearSimilar", "actionW"),
            ("Set_CancelClearSimilar", "cancelW"),
        ):
            self.assertIn(f"fitClearAction(L({label}), ImVec2({width}, actionH)", tools)
        self.assertIn("FittedActionButtonSize(label, minimum)", tools)
        self.assertIn("CalcWordWrapPosition", tools)
        self.assertIn('wrapped += "###";', tools)
        self.assertRegex(tools, r"if \([^;\n]+\)\s*ImGui::SameLine\(")
        self.assertIn("editor.clearSimilarTarget != state.currentDbPathUtf8", tools)
        self.assertIn("store.ClearAll()", tools)

    def test_settings_qa_scroll_keeps_explicit_window_and_tool_scope(self):
        command = source_region(
            "WindowsMain.cpp",
            "// QA helper: jump a settings scroll surface",
            'if (action == "resize")',
        )
        self.assertIn('getStr(raw,"window")', command)
        self.assertRegex(command, r'getStr\(raw,\s*"scope"\)\s*==\s*"tool"\s*\?\s*"SettingsToolBody"\s*:\s*"SettingsBody"')
        self.assertRegex(command, r"needle\s*=\s*scrollWindow\.empty\(\)\s*\?\s*body\s*:\s*scrollWindow")
        self.assertIn("find(needle)", command)
        self.assertIn("ImGui::SetScrollY(window, target)", command)
        self.assertNotIn("window->Scroll.y", command)

    def test_settings_footer_reserves_wrapped_status_and_button_height(self):
        shell = source_region(
            "SettingsDialog.inl",
            "const float settingsBodyPx",
            'ImGui::OpenPopup("###SettingsUnsaved")',
        )
        for label in ("SetUX_Revert", "SetUX_Apply", "Done"):
            self.assertIn(f"FittedActionButtonSize(L({label}),", shell[:shell.index('ImGui::BeginChild("SettingsBody"')])
        before_body, footer = shell.split('ImGui::BeginChild("SettingsBody"', 1)
        self.assertIn("ImGui::CalcTextSize(footerStatus.c_str(), nullptr, false, contentW)", before_body)
        self.assertRegex(before_body, r"footerStatusBesideActions\s*=\s*[^;]*<=\s*contentW")
        self.assertRegex(before_body, r"footerActionsInline\s*=\s*[^;]*<=\s*contentW")
        self.assertRegex(before_body, r"footerH\s*=\s*[^;]*footerContentH")
        self.assertIn("winSize.y-headerH-footerH", footer)
        self.assertNotIn("winSize.y-50", footer)
        self.assertIn('su::Observe("revert")', footer)
        self.assertIn('su::Observe("apply")', footer)

    def test_settings_navigation_wraps_labels_inside_the_selectable_row(self):
        navigation = source_region(
            "SettingsDialog.inl",
            'ImGui::BeginChild("SettingsNavigation"',
            "ImGui::EndChild();",
        )
        self.assertRegex(navigation, r"labelWrapWidth\s*=\s*[^;]*rowWidth[^;]*labelInsetLeft[^;]*labelInsetRight")
        self.assertRegex(navigation, r"CalcTextSizeA\(fontSize,\s*FLT_MAX,\s*labelWrapWidth,\s*label\)")
        self.assertRegex(navigation, r"rowHeight\s*=\s*[^;]*labelSize\.y[^;]*emphasisSize\.y")
        self.assertIn("ImVec2(rowWidth,rowHeight)", navigation)
        self.assertRegex(navigation, r"AddText\(labelFont,\s*fontSize,[^;]*,\s*labelWrapWidth,\s*&labelClip\)")

    def test_relink_prompt_keeps_compact_action_order_across_rows(self):
        prompt = source_region(
            "RelinkWorkflow.cpp",
            "bool RenderRelinkBanner(",
            "bool RenderRelinkTool(",
        )
        actions = ("Relink_RemindLaterBtn", "Relink_OpenSettingsBtn", "Relink_SkipThisBtn")
        for label in actions:
            self.assert_fitted_action(prompt, label, "buttonMinimum")
        positions = [prompt.index(f"ActionButton(L({label})") for label in actions]
        self.assertEqual(positions, sorted(positions))
        self.assertIn("GetContentRegionAvail().x", prompt)
        self.assertRegex(prompt, r"if \([^;\n]+\)\s*ImGui::SameLine\(")
        self.assertIn("metrics::kPadXSm", prompt)

    def test_ucs_overwrite_modes_are_fitted_without_changing_actions(self):
        prompt = source_region(
            "ModuleUI.cpp",
            'if (aura::ui::BeginAlertDialog(u8"##UCSOverwriteConfirm"',
            "if (!s_ucsApplyMsg.empty())",
        )
        for label, width in (
            ("ModuleUI_OverwriteAll", 120),
            ("ModuleUI_FillBlankOnly", 120),
            ("ModuleUI_AppendSuffix", 100),
            ("ModuleUI_Cancel", 80),
        ):
            self.assert_fitted_action(prompt, label, f"ImVec2({width}, 0)")
        self.assertIn("GetContentRegionAvail().x", prompt)
        self.assertRegex(prompt, r"if \([^;\n]+\)\s*ImGui::SameLine\(")
        self.assertEqual(re.findall(r"\bapplyUcs\((\d)\);", prompt), ["0", "1", "2"])


if __name__ == "__main__":
    unittest.main()
