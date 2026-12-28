"""The Mac project bridge shares REAPER batch insertion and owns its worker until exit."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def read(name):
    return (ROOT / name).read_text(encoding="utf-8")


def test_registered_actions_and_project_or_media_receiver():
    bridge = read("reaper_extension/ReaperProjectBridge_macos.inl")
    for action in ("Harken_ExportProject.lua", "Harken_ExportProjectToFolder.lua"):
        assert action in bridge
        assert (ROOT / "resources/reaper" / action).is_file()
    assert "InsertBatchAtEditCursor(paths" in bridge
    assert "CFRunLoopGetMain()" in bridge
    assert "CFMessagePortInvalidate" in bridge
    shared = read("reaper_extension/reaper_harken.cpp")
    assert "path.front() != '/'" in shared and r"path.find('\0')" in shared
    assert "!std::filesystem::is_regular_file(path, error)" in shared
    assert "if (harken::reaper_project::IsProjectPath(path)) return true;" in shared
    assert 'g_rec->GetFunc("IsMediaExtension")' in shared
    assert "isMedia(extension.c_str() + 1, false)" in shared
    assert 'std::string_view(sourceType) != "RPP_PROJECT"' in shared


def test_project_send_and_shutdown():
    main = read("src/main.cpp")
    send = main.split("if (isReaperPipe) {", 1)[1].split("PrepareReaperBridgeForSend", 1)[0]
    assert "std::all_of" in send and "IsProjectPath(file)" in send
    assert "Platform::ReaperMac::SendProjects(files" in send
    assert "BuildReaperBridgeProbeOptions(targetCopy)" in send
    assert "std::filesystem::u8path(profile.resourcePath)" in send
    shutdown = read("src/platform/macos_app_host.mm").split("[self.renderTimer invalidate]", 1)[1]
    assert shutdown.index("harken::frame::ShutdownBackgroundWork(*_appState,") < shutdown.index(
        "harken::frame::ShutdownLibraryAndAudio(*_appState,")
    shared = read("src/AppFrameLoop.cpp").split("void ShutdownBackgroundWork(", 1)[1].split("\n}", 1)[0]
    assert shared.index("dawSendThread.join()") < shared.index("database.stopFileSystemWatcher()")


def test_private_render_instance_and_same_profile_for_send():
    mac = read("src/platform/reaper_project_macos.mm")
    assert "CreatePortName(resourceDirectory.c_str())" in mac
    assert "CreatePortName(ResourceDirectory().c_str())" not in mac
    assert "!resourceDirectory.is_absolute()" in mac
    assert "ParseInsertBatchSuccessResponse" in mac
    assert '"-newinst"' in mac and '"-cfgfile", ini.c_str()' in mac
    assert "posix_spawn(" in mac and "waitpid(pid," in mac
    assert 'job / "render.lua"' in mac
    assert 'path /= "Contents/MacOS/REAPER"' in mac
