from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def test_utf8_path_helper_is_declared_before_settings_file_helpers_use_it():
    source = (ROOT / "src" / "main.cpp").read_text(encoding="utf-8")

    declaration = "\nfs::path Utf8ToPathMain(const std::string& str);"
    assert declaration in source
    # Nothing in main.cpp may use the helper before that declaration.
    assert source.index("Utf8ToPathMain(") == source.index(declaration) + len("\nfs::path ")

    # The settings file helpers moved out of main.cpp; if they use it, they need the shared header.
    store = (ROOT / "src" / "AppSettingsStore.cpp").read_text(encoding="utf-8")
    assert "static std::unordered_map<std::string, std::string> LoadKeyValueFile" in store
    assert "Utf8ToPathMain" not in store or '#include "MainPathText.h"' in store
