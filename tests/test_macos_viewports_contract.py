"""Host integration not exercised by the isolated Cocoa lifecycle test."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HOST = (ROOT / "src/platform/macos_app_host.mm").read_text(encoding="utf-8")
BACKEND = (ROOT / "thirdparty/imgui/backends/imgui_impl_osx.mm").read_text(encoding="utf-8")


def in_order(source, *steps):
    start = 0
    for text in steps:
        start = source.index(text, start) + len(text)


def test_enable_platform_windows_without_replacing_product_docking():
    in_order(HOST, "ImGuiConfigFlags_ViewportsEnable", "ImGui_ImplOSX_Init(",
             "InstallViewportCallbacks()", "ImGui_ImplOpenGL3_Init(")
    assert "ImGuiConfigFlags_DockingEnable" not in HOST
    main = (ROOT / "src/main.cpp").read_text(encoding="utf-8")
    in_order(main, "auto beginFilterStyleFloatingWindow", "ImGuiViewportFlags_NoAutoMerge",
             "ImGui::SetNextWindowClass(", "beginSharedDockWindowHost(")


def test_finish_hidden_and_visible_frames_and_restore_main_context():
    in_order(HOST, "MacViewports::HasVisibleWindow()", "MacViewports::UpdateScreens()",
             "ImGui::NewFrame()", "ImGui::EndFrame()", "ImGui::Render()",
             "ImGui::UpdatePlatformWindows()", "if (visible) ImGui::RenderPlatformWindowsDefault()",
             "[[self.glView openGLContext] makeCurrentContext]", "FlushDeferredMiniWaveTextureDeletes()",
             "if (mainVisible)", "flushBuffer]")


def test_occluded_panels_stay_submitted_without_presenting_buffers():
    in_order(HOST, "const bool submitUI = visible || ImGui::GetPlatformIO().Viewports.Size > 1;",
             "if (submitUI) {", "RenderUI(state);", "} else {", "PumpHiddenFrame(state);",
             "if (!visible) {", "ImGui::EndFrame();", "ImGui::UpdatePlatformWindows();",
             "if (visible) ImGui::RenderPlatformWindowsDefault();", "if (mainVisible)")


def test_release_secondary_windows_before_tearing_down_shared_resources():
    in_order(HOST, "applicationWillTerminate:", "ImGui::DestroyPlatformWindows()",
             "makeCurrentContext]", "ImGui_ImplOpenGL3_Shutdown()", "ImGui_ImplOSX_Shutdown()",
             "ImGui::DestroyContext()")


def test_only_registered_secondary_windows_feed_desktop_input():
    in_order(BACKEND, "if (event.window != view.window)", "FindViewportByPlatformHandle(",
             "return false;", "view = event.window.contentView")
    in_order(BACKEND, "convertPointToScreen:event.locationInWindow", "ImGui_ImplOSX_DesktopPoint(",
             "AddMousePosEvent(pos.x, pos.y)")
    in_order(BACKEND, "Platform_SetImeDataFn", "viewport->PlatformHandle",
             "data->InputPos.x - origin.x", "data->InputPos.y - origin.y")
