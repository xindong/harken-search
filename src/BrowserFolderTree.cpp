// 文件浏览器左侧的磁盘目录树：逐级读取子目录、后台搜索、定位当前目录、右键菜单；
// 以及两棵文件夹树共用的外框（相关路径、工具栏、列表）。
// 函数体从 main.cpp 原样搬来；入口说明见 BrowserFolderTree.h。

#include "BrowserFolderTree.h"

#include "AppState.h"
#include "BrowserNavigation.h"
#include "BrowserSystemFolderSearchPolicy.h"
#include "BrowserSystemFolderSearchRuntime.h"
#include "FileBrowser.h"
#include "FolderTreeControls.h"
#include "FolderTreeRow.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "MainPathText.h"
#include "PathUtils.h"
#include "Theme.h"
#include "ThemeModuleColors.h"
#include "TransientScrollbarHost.h"
#include "Utils.h"
#include "WindowsMain.h"
#include "WorkspaceSplitters.h"
#include "platform/filesystem.h"
#include "platform/system.h"

#include "imgui.h"

#include <algorithm>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

struct BrowserSystemFolderCacheEntry {
    bool loaded = false;
    bool loadFailed = false;
    std::vector<std::pair<std::string, std::string>> children;
};

static char g_browserSystemFolderSearchBuffer[128] = "";
static std::string g_browserSystemFolderSearchFocusRoot;
static std::string g_browserSystemFolderSearchSubmittedQuery;
static std::string g_browserSystemFolderSearchSubmittedFocusPath;
static std::vector<aura::browser::SystemFolderSearchHit> g_browserSystemFolderSearchResults;
static aura::browser::SystemFolderSearchRuntime g_browserSystemFolderSearchRuntime;
static bool g_browserSystemFolderSearchTruncated = false;
static std::string g_browserSystemFolderTreeScrollTarget;
static std::string g_browserSystemFolderRelatedPath;
static bool g_browserSystemFolderTreeExpandSearchHitsOnce = false;
static bool g_browserSystemFolderSearchNeedsFirstHitReveal = false;
static bool g_browserSystemFolderTreeCollapseAll = false;

static std::unordered_map<std::string, BrowserSystemFolderCacheEntry>& BrowserSystemFolderChildrenCache() {
    static std::unordered_map<std::string, BrowserSystemFolderCacheEntry> cache;
    return cache;
}

static void ResetBrowserSystemFolderTreeCache() {
    BrowserSystemFolderChildrenCache().clear();
}

static void SetBrowserSystemFolderSearchFocusRoot(const std::string& folderPath) {
    g_browserSystemFolderSearchFocusRoot = HarkenSearch::CanonicalFolderPath(folderPath);
}

static void ClearBrowserSystemFolderSearchState() {
    g_browserSystemFolderSearchRuntime.Cancel();
    g_browserSystemFolderSearchTruncated = false;
    g_browserSystemFolderSearchResults.clear();
    g_browserSystemFolderSearchSubmittedQuery.clear();
    g_browserSystemFolderSearchSubmittedFocusPath.clear();
    g_browserSystemFolderTreeScrollTarget.clear();
    g_browserSystemFolderRelatedPath.clear();
    g_browserSystemFolderTreeExpandSearchHitsOnce = false;
    g_browserSystemFolderSearchNeedsFirstHitReveal = false;
}

