"""Both product hosts run the same startup pages and message protocol."""
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]


class StartupWebUiContract(unittest.TestCase):
    def test_hosts_use_shared_startup_pages_and_progress_script(self) -> None:
        windows = (ROOT / "src/WindowsMain.cpp").read_text(encoding="utf-8")
        mac_host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
        self.assertIn('#include "StartupWebUi.h"', windows)
        self.assertIn('#include "StartupWebUi.h"', mac_host)
        for source in (windows, mac_host):
            self.assertIn("BuildFlashUiWelcomeHtml(", source)
            self.assertIn("BuildFlashUiLoadingHtml(", source)
            self.assertIn("BuildProgressScript(", source)
        self.assertNotIn("##MacStartupProgress", mac_host)

    def test_unicode_pages_use_platform_text_encoding(self) -> None:
        shared = (ROOT / "src/StartupWebUi.cpp").read_text(encoding="utf-8")
        mac_host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
        self.assertIn('Utf8ToWidePermissive(JsonEscape(displayNameUtf8))', shared)
        self.assertIn('Utf8ToWidePermissive(JsonEscape(message))', shared)
        self.assertIn('Platform::TextEncoding::WideToUtf8Strict(text)', mac_host)

    def test_brand_asset_is_resolved_from_the_executable(self) -> None:
        shared = (ROOT / "src/StartupWebUi.cpp").read_text(encoding="utf-8")
        self.assertIn("Platform::GetExeDir()", shared)
        self.assertNotIn("GetExeDirUtf8()", shared)

    def test_welcome_waits_for_webkit_paint_before_revealing_the_page(self) -> None:
        mac_host = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
        self.assertIn("requestAnimationFrame(() => requestAnimationFrame", mac_host)
        self.assertIn('postMessage("welcome_ready")', mac_host)
        self.assertIn('isEqualToString:@"welcome_ready"', mac_host)
        self.assertIn("addSubview:_startupBackdrop", mac_host)
        self.assertIn("_startupBackdrop.layer.backgroundColor", mac_host)
