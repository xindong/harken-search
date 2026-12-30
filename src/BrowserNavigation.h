#pragma once

// 文件浏览器的导航、选中和试听，以及“点文件夹自动播放第一条”的等待与触发。
// 都直接改 AppState，只在 UI 线程调用。

#include "FileBrowser.h"
#include "FolderAutoplayWait.h"

#include <string>
#include <vector>

struct AppState;
struct FolderShortcut;

// ---- 点文件夹自动播放 ----

// 等待中的试听属于哪个界面，就只在那个界面还开着时触发
bool FolderAutoplayViewMatches(const AppState& state, aura::folder_autoplay::View view);

// 登记一次新的等待；后点的会覆盖先点的
void RequestFolderAutoplay(AppState& state, aura::folder_autoplay::View view, const std::string& path);

// 浏览器里点文件夹时用：等的是刚进入的目录这一次扫描的结果
void RequestBrowserFolderClickAutoplay(AppState& state);

// 等到结果后播放第一条音频，不改列表选中；没有音频就什么也不播
void PlayFirstAudioOfFilteredFolder(AppState& state);
void MaybeAutoplayFirstBrowserAudio(AppState& state,
                                    const std::vector<FileEntry>& entries,
                                    const std::vector<int>& visibleRows);

// ---- 导航 ----

// 进入文件夹，并清空选中和排序缓存
void NavigateBrowserToFolder(AppState& state, const std::string& folderPath, BrowserScope scope);

// 让路径输入框跟上当前目录
void SyncBrowserPathBuffer(AppState& state);

// 目录返回自身，文件返回所在文件夹；路径异常时返回空串
std::string ResolveBrowserEntryFolderPath(const FileEntry& entry);

// 加到快捷路径；已存在时返回 false
bool AddBrowserFolderToQuickPaths(AppState& state, const std::string& folderPath);

// 打开快捷路径：按它自己的设置切到文件浏览器，或在数据库里按文件夹筛选
void OpenFolderShortcut(AppState& state, const FolderShortcut& shortcut);

// 切到文件浏览器，定位到这个文件并开始播放
void OpenFileInFileBrowser(AppState& state, const std::string& filePath);

// 打开扫描对话框并填好这个文件夹
void QueueBrowserFolderScan(AppState& state, const std::string& folderPath);
void QueueBrowserFolderLibraryAdd(AppState& state, const std::string& folderPath);

// ---- 选中和试听 ----

// 加载一个浏览器里的文件并安排波形；目录会被忽略
void BeginBrowserPathAudition(AppState& state, const FileEntry& entry, bool playWhenReady);

// 选中的音频路径，每行一个
std::string BuildBrowserSelectedAudioPaths(AppState& state);

// 上下键移动选中（direction 为 +1 / -1），会跳过目录
void MoveBrowserAudioListSelectionByArrow(AppState& state,
                                          const std::vector<FileEntry>& entries,
                                          const std::vector<int>& filteredRows,
                                          int direction);