static BrowserSystemFolderCacheEntry& GetBrowserSystemFolderChildren(const std::string& folderPath) {
    auto& cache = BrowserSystemFolderChildrenCache();
    BrowserSystemFolderCacheEntry& entry = cache[folderPath];
    if (entry.loaded) {
        return entry;
    }

    entry.loaded = true;
    entry.loadFailed = false;
    try {
        Platform::FileSystem::DirectoryIterator iterator;
        if (!iterator.Open(folderPath, false, true)) {
            entry.loadFailed = true;
            return entry;
        }
        Platform::FileSystem::DirectoryEntry child;
        std::string iteratorError;
        while (iterator.Next(child, &iteratorError) ==
               Platform::FileSystem::DirectoryReadStatus::Entry) {
            if (!child.isDirectory) continue;
            std::string childPath = child.pathUtf8;
            std::string childName;
            try { childName = BaseNameFromUtf8Path(childPath); } catch (...) {}
            if (childName.empty()) {
                childName = childPath;
            }
            entry.children.push_back({childPath, childName});
        }
        if (!iteratorError.empty()) entry.loadFailed = true;
        std::sort(entry.children.begin(), entry.children.end(),
                  [](const auto& a, const auto& b) {
                      std::string aLower = a.second;
                      std::string bLower = b.second;
                      std::transform(aLower.begin(), aLower.end(), aLower.begin(), ::tolower);
                      std::transform(bLower.begin(), bLower.end(), bLower.begin(), ::tolower);
                      if (aLower == bLower) return a.first < b.first;
                      return aLower < bLower;
                  });
    } catch (...) {
        entry.loadFailed = true;
        entry.children.clear();
    }
    return entry;
}

static std::vector<aura::browser::SystemFolderSearchRoot> BrowserSystemFolderSearchRoots(const std::string& focusPath) {
    std::vector<aura::browser::SystemFolderSearchRoot> roots;
    std::unordered_set<std::string> seen;
    auto addRoot = [&](const std::string& path, const std::string& fallbackName) {
        if (path.empty()) return;
        const std::string canonical = HarkenSearch::CanonicalFolderPath(path);
        if (canonical.empty() || seen.count(canonical) > 0) return;
        std::string name;
        try { name = BaseNameFromUtf8Path(path); } catch (...) {}
        if (name.empty()) name = fallbackName.empty() ? path : fallbackName;
        roots.push_back({path, name});
        seen.insert(canonical);
    };

    const std::string canonicalFocus = HarkenSearch::CanonicalFolderPath(focusPath);
    if (!canonicalFocus.empty()) {
        addRoot(focusPath, focusPath);
        return roots;
    }

    for (const auto& root : BrowserSystemFolderRoots()) {
        addRoot(root.first, root.second);
    }
    return roots;
}

static void PollBrowserSystemFolderSearchTask() {
    aura::browser::SystemFolderSearchSnapshot snapshot;
    if (!g_browserSystemFolderSearchRuntime.Poll(snapshot)) {
        return;
    }
    g_browserSystemFolderSearchResults = std::move(snapshot.results);
    g_browserSystemFolderSearchTruncated = snapshot.truncated;
    if (g_browserSystemFolderSearchNeedsFirstHitReveal &&
        !g_browserSystemFolderSearchResults.empty()) {
        g_browserSystemFolderTreeScrollTarget = HarkenSearch::CanonicalFolderPath(g_browserSystemFolderSearchResults.front().path);
        g_browserSystemFolderTreeExpandSearchHitsOnce = true;
        g_browserSystemFolderSearchNeedsFirstHitReveal = false;
    }
}

static size_t BrowserSystemFolderSearchVisitedCount() {
    return g_browserSystemFolderSearchRuntime.VisitedCount();
}

static void RunBrowserSystemFolderSearchIfNeeded(bool forceRestart = false, const std::string& focusPath = std::string()) {
    PollBrowserSystemFolderSearchTask();

    const std::string query = TrimCopy(g_browserSystemFolderSearchBuffer);
    const std::string canonicalFocusPath = HarkenSearch::CanonicalFolderPath(focusPath);
    if (!forceRestart &&
        query == g_browserSystemFolderSearchSubmittedQuery &&
        canonicalFocusPath == g_browserSystemFolderSearchSubmittedFocusPath) {
        return;
    }

    g_browserSystemFolderSearchSubmittedQuery = query;
    g_browserSystemFolderSearchSubmittedFocusPath = canonicalFocusPath;
    g_browserSystemFolderSearchRuntime.Cancel();
    g_browserSystemFolderSearchTruncated = false;
    g_browserSystemFolderSearchResults.clear();
    g_browserSystemFolderTreeExpandSearchHitsOnce = false;
    g_browserSystemFolderSearchNeedsFirstHitReveal = false;

    if (query.empty()) {
        return;
    }

    g_browserSystemFolderSearchNeedsFirstHitReveal = true;

    const auto roots = BrowserSystemFolderSearchRoots(focusPath);
    g_browserSystemFolderSearchRuntime.Start(query, roots);
}

