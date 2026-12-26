from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


def test_protools_probe_script_keeps_live_and_fallback_truth_separate():
    script = (ROOT / "tools/probe_protools_host_send.ps1").read_text(encoding="utf-8")
    assert "PTSL.dll" in script
    assert "PtAAF.dll" in script
    assert "AAFCOAPI.dll" in script
    assert "DigiAppWndClass" in script
    assert "DigiMDIWndClass" in script
    assert "AvidEditorMainWndClass" in script
    assert "PACEEdenExperienceProxy" in script
    assert "livePtslPossible" in script
    assert "aafFallbackPossible" in script
    assert "not proof of timeline insertion" in script
    assert "AAF fallback must not be reported as live spot" in script


if __name__ == "__main__":
    test_protools_probe_script_keeps_live_and_fallback_truth_separate()
    print("TestProToolsToolsContract passed")


def test_macos_probes_the_deployed_helper_without_embedding_build_machine_paths():
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    bridge = (ROOT / "src/ProToolsBridge.cpp").read_text(encoding="utf-8")
    helper = (ROOT / "src/HarkenSearchProToolsBridgeMain.cpp").read_text(encoding="utf-8")
    assert "HARKEN_PTSL_LIBRARY_PATH" not in cmake + bridge
    assert 'Platform::RunDawHelper(helper, {"--sdk-capability"}' in bridge
    assert 'ProcessRunStatus::Completed || result.exitCode != 0' in bridge
    capability = helper.split('== "--sdk-capability"', 1)[1].split("const bool smokeOnly", 1)[0]
    assert "AURO_PROTOOLS_PTSL_ENABLED" in capability
    assert "return 0;" in capability and "return 3;" in capability
