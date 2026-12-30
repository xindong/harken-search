// 数据库和播放列表文件夹树的节点：递归绘制、点击筛选、搜索命中展开、定位滚动、拖动和右键菜单。
// 函数体从 main.cpp 原样搬来；入口说明见 FolderTreeNode.h。

#include "FolderTreeNode.h"

#include "AppState.h"
#include "BrowserSystemFolderSearchPolicy.h"
#include "BuildConfig.h"
#include "CoverWallRefreshStateAdapter.h"
#include "Database.h"
#include "DatabaseFolderRowInput.h"
#include "FolderRemoval.h"
#include "FolderTreeContextActions.h"
#include "FolderTreeControls.h"
#include "FolderTreeRow.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "PathUtils.h"
#include "PlaylistActions.h"
#include "Theme.h"
#include "ThemeInspector.h"
#include "UIRenderer.h"
#include "WindowsMain.h"
#include "platform/filesystem.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_set>

const FolderInfo* FindFolderTreeLocateTarget(
    const FolderInfo& parent, std::string_view target,
    const std::unordered_set<std::string>* searchHits,
    const std::unordered_set<std::string>& directHits) {
    for (const auto& folder : parent.subfolders) {
        if (!aura::folder_tree::controls::ContainsPath(folder.path, target) ||
            (searchHits && searchHits->count(folder.path) == 0)) {
            continue;
        }
        if (folder.path == target) {
            return &folder;
        }
        const auto* childHits = searchHits && directHits.count(folder.path) == 0 ? searchHits : nullptr;
        if (const auto* match = FindFolderTreeLocateTarget(folder, target, childHits, directHits)) {
            return match;
        }
    }
    return nullptr;
}