static void PrimeBrowserSystemFolderPathChain(const std::string& folderPath) {
    const auto chain = aura::browser::BuildSystemFolderPathChain(folderPath);
    for (const auto& part : chain) {
        if (!part.first.empty()) {
            (void)GetBrowserSystemFolderChildren(part.first);
        }
    }
}

void LocateBrowserSystemFolderPath(const std::string& folderPath) {
    if (folderPath.empty()) {
        return;
    }
    SetBrowserSystemFolderSearchFocusRoot(folderPath);
    PrimeBrowserSystemFolderPathChain(folderPath);
    g_browserSystemFolderTreeScrollTarget = HarkenSearch::CanonicalFolderPath(folderPath);
}

// Browser tree rows: same opener and painter as the database tree, driven by Browser state.
static bool BeginBrowserFolderRow(const char* label, ImGuiTreeNodeFlags flags, FolderTreeRowMetrics& m) {
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_HeaderActive, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Header, ImVec4(0, 0, 0, 0));
    const bool open = TreeNodeFolderRow(label, flags | ImGuiTreeNodeFlags_FramePadding, m, true);
    ImGui::PopStyleColor(4);
    return open;
}

static void PaintBrowserFolderRow(const FolderTreeRowMetrics& m, bool hasChildren, bool nodeOpen,
                                  bool selected, bool searchHit, float locateStrength,
                                  bool roseDatabaseStyle, const char* label) {
    const auto& tcs = ThemeColors::current();
    const bool hovered = ImGui::IsItemHovered();
    const FolderTreeRowColors colors = MakeFolderTreeRowColors(selected, false, hovered, roseDatabaseStyle);
    const ImU32 locateFill = locateStrength > 0.0f
        ? ImGui::GetColorU32(ImVec4(tcs.filterBrowserLocateTint.x, tcs.filterBrowserLocateTint.y,
                                    tcs.filterBrowserLocateTint.z, 0.44f * locateStrength))
        : 0;
    DrawFolderTreeRowModern(ImGui::GetWindowDrawList(), m, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                            hasChildren, nodeOpen, true, true,
                            searchHit, ImGui::GetColorU32(colors.search),
                            selected || hovered, ImGui::GetColorU32(colors.state),
                            colors.chevron, colors.icon,
                            ImGui::GetColorU32(searchHit ? tcs.filterBrowserSearchHitText : tcs.filterBrowserTreeText),
                            label, label + strlen(label), locateFill);
}

static void RenderBrowserSystemFolderContextMenu(AppState& state, const std::string& folderPath) {
    if (ImGui::MenuItem(L(Edit_RevealInExplorer))) {
        Platform::OpenInFileManager(folderPath);
    }
    if (ImGui::MenuItem(L(Browser_BookmarkFolder))) {
        AddBrowserFolderToQuickPaths(state, folderPath);
    }
    if (ImGui::MenuItem(L(Scan_QuickScan))) {
        QueueBrowserFolderScan(state, folderPath);
    }
    if (ImGui::MenuItem(L(Browser_AddFolderToLibrary))) {
        QueueBrowserFolderLibraryAdd(state, folderPath);
    }
}

