"""Retired license secrets must never enter the settings serialization path."""

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class SettingsLicenseKeyContractTests(unittest.TestCase):
    def test_settings_save_does_not_serialize_retired_license_key(self):
        # TrySaveAppSettings and SaveAppSettings are the last functions of the file.
        source = (ROOT / "src" / "AppSettingsStore.cpp").read_text(encoding="utf-8")
        save = source[source.index("bool TrySaveAppSettings("):]
        self.assertIn("void SaveAppSettings(", save)
        self.assertNotIn("state.licenseState.licenseKey", save)
        self.assertNotIn('"licenseKey"', save)


if __name__ == "__main__":
    unittest.main()
