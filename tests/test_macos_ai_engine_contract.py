"""Regression checks for production wiring. Real inference is exercised on Mac."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
HOST = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
ENGINE = (ROOT / "src/AIEngine.cpp").read_text(encoding="utf-8")


def test_product_uses_real_engine_and_pinned_source():
    assert "src/AIEngineStub.cpp" not in BUILD
    assert "REMOVE_ITEM APP_SOURCES src/AIEngine.cpp" not in BUILD
    assert "target_link_libraries(HarkenSearch PRIVATE whisper)" in BUILD
    dep = (ROOT / "cmake/harken_macos_whisper.cmake").read_text(encoding="utf-8")
    assert "URL_HASH SHA256=" in dep and "GGML_METAL OFF" in dep


def test_initialize_after_settings_and_stop_before_state_release():
    assert HOST.index("LoadAppSettings(*_appState)") < HOST.index("GetAIEngine().Initialize(")
    assert HOST.index("ShutdownAIEngine()") < HOST.index("_appState.reset()")
    assert "aiEngineInitialized" in HOST


def test_mac_model_path_uses_user_data_and_native_download():
    directory = ENGINE.split("std::string GetDefaultModelDir()", 1)[1].split("\n}", 1)[0]
    assert "CanonicalSettingsDir" in directory and "models" in directory
    assert "Platform::GetExecutablePath()" in directory
    download = ENGINE.split("bool AIEngine::DownloadModel(", 1)[1].split("\n}", 1)[0]
    assert "DownloadWhisperModel" in download
    assert "system(" not in download