static void RenderBrowserSystemFolderNode(AppState& state,
                                          const std::string& folderPath,
                                          const std::string& displayName,
                                          aura::folder_tree::controls::LocateFeedback& locate) {
    BrowserSystemFolderCacheEntry& cache = GetBrowserSystemFolderChildren(folderPath);
    const bool hasChildren = !cache.children.empty();
    const std::string currentPath = state.fileBrowser.getCurrentPath();
    const std::string canonicalFolder = HarkenSearch::CanonicalFolderPath(folderPath);
    const std::string canonicalCurrent = HarkenSearch::CanonicalFolderPath(currentPath);
    const bool exactCurrentPath = !canonicalCurrent.empty() && canonicalCurrent == canonicalFolder;
    const bool currentPathMatches =
        exactCurrentPath ||
        (!canonicalCurrent.empty() &&
         aura::browser::IsSystemFolderAncestorOf(canonicalFolder, canonicalCurrent));

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                               ImGuiTreeNodeFlags_SpanAvailWidth |
                               ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (!hasChildren) {
        flags |= ImGuiTreeNodeFlags_Leaf;
    }
    if (exactCurrentPath) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    if (g_browserSystemFolderTreeCollapseAll) {
        ImGui::SetNextItemOpen(false);
    } else if (canonicalFolder != locate.PendingPath() &&
               aura::folder_tree::controls::ContainsPath(canonicalFolder, locate.PendingPath())) {
        ImGui::SetNextItemOpen(true);
    } else if (!g_browserSystemFolderTreeCollapseAll && currentPathMatches) {
        ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    }

    const double now = ImGui::GetTime();
    const float flash = exactCurrentPath ? locate.Strength(canonicalFolder, now) : 0.0f;
    FolderTreeRowMetrics rowMetrics = MakeFolderTreeRowMetrics(ImGui::GetFontSize());
    ImGui::PushID(folderPath.c_str());
    if (hasChildren) {
        ImGui::SetNextItemStorageID(ImHashStr(canonicalFolder.c_str(), 0, ImHashStr("SidebarBrowserFolders")));
    }
    const bool opened = BeginBrowserFolderRow(displayName.c_str(), flags, rowMetrics);
    PaintBrowserFolderRow(rowMetrics, hasChildren, opened, exactCurrentPath, false, flash,
                          state.settings.theme == AppTheme::RoseCedar, displayName.c_str());
    if (ImGui::IsItemToggledOpen() && opened && !folderPath.empty()) {
        g_browserSystemFolderRelatedPath = folderPath;
    }
    if (!g_browserSystemFolderTreeScrollTarget.empty() &&
        g_browserSystemFolderTreeScrollTarget == canonicalFolder) {
        ImGui::ScrollToItem(ImGuiScrollFlags_NoScrollParent);
        g_browserSystemFolderTreeScrollTarget.clear();
        locate.MarkScrolled(canonicalFolder, now);
    }
    if (ImGui::IsItemClicked() && !folderPath.empty()) {
        SetBrowserSystemFolderSearchFocusRoot(folderPath);
        g_browserSystemFolderRelatedPath = folderPath;
        NavigateBrowserToFolder(state, folderPath, state.fileBrowser.getScope());
        RequestBrowserFolderClickAutoplay(state);
    }
    if (HoveredForHelp()) {
        HarkenSearch::SetTooltip("%s", folderPath.c_str());
    }

    if (ImGui::BeginPopupContextItem("##BrowserSystemFolderCtx")) {
        RenderBrowserSystemFolderContextMenu(state, folderPath);
        ImGui::EndPopup();
    }

    if (opened && hasChildren) {
        ImGui::Indent();
        for (const auto& child : cache.children) {
            RenderBrowserSystemFolderNode(state, child.first, child.second, locate);
        }
        ImGui::Unindent();
    }
    ImGui::PopID();
}

static void RenderBrowserSystemFolderTree(AppState& state, aura::folder_tree::controls::LocateFeedback& locate) {
    auto& roots = BrowserSystemFolderRoots();
    for (const auto& root : roots) {
        RenderBrowserSystemFolderNode(state, root.first, root.second, locate);
    }
}

