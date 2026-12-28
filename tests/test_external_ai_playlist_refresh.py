"""Integration boundaries between the MCP write receipt and both playlist views."""

from pathlib import Path
import shutil
import subprocess


SRC = Path(__file__).resolve().parents[1] / "src"
MAIN = (SRC / "main.cpp").read_text(encoding="utf-8")
SERVICE = (SRC / "ExternalAiPlaylistService.cpp").read_text(encoding="utf-8")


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


def test_earlier_bootstrap_cannot_overwrite_committed_playlists_or_cancel_folders(tmp_path):
    # Compile the complete production workflow against controlled read snapshots.
    # Both old readers finish only after the UI thread has reloaded the write.
    for name in ("DeferredSidebarBootstrapWorkflow.h", "DeferredSidebarBootstrapWorkflow.cpp"):
        shutil.copyfile(SRC / name, tmp_path / name)
    shutil.copyfile(Path(__file__).with_name("external_ai_playlist_refresh_probe.cpp"), tmp_path / "probe.cpp")
    for name in ("AppState.h", "Database.h"):
        (tmp_path / name).write_text("// Test doubles are defined in probe.cpp.\n", encoding="utf-8")
    (tmp_path / "CMakeLists.txt").write_text(
        """cmake_minimum_required(VERSION 3.16)
project(PlaylistRefresh LANGUAGES CXX)
find_package(Threads REQUIRED)
add_executable(probe probe.cpp)
target_compile_features(probe PRIVATE cxx_std_17)
target_link_libraries(probe PRIVATE Threads::Threads)
enable_testing()
add_test(NAME late_read COMMAND probe)
set_tests_properties(late_read PROPERTIES TIMEOUT 10)
""", encoding="utf-8")
    subprocess.run(["cmake", "-S", ".", "-B", "build"], cwd=tmp_path, check=True)
    subprocess.run(["cmake", "--build", "build", "--config", "Debug"], cwd=tmp_path, check=True)
    subprocess.run(["ctest", "-C", "Debug", "--output-on-failure", "--no-tests=error"],
                   cwd=tmp_path / "build", check=True)
