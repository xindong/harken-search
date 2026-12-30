#pragma once

// 播放列表的操作：打开列表、拖入文件/文件夹/封面、快捷栏的排序和显隐、复制和改名、按文件夹筛选。
// 快捷栏本身的绘制在 PlaylistQuickBar.h。只在 UI 线程调用。

#include "BuildConfig.h"

#include "imgui.h"

#include <cstdint>
#include <string>

struct AppState;
struct AudioRecord;
struct Playlist;

// ---- 打开播放列表 ----

// 切到播放列表视图并重新查询。aggregatedView 用于文件夹型列表，显示所有子列表的合集
void ActivatePlaylistView(AppState& state,
                          int64_t playlistId,
                          bool aggregatedView,
                          bool resetFolderFilter = true,
                          int64_t expandedFolderId = -1);

// 只重新查询，不改合集标记和展开状态
void LoadPlaylistFiltered(AppState& state, int64_t playlistId, bool resetFolderFilter = false);

// “全部播放列表”视图
void LoadPlaylistLibraryFiltered(AppState& state);

// 打开耗时的诊断记录：请求、结果到达、第一帧。非诊断构建里是空函数
#if AURA_BUILD_DIAGNOSTICS
void BeginPlaylistOpenDiagnostics(bool library);
void MarkPlaylistOpenApplied();
void MarkPlaylistOpenFrame();
#else
inline void BeginPlaylistOpenDiagnostics(bool) {}
inline void MarkPlaylistOpenApplied() {}
inline void MarkPlaylistOpenFrame() {}
#endif

// ---- 播放列表里的文件夹筛选 ----

void SelectPlaylistFolderFilter(AppState& state, const std::string& folderPath);
void ClearPlaylistFolderFilter(AppState& state);

// 数据没变时直接返回 false
bool RefreshPlaylistFolderHierarchy(AppState& state, int64_t playlistId);

// ---- 右键拖动结果行到播放列表 ----

// 记下要拖的文件；拖动过程和提示的状态在 g_playlistQuickDrag（PlaylistQuickBar.h）
void ArmPlaylistQuickDragForRecord(const AppState& state, int rowIndex, const AudioRecord& record);
void AddPlaylistQuickDragToPlaylist(AppState& state, int64_t playlistId);
void ClearPlaylistQuickDrag();
void DrawPlaylistQuickDragPreview();

// ---- 拖放加入播放列表 ----

// 加入成功返回 true，并更新列表上的数量；diagLabel 只用于诊断日志
bool AddFileIdsToPlaylist(AppState& state,
                          int64_t playlistId,
                          const int64_t* ids,
                          int count,
                          const char* diagLabel);
bool AddFolderPathToPlaylist(AppState& state,
                             int64_t playlistId,
                             const char* folderPath,
                             const char* diagLabel);

// 封面下超过 500 个文件时先弹确认，此时也返回 true
bool AddCoverTileMembershipToPlaylist(AppState& state,
                                      int64_t playlistId,
                                      const std::string& playlistName,
                                      const std::string& tileIdentityKey,
                                      const char* diagLabel);

// 只更新内存里的数量（含上级文件夹），不写数据库
void RefreshPlaylistTargetAfterDrop(AppState& state, int64_t playlistId, int addedCount);

void DrawPlaylistDropTargetHighlight(ImDrawList* dl,
                                     const ImVec2& p0,
                                     const ImVec2& p1,
                                     const ImVec4& accent,
                                     float rounding,
                                     bool expandCue);

// 拖动进行中或刚结束的一小段时间里，不弹播放列表的右键菜单
bool IsPlaylistContentDragActive();
bool ShouldSuppressPlaylistContextPopup();

// ---- 快捷栏 ----

// 把 state.playlists 按保存的顺序排好；顺序没变时直接返回
void ApplyPlaylistQuickBarOrder(AppState& state);
// 反过来把当前顺序写进设置，不落盘
void PersistPlaylistQuickBarOrderFromCurrent(AppState& state);

void SetPlaylistQuickBarVisible(AppState& state, bool visible);
bool IsPlaylistShownInQuickBar(const AppState& state, int64_t playlistId);
bool SetPlaylistShownInQuickBar(AppState& state, int64_t playlistId, bool visible);

// 列表行右侧“在快捷栏显示/隐藏”的眼睛图标
void DrawPlaylistQuickBarEyeIcon(ImDrawList* dl, ImVec2 center, bool visible, ImU32 strokeCol, ImU32 accentCol);

// ---- 复制和改名 ----

// 复制后切到新列表；返回新列表 ID，失败返回 -1
int64_t CopyPlaylistFromUi(AppState& state, const Playlist& playlist);
bool OpenPlaylistRenameDialog(AppState& state, const Playlist& playlist);