static void RenderBrowserSystemFolderSearchNode(AppState& state,
                                                const aura::browser::SystemFolderSearchTreeNode& node) {
    const std::string currentPath = state.fileBrowser.getCurrentPath();
    const std::string canonicalFolder = HarkenSearch::CanonicalFolderPath(node.path);
    const std::string canonicalCurrent = HarkenSearch::CanonicalFolderPath(currentPath);
    const bool exactCurrentPath = !canonicalCurrent.empty() && canonicalCurrent == canonicalFolder;

    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow |
                               ImGuiTreeNodeFlags_SpanAvailWidth |
                               ImGuiTreeNodeFlags_NoTreePushOnOpen;
    if (node.children.empty()) {
        flags |= ImGuiTreeNodeFlags_Leaf;
    }
    if (exactCurrentPath) {
        flags |= ImGuiTreeNodeFlags_Selected;
    }
    const bool shouldAutoOpen =
        g_browserSystemFolderTreeExpandSearchHitsOnce && !node.children.empty();
    if (shouldAutoOpen) {
        ImGui::SetNextItemOpen(true);
    }

    FolderTreeRowMetrics rowMetrics = MakeFolderTreeRowMetrics(ImGui::GetFontSize());
    ImGui::PushID(node.path.c_str());
    if (!node.children.empty()) {
        ImGui::SetNextItemStorageID(ImHashStr(canonicalFolder.c_str(), 0, ImHashStr("SidebarBrowserSearchResults")));
    }
    const bool opened = BeginBrowserFolderRow(node.displayName.c_str(), flags, rowMetrics);
    PaintBrowserFolderRow(rowMetrics, !node.children.empty(), opened, exactCurrentPath, node.directHit, 0.0f,
                          state.settings.theme == AppTheme::RoseCedar, node.displayName.c_str());

    if (!g_browserSystemFolderTreeScrollTarget.empty() &&
        g_browserSystemFolderTreeScrollTarget == canonicalFolder) {
        // Revealing a search hit must not pan the sidebar that holds the editor.
        ImGui::ScrollToItem(ImGuiScrollFlags_NoScrollParent);
        g_browserSystemFolderTreeScrollTarget.clear();
    }
    if (ImGui::IsItemClicked() && !node.path.empty()) {
        g_browserSystemFolderRelatedPath = node.path;
        NavigateBrowserToFolder(state, node.path, state.fileBrowser.getScope());
        RequestBrowserFolderClickAutoplay(state);
    }
    if (HoveredForHelp()) {
        HarkenSearch::SetTooltip("%s", node.path.c_str());
    }
    if (ImGui::BeginPopupContextItem("##BrowserSystemFolderSearchCtx")) {
        RenderBrowserSystemFolderContextMenu(state, node.path);
        ImGui::EndPopup();
    }
    if (ImGui::IsItemToggledOpen() && opened && !node.path.empty()) {
        g_browserSystemFolderRelatedPath = node.path;
    }
    if (opened && !node.children.empty()) {
        ImGui::Indent();
        for (const auto& child : node.children) {
            RenderBrowserSystemFolderSearchNode(state, child.second);
        }
        ImGui::Unindent();
    }
    ImGui::PopID();
}

static void RenderBrowserSystemFolderSearchTree(AppState& state) {
    const auto roots = aura::browser::BuildSystemFolderSearchTree(
        g_browserSystemFolderSearchResults);
    if (g_browserSystemFolderSearchRuntime.Busy()) {
        ImGui::TextDisabled(L(Main_FileCountsFmt),
                            L(Msg_Loading),
                            g_browserSystemFolderSearchResults.size(),
                            BrowserSystemFolderSearchVisitedCount());
        ImGui::Spacing();
    }
    if (roots.empty()) {
        ImGui::TextDisabled("%s", g_browserSystemFolderSearchRuntime.Busy() ? L(Msg_Loading) : L(Nav_NoRelatedPaths));
        return;
    }
    for (const auto& root : roots) {
        RenderBrowserSystemFolderSearchNode(state, root.second);
    }
    g_browserSystemFolderTreeExpandSearchHitsOnce = false;
}

