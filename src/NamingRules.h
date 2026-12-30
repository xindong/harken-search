#pragma once

// 音效命名规则：校验“[中文描述] 英文原名”，据此预览文件夹改名，以及列表里显示的文件名。

#include <string>

struct AppState;

// 扫描 state.folderRenameRoot 下的文件夹，把改名预览和汇总写回 state；只读磁盘，不改名
void BuildFolderRenamePreview(AppState& state);

// showExtension 为 false 时去掉最后一个扩展名；只有开头一个点的文件名原样返回
std::string GetDisplayFilename(const std::string& filename, bool showExtension);