void RenderFolderTreeNode(AppState& state,
                                 const FolderInfo& folder,
                                 const std::string& search,
                                 FolderTreeSelectionMode mode,
                                 bool revealSubtree,
                                 FolderTreeRowMetrics* modernRow, bool nested,
                                 aura::folder_tree::controls::LocateFeedback* locate,
                                 ImGuiID expansionSeed) {
    // Use the precomputed folderSearchHits set for constant-time membership.
    // 杜绝调用 FolderOrChildMatchesSearch 这种每帧递归的"性能黑洞"
    if (!search.empty() && !revealSubtree) {
        if (state.folderSearchHits.find(folder.path) == state.folderSearchHits.end()) {
            return;
        }
    }

    bool hasChildren = !folder.subfolders.empty();
    // T2.6: folder.path 来自 tree (raw); selectedFolderPath 已 canonical → 比较右侧也 canonical
    bool isSelected = (state.folderFilterActive && state.selectedFolderPath == HarkenSearch::CanonicalFolderPath(folder.path));
    const bool isSearchTerminalHit =
        !search.empty() &&
        state.folderSearchDirectHits.find(folder.path) != state.folderSearchDirectHits.end();
    // 防抖期间"待确认"的文件夹，用于按下态视觉反馈，避免高亮与列表内容脱节
    bool isPending = (mode == FolderTreeSelectionMode::DatabaseFilter &&
                      !state.uiState.pendingFolderPath.empty() &&
                      folder.path == state.uiState.pendingFolderPath);

    // 只有在搜索词不为空时，才进行当前节点的高亮匹配判断
    // 多词搜索：任一 token 命中即高亮（token 分布在祖先→后代路径上）
    bool matchesSearch = isSearchTerminalHit;
    if (!search.empty()) {
        if (state.folderSearchTokens.size() > 1) {
            matchesSearch = isSearchTerminalHit;
        } else {
            matchesSearch = isSearchTerminalHit;
        }
    }

    // 2. 优化展开逻辑
    // 搜索激活时自动展开命中链路（folderSearchHits 包含直接命中节点及其所有祖先）
    const bool locating = locate && !locate->PendingPath().empty();
    const std::string& scrollTarget = locating ? locate->PendingPath() : state.folderTreeScrollTarget;
    bool shouldAutoOpen = (locating
                            ? aura::folder_tree::controls::ContainsPath(folder.path, scrollTarget)
                            : (!scrollTarget.empty() &&
                               (aura::browser::IsSystemFolderAncestorOf(folder.path, scrollTarget) ||
                                folder.path == scrollTarget)))
                       || (!revealSubtree &&
                           state.folderTreeExpandSearchHitsOnce &&
                           (state.folderSearchExpandPaths.count(folder.path) > 0 ||
                            state.folderSearchDirectHits.count(folder.path) > 0));

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                             ImGuiTreeNodeFlags_SpanAvailWidth |
                             ImGuiTreeNodeFlags_NoTreePushOnOpen;
    // Modern rows derive their height from FramePadding, which an unframed tree
    // node ignores unless _FramePadding is set.
    if (modernRow) flags |= ImGuiTreeNodeFlags_FramePadding;
    if (!hasChildren) flags |= ImGuiTreeNodeFlags_Leaf;
    if (hasChildren && expansionSeed)
        ImGui::SetNextItemStorageID(ImHashStr(folder.path.c_str(), 0, expansionSeed));
    if (state.folderTreeCollapseAll && !shouldAutoOpen) ImGui::SetNextItemOpen(false);
    else if (shouldAutoOpen) ImGui::SetNextItemOpen(true);

    // 3. 复用静态缓冲，杜绝字符串分配
    // T2.5: 渲染用 displayName (raw case) 而非 name (canonical 小写); fallback 到 name 防空
    const char* displayLabel = !folder.displayName.empty() ? folder.displayName.c_str() : folder.name.c_str();
    static char labelBuf[512];
    if (Platform::FileSystem::IsNetworkPath(folder.path)) {
        snprintf(labelBuf, sizeof(labelBuf), "%s [%s]###%s",
                 displayLabel, L(Lib_ReadonlyNetwork), folder.path.c_str());
    } else {
        snprintf(labelBuf, sizeof(labelBuf), "%s###%s", displayLabel, folder.path.c_str());
    }

    // The visible label stops before the "###<path>" ImGui id suffix.
    const char* labelTextBegin = labelBuf;
    const char* labelTextEnd = labelBuf + strlen(labelBuf);
    if (const char* idMarker = strstr(labelBuf, "###")) {
        labelTextEnd = idMarker;
    }

    const auto& tcs = ThemeColors::current();
    ImVec4 treeTextColor = tcs.filterBrowserTreeText;
    if (matchesSearch) {
        treeTextColor = tcs.filterBrowserSearchHitText;
    }
    ImDrawList* treeDrawList = ImGui::GetWindowDrawList();
    ImDrawListSplitter treeBgSplitter;
    treeBgSplitter.Split(treeDrawList, 2);
    treeBgSplitter.SetCurrentChannel(treeDrawList, 1);

    ImGui::PushStyleColor(ImGuiCol_Text, modernRow ? ImVec4(0, 0, 0, 0) : treeTextColor);

    // 禁用默认高亮，减少 Overdraw
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));

    const bool databaseRow = modernRow && mode == FolderTreeSelectionMode::DatabaseFilter;
    const float arrowWidth = modernRow ? modernRow->sideInset + modernRow->chevronZone : ImGui::GetTreeNodeToLabelSpacing();
    bool nodeOpen;
    if (modernRow) {
        nodeOpen = TreeNodeFolderRow(labelBuf, flags, *modernRow, databaseRow);
    } else {
        nodeOpen = ImGui::TreeNodeEx(labelBuf, flags);
    }

    ImGui::PopStyleColor(4);

    const double now = ImGui::GetTime();
    const float locateStrength = locate ? locate->Strength(folder.path, now) : 0.0f;

    // 手动绘制搜索命中 / 选中 / 待确认(pending) / 定位高亮 / 悬停背景
    const ImVec2 rowMin = ImGui::GetItemRectMin();
    const ImVec2 rowMax = ImGui::GetItemRectMax();