void ShowBrowserCurrentPathContextMenu(AppState& state,
                                              const std::string& currentPath,
                                              bool canNavigateUp) {
    if (currentPath.empty()) {
        return;
    }
    if (ImGui::BeginPopupContextItem("##BrowserCurrentPathCtx")) {
        if (canNavigateUp && ImGui::MenuItem(L(Filter_ParentDir))) {
            state.fileBrowser.navigateUp();
            SyncBrowserPathBuffer(state);
        }
        if (ImGui::MenuItem(L(Filter_OpenFolder))) {
            std::string folder = OpenFolderDialog(g_hwnd);
            if (!folder.empty()) {
                NavigateBrowserToFolder(state, folder, state.fileBrowser.getScope());
            }
        }
        ImGui::Separator();
        if (ImGui::MenuItem(L(Edit_RevealInExplorer))) {
            Platform::OpenInFileManager(currentPath);
        }
        if (ImGui::MenuItem(L(Browser_BookmarkFolder))) {
            AddBrowserFolderToQuickPaths(state, currentPath);
        }
        if (ImGui::MenuItem(L(Scan_QuickScan))) {
            QueueBrowserFolderScan(state, currentPath);
        }
        if (ImGui::MenuItem(L(Browser_AddFolderToLibrary))) {
            QueueBrowserFolderLibraryAdd(state, currentPath);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(L(Ctx_CopyFolderPath))) {
            ImGui::SetClipboardText(currentPath.c_str());
        }
        ImGui::EndPopup();
    }
}

static ExplorerShellCapabilities BrowserExplorerCapabilities() {
    return ExplorerShellCapabilities{true};
}

static ExplorerShellCapabilities DatabaseExplorerCapabilities() {
    return ExplorerShellCapabilities{true};
}

ExplorerSource BrowserExplorerSource() {
    return ExplorerSource{
        BrowserExplorerCapabilities(),
        "##BrowserRelatedPathsBox",
        "##BrowserRelatedPathsTreeSplitter",
        "##BrowserFolderSearch",
        "##BrowserSidebarRefreshBtn",
        "##BrowserLocateCurrentFolderBtn",
        "##BrowserSystemFolderTree"};
}

ExplorerSource DatabaseExplorerSource() {
    return ExplorerSource{
        DatabaseExplorerCapabilities(),
        "##RelatedPathsBox",
        "##RelatedPathsTreeSplitter",
        "##FolderSearch",
        "##SidebarRefreshBtn",
        "##LocateBtn",
        "FolderTree"};
}

void RenderRelatedPathsExplorerPane(
    AppState& state,
    const char* childId,
    const char* splitterId,
    float minHeight,
    float maxHeight,
    const ExplorerShellCapabilities& capabilities,
    const std::function<void()>& renderRows)
{
    state.settings.sidebarRelatedPathsHeight = std::clamp(
        state.settings.sidebarRelatedPathsHeight,
        minHeight,
        maxHeight);
    const ThemeColorScheme& theme = ThemeColors::current();
    const ThemeModuleColors modules = ResolveThemeModuleColors(theme);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, modules.filterBrowser.background);
    ImGui::PushStyleColor(ImGuiCol_Border, modules.filterBrowser.outline);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f, 6.0f));
    BeginTransientScrollbarChild(
        childId,
        ImVec2(0, state.settings.sidebarRelatedPathsHeight),
        true,
        ImGuiWindowFlags_AlwaysVerticalScrollbar);
    renderRows();
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
    if (capabilities.canResizeRelatedPaths) {
        if (HorizontalSplitter(
                splitterId,
                &state.settings.sidebarRelatedPathsHeight,
                minHeight,
                maxHeight,
                0.0f,
                true)) {
            MarkSettingsDirty(state);
        }
    } else {
        ImGui::Dummy(ImVec2(0.0f, 4.0f));
    }
}

