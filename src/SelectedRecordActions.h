#pragma once

// 对选中记录的操作：重新读取文件信息、只从库里移除、连同磁盘文件一起删除。改文件名的 RenameFileOnDisk 声明在 UIRenderer.h。
// 都会刷新搜索结果和文件夹树，只在 UI 线程调用。

#include <cstdint>
#include <string>
#include <vector>

struct AppState;
struct AudioRecord;

// 重新读取文件的时长、格式和元数据并写回数据库；单个文件出错不影响其余文件
void RescanSelectedFiles(AppState& state, const std::vector<AudioRecord>& records);

// 只删数据库记录，不动磁盘文件
void RemoveRecordsFromDatabase(AppState& state, const std::vector<int64_t>& ids);

// 删除磁盘文件和对应记录；删不掉的文件会在提示里报数量。ids 和 paths 一一对应
void DeleteFilesFromSystem(AppState& state, const std::vector<int64_t>& ids, const std::vector<std::string>& paths);
