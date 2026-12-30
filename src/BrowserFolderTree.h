#pragma once

// 文件浏览器左侧的磁盘目录树，以及它和数据库文件夹树共用的外框（相关路径、工具栏、列表）。
// 只在 UI 线程的 ImGui 帧内调用；搜索在后台线程跑，结果按帧取回。

#include "FolderTreeControls.h"

#include "imgui.h"

#include <cstddef>
#include <functional>
#include <string>
#include <utility>
#include <vector>

struct AppState;

struct ExplorerShellCapabilities {
    bool canResizeRelatedPaths = false;
};

struct ExplorerSource {
    ExplorerShellCapabilities capabilities;
    const char* relatedPathsChildId = "";
    const char* relatedPathsSplitterId = "";
    const char* searchId = "";
    const char* refreshId = "";
    const char* locateId = "";
    const char* treeListChildId = "";
};

// 两棵树各自的控件 ID 和能力开关
ExplorerSource BrowserExplorerSource();
ExplorerSource DatabaseExplorerSource();

// ---- 共用外框 ----

// 依次画相关路径、工具栏、树列表
void RenderExplorerShell(
    const std::function<void()>& renderRelatedPaths,
    const std::function<void()>& renderToolbar,
    const std::function<void()>& renderTreeList);

// 相关路径框和它下面的分隔条；拖动后的高度写回设置
void RenderRelatedPathsExplorerPane(
    AppState& state,
    const char* childId,
    const char* splitterId,
    float minHeight,
    float maxHeight,
    const ExplorerShellCapabilities& capabilities,
    const std::function<void()>& renderRows);

// 搜索框、刷新和定位按钮。实现还在 main.cpp
void RenderFolderTreeExplorerToolbar(
    const char* searchId,
    const char* searchHint,
    char* searchBuf,
    size_t searchBufSize,
    const char* refreshId,
    bool refreshBusy,
    const char* locateId,
    bool canLocate,
    aura::folder_tree::controls::RefreshMotion& refreshMotion,
    const std::function<void()>& onSearchEscape,
    const std::function<void()>& onRefresh,
    const std::function<void()>& onLocate,
    const char* locateTooltip,
    AppState* qaState);

// expansionStorage 单独保存展开状态；collapseAll 会清空它
void RenderFolderTreeExplorerList(
    const char* childId,
    float treeH,
    bool collapseAll,
    bool useRoundedChrome,
    ImGuiStorage& expansionStorage,
    const std::function<void()>& renderRows);

// ---- 磁盘目录树 ----

// 根目录（路径, 显示名）：Windows 上是各个盘符，macOS 上是 "/"。实现还在 main.cpp
std::vector<std::pair<std::string, std::string>>& BrowserSystemFolderRoots();

// 展开到这个文件夹，并在下一帧滚到它
void LocateBrowserSystemFolderPath(const std::string& folderPath);

void RenderBrowserFolderTreeSidebarPanel(
    AppState& state, aura::folder_tree::controls::Interaction& controls);

// 当前路径上的右键菜单，紧跟在要响应右键的控件后面调用
void ShowBrowserCurrentPathContextMenu(AppState& state,
                                       const std::string& currentPath,
                                       bool canNavigateUp);
