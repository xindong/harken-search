"""Integration boundaries between the MCP write receipt and both playlist views."""

from pathlib import Path


SRC = Path(__file__).resolve().parents[1] / "src"
MAIN = (SRC / "main.cpp").read_text(encoding="utf-8")
SERVICE = (SRC / "ExternalAiPlaylistService.cpp").read_text(encoding="utf-8")
BOOTSTRAP = (SRC / "DeferredSidebarBootstrapWorkflow.cpp").read_text(encoding="utf-8")


def test_only_new_confirmed_additions_signal_a_reload():
    handler = SERVICE.split("std::string HandleExternalAiPlaylistWriteRequest(", 1)[1]
    assert handler.index("playlistsChanged = false;") < handler.index("json::parse(")
    success = handler.split('if (receipt.status == "ok" && !receipt.repeated)', 1)[1]
    assert "playlistsChanged = receipt.added > 0;" in success.split("}", 1)[0]


def test_visible_and_hidden_frames_refresh_the_shared_collection_after_drain():
    pump = MAIN.split("static void PumpExternalAiWriteBridge(", 1)[1].split("\n}", 1)[0]
    assert "bool playlistsChanged = false;" in pump
    assert "&playlistsChanged" in pump
    assert "request, playlistsChanged)" in pump
    after_drain = pump.split("});", 1)[1]
    changed = after_drain.split("if (playlistsChanged)", 1)[1].split("}", 1)[0]
    assert changed.index("ReloadPlaylistsAfterWrite(state)") < changed.index("ApplyPlaylistQuickBarOrder(state)")
    for name in ("RenderUI", "PumpHiddenFrame"):
        body = MAIN.split(f"void {name}(AppState& state) {{", 1)[1].split("\n}", 1)[0]
        assert "PumpExternalAiWriteBridge(state);" in body


def test_earlier_bootstrap_cannot_overwrite_committed_playlists_or_cancel_folders():
    assert "void ReloadPlaylistsAfterWrite(" in BOOTSTRAP
    reload = BOOTSTRAP.split("void ReloadPlaylistsAfterWrite(", 1)[1].split("\n}", 1)[0]
    assert "state.playlists = state.database.getAllPlaylists();" in reload
    assert "g_state.playlistsPending = false;" in reload
    assert "g_state.playlistsReady = false;" in reload
    assert "g_state.generation.fetch_add" not in reload
    publish = BOOTSTRAP.split("auto publishPlaylists", 1)[1].split("void Pump(", 1)[0]
    assert publish.index("!g_state.playlistsPending") < publish.index("g_state.playlistsResult =")
    assert "publishPlaylists({}, false);" in publish
