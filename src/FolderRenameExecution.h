#pragma once

struct AppState;

// 执行 state.folderRenamePreview 里状态为 OK 的项：磁盘和数据库一起改，中途失败就全部退回。
// 结果写进 state.folderRenameLog，随后刷新文件夹树和搜索结果。只在 UI 线程调用
void ExecuteFolderRename(AppState& state);
