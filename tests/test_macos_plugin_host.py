"""Cross-platform wiring for the native plugin host."""
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def source(path):
    return (ROOT / path).read_text(encoding="utf-8")


def test_host_lifecycle():
    app = source("src/platform/macos_app_host.mm")
    assert "applicationShouldTerminate:" in app
    assert "HoldExitForPlugins()" in app
    assert app.index("ShutdownMacPlugins();", app.index("applicationWillTerminate:")) < app.index("_appState.reset()", app.index("applicationWillTerminate:"))
    assert "HarkenPluginWorker" in source("cmake/harken_plugins.cmake")


def test_all_plugin_items_are_accounted_for():
    items = json.loads(source("docs/platform/platform-parity-ledger.json"))["items"]
    entries = [item for item in items if item.get("card") == "REQ-20261227-MAC-PLUGIN-HOST"]
    assert len(entries) == 18
    assert all(item["status"] == "aligned" and item["mac"] for item in entries)
    assert not any(item.get("card") == "REQ-20261217-PLUGIN-HOST" for item in items)


def test_plugin_management_and_drop_routes():
    dialog = source("src/SettingsDialog.inl")
    main = source("src/main.cpp")
    adapter = source("src/platform/macos_app_host.mm")
    assert "PluginHasSettings(plugin)" in dialog and '#include "SettingsPluginsPage.inl"' in dialog
    assert "StartPlugins(state);" in main and "RunPlugins(state)" in main
    # The second, unused waveform renderer was removed, so only one place is left.
    assert main.count("NotePluginPlace(HK_DROP_PLAYER,") == 1
    assert "NotePluginList(state, librarySwitchBounds)" in main
    assert "NotePluginPlaylist(pl.id)" in main
    assert "NotePluginPlaylist(chip.id)" in source("src/PlaylistQuickBar.cpp")
    assert "pluginDrag->internal = pluginDrag->Over(sender)" in adapter
    assert "ConsumePluginLibraryChange()" in adapter
    assert "StartMacPluginFileDrag(files" in main


def test_library_loading_is_confined_to_the_helper():
    parent = source("src/platform/plugin_module_macos.cpp")
    worker = source("tools/plugin_worker/main.cpp")
    assert "posix_spawn(" in parent and "dlopen(" not in parent
    assert "dlopen(" in worker and "HARKEN_PLUGIN_ENTRY_NAME" in worker
    assert "SO_RCVTIMEO" in parent and "SO_NOSIGPIPE" in parent
    assert "plugin.worker.reset()" in source("src/plugins/PluginHost.cpp")
