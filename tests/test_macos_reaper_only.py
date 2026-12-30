"""The Mac v1 UI must not expose legacy destinations, even with Windows preferences."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / "src" / name).read_text(encoding="utf-8")


def test_settings_and_default_targets_are_reaper_only_on_mac():
    for text, keep, hide in (
        (read("SettingsCatalog.h"), '"daw-reaper-install"', ('"daw-pro-tools"', '"daw-cubase"', '"daw-nuendo"')),
        (read("main.cpp") + read("AppSettingsStore.cpp"), 'add("REAPER"', ('add("Pro Tools"', 'add("Cubase"', 'add("Nuendo"')),
    ):
        tail = text.split(keep, 1)[1]
        windows = tail.split("#ifndef __APPLE__", 1)[1].split("#endif", 1)[0]
        assert all(item in windows and text.count(item) == 1 for item in hide)
    assert "drawDawCard(entry,dawIndex)" in read("SettingsDialog.inl")
    assert "DawMac_SendHint" in read("DAWPanel.cpp")


def test_mac_does_not_offer_legacy_slots_or_dispatch_their_shortcuts():
    main = read("main.cpp")
    assert "action < ShortcutAction::SendToDAW2 || action > ShortcutAction::SendToDAW4" in main
    assert "if (!IsAvailableDawShortcut(g_shortcuts[i].action)) return;" in main
    assert "while (!IsAvailableDawShortcut(g_shortcuts[recordingShortcutIndex].action))" in main
    shortcuts = main.split("// Send to DAW (Ctrl+Shift+", 1)[1].split("#endif", 1)[0]
    mac, windows = shortcuts.split("#else", 1)
    assert "ReaperProjectSendTarget(state)" in mac
    for index in (2, 3, 4):
        action = f"ShortcutAction::SendToDAW{index}"
        assert action not in mac and action in windows


def test_legacy_destinations_filtered_from_menus_and_dispatch():
    main = read("main.cpp")
    assert "if (!dt.enabled || !IsSupportedDawDisplayTarget(dt)) continue;" in main
    assert "if (!IsReaperNamedPipeTarget(dt)) continue;" in main
    assert "return harken::settings::IsMacReaperTarget(target);" in main
    assert "return harken::settings::IsMacReaperTarget(target);" in read("DAWPanel.cpp")
    assert "#ifndef __APPLE__\nstatic bool SendFilesToSteinbergLaunchTarget" in main
    assert "#ifndef __APPLE__\n        else {\n            const bool delivered = DispatchToDaw" in main
    assert "if (!isReaperPipe) {" in main


def test_selected_profile_bound_to_handshake_and_audio_send():
    assert "MediaChannel(target.resourcePath.u8string())" in read("ReaperBridgeDoctor.cpp")
    assert "MediaChannel(bridgeSnap.resourcePath)" in read("main.cpp")
    port = read("platform/reaper_project_port.h")
    assert "info.st_dev" in port and "info.st_ino" in port
    bridge = (ROOT / "reaper_extension/ReaperProjectBridge_macos.inl").read_text(encoding="utf-8")
    assert "CreatePortName(root)" in bridge and "BuildHelloRequest()" in bridge


def test_shortcut_hints_follow_the_binding_not_the_legacy_target_index():
    assert "GetShortcutString(ShortcutAction::SendToDAW1)" in read("DAWPanel.cpp")
    assert "GetShortcutString(g_shortcuts[i].action)" in read("main.cpp")
    app = read("AppState.cpp")
    assert 'label.replace(0, 4, "Cmd")' in app
    assert "case ShortcutPreset::ProTools:" in app