#if ARIS_PREVIEW_ISOLATION && AURA_BUILD_DIAGNOSTICS && !AURA_INTERNAL_BETA
    if (expansionSeed && !nested && hasChildren && ImGui::IsItemVisible()) {
        const ImVec4 toggle(rowMin.x, rowMin.y, rowMin.x + arrowWidth, rowMax.y);
        state.qaFilterUiRects["folder_tree_root_toggle"] = toggle;
        if (nodeOpen) state.qaFilterUiRects["folder_tree_root_open"] = toggle;
        else state.qaFilterUiRects.erase("folder_tree_root_open");
    }
#endif
    const bool rowHovered = ImGui::IsItemHovered();
    const bool hasStateFill = isSelected || isPending || rowHovered;
    const bool roseDatabaseRow = modernRow && mode == FolderTreeSelectionMode::DatabaseFilter &&
                                 state.settings.theme == AppTheme::RoseCedar;
    const FolderTreeRowColors rowColors = MakeFolderTreeRowColors(isSelected, isPending, rowHovered, roseDatabaseRow);
    const ImVec4& searchCol = rowColors.search;
    const ImVec4& stateCol = rowColors.state;

    if (modernRow) {
        const ImU32 locateFillCol = locateStrength > 0.0f
            ? ImGui::GetColorU32(ImVec4(tcs.filterBrowserLocateTint.x, tcs.filterBrowserLocateTint.y,
                                        tcs.filterBrowserLocateTint.z, 0.44f * locateStrength))
            : 0;
        DrawFolderTreeRowModern(treeDrawList, *modernRow, rowMin, rowMax,
                                hasChildren, nodeOpen, true, mode == FolderTreeSelectionMode::DatabaseFilter,
                                matchesSearch, ImGui::GetColorU32(searchCol),
                                hasStateFill, ImGui::GetColorU32(stateCol),
                                rowColors.chevron, rowColors.icon, ImGui::GetColorU32(treeTextColor),
                                labelTextBegin, labelTextEnd, locateFillCol);
    } else if (matchesSearch || hasStateFill) {
        const float arrowWidth = ImGui::GetTreeNodeToLabelSpacing();
        ImVec2 rMin = rowMin;
        ImVec2 rMax = rowMax;
        rMin.x += arrowWidth;
        treeBgSplitter.SetCurrentChannel(treeDrawList, 0);
        if (matchesSearch) {
            treeDrawList->AddRectFilled(rMin, rMax, ImGui::GetColorU32(searchCol), 3.0f);
        }
        if (hasStateFill) {
            treeDrawList->AddRectFilled(rMin, rMax, ImGui::GetColorU32(stateCol), 3.0f);
        }
        treeBgSplitter.SetCurrentChannel(treeDrawList, 1);
    }

    treeBgSplitter.Merge(treeDrawList);

#if ARIS_PREVIEW_ISOLATION
    if (ThemeInspector::IsCollecting() && ImGui::IsItemVisible()) {
        const std::string marker = (mode == FolderTreeSelectionMode::DatabaseFilter
            ? "folder.remove.node.library:" : "folder.remove.node.playlist:") + folder.path;
        ThemeInspector::RegisterLastItem(marker.c_str());
    }