void RenderFolderTreeExplorerList(
    const char* childId,
    float treeH,
    bool collapseAll,
    bool useRoundedChrome,
    ImGuiStorage& expansionStorage,
    const std::function<void()>& renderRows)
{
    const ThemeColorScheme& theme = ThemeColors::current();
    const ThemeModuleColors modules = ResolveThemeModuleColors(theme);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, modules.filterBrowser.background);
    ImGui::PushStyleColor(ImGuiCol_Border, modules.filterBrowser.outline);
    int styleVars = 0;
    if (useRoundedChrome) {
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 7.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 6.0f));
        styleVars = 2;
    }
    BeginTransientScrollbarChild(childId, ImVec2(-1, treeH), true);
    ImGuiStorage* previousStorage = ImGui::GetStateStorage();
    ImGui::SetStateStorage(&expansionStorage);
    if (collapseAll) {
        expansionStorage.Clear();
    }
    renderRows();
    ImGui::SetStateStorage(previousStorage);
    ImGui::EndChild();
    if (styleVars > 0) {
        ImGui::PopStyleVar(styleVars);
    }
    ImGui::PopStyleColor(2);
}

void RenderExplorerShell(
    const std::function<void()>& renderRelatedPaths,
    const std::function<void()>& renderToolbar,
    const std::function<void()>& renderTreeList)
{
    renderRelatedPaths();
    renderToolbar();
    renderTreeList();
}

