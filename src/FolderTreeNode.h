#pragma once

// 数据库和播放列表文件夹树的节点。文件浏览器的目录树在 BrowserFolderTree.h，行的绘制在 FolderTreeRow.h。
// 只在 UI 线程的 ImGui 帧内调用。

#include "FolderTreeControls.h"
#include "FolderTreeRow.h"

#include "imgui.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_set>

struct AppState;
struct FolderInfo;

// 点文件夹时筛选数据库还是当前播放列表
enum class FolderTreeSelectionMode {
    DatabaseFilter,
    PlaylistFilter,
};

// 播放列表文件夹树右键“从库里移除”先记在这里，由 RenderUI 里的弹窗确认。变量定义在 main.cpp
extern std::string g_pendingClearCachePath;
extern bool g_pendingClearCacheConfirm;
extern int64_t g_pendingClearCacheDbGeneration;

// 逐层找到要定位的文件夹；searchHits 不为空时，被搜索隐藏的分支不算
const FolderInfo* FindFolderTreeLocateTarget(
    const FolderInfo& parent, std::string_view target,
    const std::unordered_set<std::string>* searchHits,
    const std::unordered_set<std::string>& directHits);

// 画一个节点和它展开的子节点。revealSubtree 表示祖先已命中搜索，下面全部显示；
// modernRow 不为空时用新的行样式；expansionSeed 不为 0 时，展开状态按路径单独保存
void RenderFolderTreeNode(AppState& state,
                          const FolderInfo& folder,
                          const std::string& search,
                          FolderTreeSelectionMode mode,
                          bool revealSubtree = false,
                          FolderTreeRowMetrics* modernRow = nullptr, bool nested = false,
                          aura::folder_tree::controls::LocateFeedback* locate = nullptr,
                          ImGuiID expansionSeed = 0);