#endif

    // 自动滚动：只要绘制到目标节点就滚动到视口中间（不要求已选中，否则定位后不会滚动）
    if (!scrollTarget.empty() && folder.path == scrollTarget) {
        ImGui::SetScrollHereY(0.5f);  // 0.5 = 目标行出现在视口垂直中间
        ImGui::SetScrollX(0.0f);      // 水平滚动到最左，确保深层子文件夹名称可见
        if (locating) {
            locate->MarkScrolled(folder.path, now);
        } else {
            state.folderTreeScrollTarget.clear();
        }
    }

    // 4. 交互优化：防抖与 I/O 优先级抢占
    if (databaseRow ? DatabaseFolderRowInput::SelectClicked(hasChildren, arrowWidth)
                    : ImGui::IsItemClicked() && ImGui::GetIO().MousePos.x > ImGui::GetItemRectMin().x + arrowWidth) {
        if (mode == FolderTreeSelectionMode::PlaylistFilter) {
            SelectPlaylistFolderFilter(state, folder.path);
        } else {
            // Database scope keeps the deferred folder-switch handshake.
            state.uiState.pendingFolderPath = folder.path;
            state.uiState.pendingFolderTime = ImGui::GetTime();
            state.preferDeferredCountForNextRefresh = true;

            // Keep cover-wall facets alive until the refreshed result set swaps in.
            aura::cover_wall::RequestDisplayRefresh(state);

            // Preempt background waveform work before the database refresh.
            state.clearPendingWaveforms();

            // Preserve navigation history before applying the folder filter.
            state.pushViewState();
        }
    }

    if (ImGui::IsItemHovered() && !folder.path.empty()) {
        HarkenSearch::SetTooltip("%s", folder.path.c_str());
    }

    // Folder-tree rows do not accept AUDIO_FILES drag payloads.
    // 禁止从播放列表或主波形区域拖动音效到侧边栏文件夹进行归类
    // 唯一合法的归类方式：仅保留右键菜单操作
    // 这样设计可以防止用户在快速操作（如拖入 DAW）时误触文件夹归类
    // 注意：此处不添加 BeginDragDropTarget，确保文件夹树不具备"磁性"

    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
        MaybePausePlaybackOnInScopeDragStart();
        ImGui::SetDragDropPayload("FOLDER_PATH", folder.path.c_str(), (int)(folder.path.size() + 1));
        // T2.5: drag preview text uses display name (raw case)
        ImGui::Text(L(Misc_CategorizeFolder),
                    !folder.displayName.empty() ? folder.displayName.c_str() : folder.name.c_str());
        ImGui::EndDragDropSource();
    }

    // 右键菜单：路径查新 / 添加快捷方式
    if (ImGui::BeginPopupContextItem(folder.path.c_str())) {
        if (ImGui::MenuItem(L(Scan_QuickScan))) {
            PrepareQuickScanDialogForPath(state, folder.path);
        }
        if (ImGui::MenuItem(L(Misc_ClearFolderCache), nullptr, false,
                            !state.folderRemoval.Active() && !state.dbSwitchInProgress)) {
            if (mode == FolderTreeSelectionMode::DatabaseFilter) {
                RequestRemoveFolderFromDatabase(state, folder.path);
            } else {
                g_pendingClearCachePath = folder.path;
                g_pendingClearCacheConfirm = true;
                g_pendingClearCacheDbGeneration = state.backfillDbGeneration;
            }
        }
        ThemeInspector::RegisterLastItem(mode == FolderTreeSelectionMode::DatabaseFilter
            ? "folder.remove.menu.library" : "folder.remove.menu.playlist");
        if (ImGui::MenuItem(L(Misc_AddToQuickNav))) {
            // T2.5: shortcut name uses display name so user sees raw case
            const std::string& shortcutName =
                !folder.displayName.empty() ? folder.displayName : folder.name;
            if (AddFolderShortcutIfMissing(state, shortcutName, folder.path)) {
                MarkSettingsDirty(state);
            }
        }
        ImGui::EndPopup();
    }

    if (nodeOpen && hasChildren) {
        ImGui::Indent();
        // Search-mode subtree visibility:
        //  - Ancestor-chain nodes keep search filtering on their descendants
        //    (only nodes in folderSearchHits render).
        //  - Direct-hit nodes reveal their FULL subtree once expanded — the user
        //    explicitly drilled in, so we honor "show me what's under this match".
        //    Children stay collapsed by default (shouldAutoOpen disables itself
        //    in reveal mode), so the user keeps control of further expansion.
        const bool revealChildren = revealSubtree || isSearchTerminalHit;
        for (const auto& sub : folder.subfolders) {
            RenderFolderTreeNode(state, sub, search, mode, revealChildren, modernRow, true, locate, expansionSeed);
        }
        ImGui::Unindent();
    }
}
