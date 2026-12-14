# macOS 原生交互清单（main.cpp UI）

源码基线 `83699a80fc1c742c55bba759d3fc6c3e6f95836f`。`CMakeLists.txt` 将共享的 `src/main.cpp` 与 AppKit 宿主一起编入 macOS 应用。本清单标注该基线中的实现状态，并列出用同一个 Apple Silicon 候选复测的步骤。

## 1. Finder 拖入

- **已实现**：`src/platform/macos_app_host.mm` 的 `HarkenAppWindow` 注册文件 URL、更新悬停状态，并提示扫描忙或文件类型不受支持。
- **未实现**：该基线的 `performDragOperation:` 对合法音频和目录仍返回 `NO`，没有调用共享扫描入口。
- **真机复测**：用空白隔离库，从 Finder 分别拖入一份 WAV、一个含单个 WAV 的目录和一个非音频文件。记录悬停反馈、拒绝提示、拖入前后列表与库记录、源文件哈希。支持的投放应只新增预期路径，拒绝的投放应保持库不变。另测拖出窗口取消以及扫描中投放。

## 2. 输入设备

- **已实现，待验证**：AppKit 宿主通过 `ImGui_ImplOSX_Init` 和 `ImGui_ImplOSX_NewFrame` 把键鼠事件交给共享界面。绘图区拒绝首响应者，窗口激活时 `makeImGuiTextResponderFirstResponder` 尝试把首响应者交给文字输入视图。
- **真机复测**：分别用实体鼠标和触控板点击搜索框、滚动结果、选择并双击一条素材。切到简体拼音，记录预编辑时查询和结果，分别选字提交与退出预编辑，确认只在提交后更新查询、取消后保留原查询。切换到其他应用再回来重复一次。
- **设备选择**：键鼠及输入法由系统选择。应用内的设备选择是试听输出，入口在 `src/SettingsDialog.inl`，通过 `src/AudioEngine.cpp` 调用 `src/platform/audio_playback_miniaudio.cpp` 枚举输出设备。用内建输出与一套外部输出测试应用设置中的选择、应用、重开后的选中项及实际出声设备。

## 3. 多屏与全屏

- **已实现，待验证**：`src/platform/macos_app_host.mm` 创建可调整大小的 `NSWindow`。`src/platform/shim_window_macos.mm` 的 `ClientToScreen` 用首块屏幕的桌面坐标原点转换共享 UI 坐标。原生全屏入口由 AppKit 管理，应用中的窗口 zoom 状态是另一项。
- **真机复测**：连接第二块物理显示器，先将它放在主屏左侧，再放在主屏上方。分别跨屏移动主窗，用绿色窗口按钮进入和退出全屏。记录窗口所在屏幕、窗口和客户区坐标，检查退出后恢复到原屏幕及原窗口区域，并点击边缘控件确认指针命中位置。记录两块屏幕的排列和缩放比例。

## 4. 窗口位置持久化

- **已实现（函数层）**：`src/platform/shim_window_macos.mm` 的 `GetWindowPlacement` 和 `SetWindowPlacement` 读写当前 AppKit 窗口的位置和尺寸，也处理 zoom 或最小化。`src/main.cpp` 的 `StartFileDrag` 只在 `_WIN32` 分支调用这些接口暂存和恢复拖出期间的窗口状态。
- **未实现**：AppKit 宿主启动时创建固定初始尺寸并调用 `center`。关闭与退出路径未保存并恢复原生主窗口的位置、尺寸及所在屏幕。
- **真机复测**：将窗口移到外接屏并设成可辨别的非默认大小，用 `⌘Q` 退出，重开对照屏幕和窗口矩形。随后在退出后断开外接屏，重开时确认窗口落在内建屏可见区。补测主屏同尺寸重开和 zoom 退出后的普通窗口尺寸。

记录候选 SHA、arm64 包的 SHA-256、用例预期与实际、窗口截图和断言或日志路径。源码确认、临时诊断包和当前候选的实测结果分别记录。
