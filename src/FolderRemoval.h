#pragma once

// 从数据库移除一个文件夹（不动磁盘文件）：确认弹窗、后台删除、完成后的刷新。
// 删除在后台线程跑，其余只在 UI 线程调用。每帧取回结果的 PumpFolderSubtreeRemoval 声明在 WindowsMain.h。

#include <cstdint>
#include <string>

struct AppState;
struct FolderSubtreeRemovalResult;

// 登记要移除的文件夹并打开确认弹窗
void RequestRemoveFolderFromDatabase(AppState& state, const std::string& folderPath);

// 确认弹窗，每帧调用
void RenderRemoveFolderDbConfirmPopup(AppState& state);

// 开始后台删除；generation 是登记时的数据库代次，对不上就按“资料库已切换”报失败
void StartFolderSubtreeRemoval(AppState& state, const std::string& path, int64_t generation);

// 应用删除结果：更新任务提示，清掉涉及的波形缓存、选中和筛选，刷新列表和文件夹树
void FinalizeFolderSubtreeDbRemoval(AppState& state,
                                    const std::string& targetPath,
                                    const FolderSubtreeRemovalResult& result);
