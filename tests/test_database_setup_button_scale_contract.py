# -*- coding: utf-8 -*-
"""首次建库弹窗：按钮高度跟着字体、窄窗分行、圆角跟着界面倍率，默认倍率不变。"""

from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]


class TestDatabaseSetupButtonScaleContract(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.main = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")
        cls.settings_store = (ROOT / "src" / "AppSettingsStore.cpp").read_text(encoding="utf-8")
        cls.layout = (ROOT / "src" / "ui" / "DatabaseSetupButtonLayout.h").read_text(encoding="utf-8")
        cls.action = (ROOT / "src" / "ui" / "ActionButtonStyle.h").read_text(encoding="utf-8")
        cls.widgets = (ROOT / "src" / "HarkenSearchWidgets.cpp").read_text(encoding="utf-8")
        cls.app_state = (ROOT / "src" / "AppState.h").read_text(encoding="utf-8")
        start = cls.main.index("const bool requireDatabaseSetup =")
        cls.new_db = cls.main[start:cls.main.index("// DAW Target Configuration Dialog", start)]
        start = cls.main.index("bool quickAutoStarted = false;")
        cls.scan = cls.main[start:cls.main.index('BeginTransientScrollbarPopupModal("##ScanDropBusy"', start)]
        start = cls.main.index("constexpr float kExportMinWidth =")
        cls.wave = cls.main[start:cls.main.index("const std::string topBarStatusText", start)]

    def test_new_database_actions_fit_visible_labels_and_stack_in_order(self) -> None:
        self.assertIn("FittedActionButtonSize(L(Main_ChooseStorageLocation)", self.new_db)
        self.assertIn("FittedActionButtonSize(createLabel", self.new_db)
        self.assertIn("FittedActionButtonSize(L(Cancel)", self.new_db)
        self.assertIn("if (!stackNewDbButtons) ImGui::SameLine();", self.new_db)
        self.assertIn("nameValid && (!exists || confirmOverwrite)", self.new_db)

    def test_new_database_footer_is_outside_the_bounded_scrolling_body(self) -> None:
        self.assertIn("PlaceDialogInMainViewport(L(Dlg_NewDB)", self.new_db)
        self.assertIn('BeginTransientScrollbarChild("##NewDbBody"', self.new_db)
        body_end = self.new_db.index("ImGui::EndChild();")
        self.assertLess(self.new_db.index('ImGui::InputText("##NewDbName"'), body_end)
        self.assertLess(self.new_db.index('TextWrapped("%s %s", L(Meta_FullPath)'), body_end)
        self.assertGreater(self.new_db.index("bool createClicked ="), body_end)
        self.assertNotIn('TextDisabled("%s %s", L(Meta_FullPath)', self.new_db)

    def test_scan_and_waveform_actions_keep_their_labels_and_fit_both_axes(self) -> None:
        self.assertIn("FittedActionButtonSize(L(Cancel)", self.scan)
        self.assertIn("FittedActionButtonSize(L(Done)", self.scan)
        self.assertIn("FittedActionButtonSize(L(Main_ExportRegionBtn)", self.wave)
        self.assertIn("ImGui::Button(L(Main_ExportRegionBtn), exportSize)", self.wave)
        self.assertIn("curX += exportModuleGap * 0.5f", self.wave)
        self.assertIn("m5LeftBound = curX + exportModuleGap", self.wave)

    def test_buttons_never_hardcode_a_physical_height(self) -> None:
        # 32 物理像素在应用内 125% 时比字还矮，字底会被裁。
        self.assertNotIn("ImVec2(setupButtonWidth, 32)", self.main)
        self.assertNotIn("ImVec2(72.0f, 32)", self.main)
        self.assertIn("aura::ui::setup::ResolveRow(", self.main)
        for name in ("setupRow.create", "setupRow.open", "setupRow.exit"):
            self.assertIn(name, self.main)

    def test_height_follows_the_line_box_with_the_design_floor(self) -> None:
        self.assertIn("ButtonHeight(scale, frameHeight)", self.layout)
        self.assertIn("scaled > frameHeight ? scaled : frameHeight", self.layout)
        self.assertIn("kButtonHeight = 32.0f", self.layout)

    def test_narrow_dialog_stacks_one_button_per_row(self) -> None:
        self.assertIn("needed <= availableWidth", self.layout)
        self.assertIn("row.stacked = true;", self.layout)
        # 一行时共用宽度只在不压到标签时才用，否则各取自己的最小宽度。
        self.assertIn("if (shared >= minCreate && shared >= minOpen)", self.layout)
        self.assertIn("row.create = ImVec2(minCreate, height);", self.layout)
        self.assertIn("requireDatabaseSetup && setupRow.stacked", self.main)
        self.assertIn("if (!stackSetupButtons) ImGui::SameLine();", self.main)

    def test_dialog_box_follows_the_interface_scale(self) -> None:
        self.assertIn("aura::ui::dpi::Px(560.0f)", self.main)
        self.assertIn("aura::ui::dpi::Px(106.0f)", self.main)
        self.assertIn("aura::ui::dpi::Px(32.0f)", self.main)

    def test_button_rounding_scales_with_the_same_factor(self) -> None:
        # 按钮 6 px 是绝对值，弹窗圆角却随 chromeScale 放大，4K 下会一个越方、一个越圆。
        self.assertIn("inline float ScaledRounding()", self.action)
        self.assertIn("ImGuiStyleVar_FrameRounding, ScaledRounding()", self.action)
        self.assertNotIn("ImGuiStyleVar_FrameRounding, kRounding", self.action)
        self.assertIn("ActionButtonStyle::ScaledRounding()", self.widgets)

    def test_dialog_rounding_uses_the_same_scale(self) -> None:
        self.assertIn("ImGuiStyleVar_WindowRounding, aura::ui::dpi::Px(kRadiusDialog)", self.widgets)
        self.assertIn("ImGuiStyleVar_PopupRounding, aura::ui::dpi::Px(kRadiusDialog)", self.widgets)
        self.assertIn("aura::ui::dpi::Px(kRadiusDialog) - kCaptionBorder", self.widgets)

    def test_interface_scale_still_defaults_to_100(self) -> None:
        # 修裁字不靠改默认倍率：显式与未设置的用户都应保持 100%。
        self.assertIn("int uiScalePercent = 100;", self.app_state)
        self.assertIn('ParseInt(kv["uiScalePercent"], 100)', self.settings_store)


if __name__ == "__main__":
    unittest.main()