void RenderBrowserFolderTreeSidebarPanel(
    AppState& state, aura::folder_tree::controls::Interaction& controls) {
    constexpr float kBrowserSidebarTreeMinHeight = 140.0f;
    constexpr float kBrowserRelatedPathsMinHeight = 72.0f;
    const std::string currentBrowserPath = state.fileBrowser.getCurrentPath();
    RunBrowserSystemFolderSearchIfNeeded(false, g_browserSystemFolderSearchFocusRoot);

    const float relatedPathsMaxHeight = std::max(
        kBrowserRelatedPathsMinHeight,
        ImGui::GetContentRegionAvail().y - kBrowserSidebarTreeMinHeight - 8.0f);

    const std::string canonicalCurrent = HarkenSearch::CanonicalFolderPath(currentBrowserPath);
    const auto& roots = BrowserSystemFolderRoots();
    const bool canLocateCurrent = std::any_of(roots.begin(), roots.end(), [&canonicalCurrent](const auto& root) {
        return aura::folder_tree::controls::ContainsPath(HarkenSearch::CanonicalFolderPath(root.first), canonicalCurrent);
    });
    const ExplorerSource browserSource = BrowserExplorerSource();
    const ExplorerShellCapabilities browserCaps = browserSource.capabilities;
    RenderExplorerShell(
        [&state, relatedPathsMaxHeight, browserSource, browserCaps, kBrowserRelatedPathsMinHeight]() {
            if (!state.settings.showRelatedPaths) {
                ImGui::TextDisabled("%s", L(Nav_FolderSearch));
                return;
            }
            ImGui::TextDisabled("%s", L(Nav_RelatedPaths));
            if (!g_browserSystemFolderRelatedPath.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled(L(Main_DotPrefixFmt), g_browserSystemFolderRelatedPath.c_str());
            }
            RenderRelatedPathsExplorerPane(
                state,
                browserSource.relatedPathsChildId,
                browserSource.relatedPathsSplitterId,
                kBrowserRelatedPathsMinHeight,
                relatedPathsMaxHeight,
                browserCaps,
                [&state]() {
                    // Browser folder search mirrors the database folder-tree contract:
                    // the search box filters/expands the tree below, while this pane remains
                    // reserved for actual related-path facets. Do not render current-path or
                    // search-hit rows here, otherwise the Browser sidebar diverges from the DB
                    // folder-tree semantics and looks like a second result list.
                    if (g_browserSystemFolderRelatedPath.empty()) {
                        return;
                    }
                    BrowserSystemFolderCacheEntry& relatedChildren =
                        GetBrowserSystemFolderChildren(g_browserSystemFolderRelatedPath);
                    for (const auto& child : relatedChildren.children) {
                        ImGui::PushID(child.first.c_str());
                        if (ImGui::Selectable(child.second.c_str(), false, ImGuiSelectableFlags_SpanAvailWidth)) {
                            g_browserSystemFolderRelatedPath = child.first;
                            NavigateBrowserToFolder(state, child.first, state.fileBrowser.getScope());
                            RequestBrowserFolderClickAutoplay(state);
                        }
                        if (HoveredForHelp()) {
                            HarkenSearch::SetTooltip("%s", child.first.c_str());
                        }
                        if (ImGui::BeginPopupContextItem("##BrowserRelatedFolderCtx")) {
                            RenderBrowserSystemFolderContextMenu(state, child.first);
                            ImGui::EndPopup();
                        }
                        ImGui::PopID();
                    }
                });
        },
        [&state, &controls, &currentBrowserPath, canLocateCurrent, browserSource]() {
            RenderFolderTreeExplorerToolbar(
                browserSource.searchId,
                L(Filter_SearchFolder),
                g_browserSystemFolderSearchBuffer,
                sizeof(g_browserSystemFolderSearchBuffer),
                browserSource.refreshId,
                g_browserSystemFolderSearchRuntime.Busy(),
                browserSource.locateId,
                canLocateCurrent,
                controls.refresh,
                []() {
                    g_browserSystemFolderSearchBuffer[0] = '\0';
                    RunBrowserSystemFolderSearchIfNeeded(true, g_browserSystemFolderSearchFocusRoot);
                },
                [&controls]() {
                    g_browserSystemFolderTreeCollapseAll = true;
                    g_browserSystemFolderSearchBuffer[0] = '\0';
                    g_browserSystemFolderSearchFocusRoot.clear();
                    ResetBrowserSystemFolderTreeCache();
                    ClearBrowserSystemFolderSearchState();
                    controls.locate = {};
                },
                [&controls, &currentBrowserPath]() {
                    g_browserSystemFolderSearchBuffer[0] = '\0';
                    SetBrowserSystemFolderSearchFocusRoot(currentBrowserPath);
                    RunBrowserSystemFolderSearchIfNeeded(true, g_browserSystemFolderSearchFocusRoot);
                    LocateBrowserSystemFolderPath(currentBrowserPath);
                    controls.locate.Request(g_browserSystemFolderTreeScrollTarget);
                },
                canLocateCurrent ? L(Browser_LocateCurrentFolder) : L(Browser_NoCurrentFolderToLocate),
                &state);
        },
        [&state, &controls, browserSource]() {
            ImGui::Dummy(ImVec2(0.0f, 2.0f));
            float treeH = ImGui::GetContentRegionAvail().y;
            if (treeH < 60.0f) {
                treeH = 60.0f;
            }
            const std::string searchQuery = TrimCopy(g_browserSystemFolderSearchBuffer);
            if (!searchQuery.empty() && g_browserSystemFolderSearchRuntime.Busy()) {
                ImGui::TextDisabled(L(Main_FileCountsFmt),
                                    L(Msg_Loading),
                                    g_browserSystemFolderSearchResults.size(),
                                    BrowserSystemFolderSearchVisitedCount());
            }
            ReadingTextScope _readingTree;
            const FolderTreeRowMetrics browserRowMetrics = MakeFolderTreeRowMetrics(ImGui::GetFontSize());
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_IndentSpacing, browserRowMetrics.iconWidth * (11.25f / 17.0f));
            static ImGuiStorage browserExpansion;
            RenderFolderTreeExplorerList(
                browserSource.treeListChildId,
                treeH,
                g_browserSystemFolderTreeCollapseAll,
                false,
                browserExpansion,
                [&state, &controls, searchQuery]() {
                    if (!searchQuery.empty()) {
                        RenderBrowserSystemFolderSearchTree(state);
                    } else {
                        RenderBrowserSystemFolderTree(state, controls.locate);
                    }
                });
            ImGui::PopStyleVar(2);
            g_browserSystemFolderTreeCollapseAll = false;
            if (g_browserSystemFolderTreeScrollTarget == controls.locate.PendingPath()) {
                g_browserSystemFolderTreeScrollTarget.clear();
            }
        });
}
