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
