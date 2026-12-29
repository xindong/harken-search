#pragma once

// 路径与 UTF-8 文本互转、路径比较，以及诊断日志用的路径缩写。
// 定义在 main.cpp，从那里拆出去的文件共用。

#include "BuildConfig.h"

#include <cstddef>
#include <filesystem>
#include <string>

std::filesystem::path Utf8ToPathMain(const std::string& str);
std::string PathToUtf8Main(const std::filesystem::path& p);

// 路径最后一段（文件名或文件夹名）
std::string BaseNameFromUtf8Path(const std::string& pathUtf8);

// 去掉长路径前缀并统一斜杠；Windows 上还会转小写。只用来比较，不要拿去打开文件
std::string NormalizePathForWaveformCompare(std::string path);

// filePath 是否在 folderPath 之下，比较前按上面的方式规范化
bool IsFileUnderFolderForCacheClear(const std::string& filePath,
                                           const std::string& folderPath);

#if AURA_BUILD_DIAGNOSTICS
// 只留路径末尾，避免超出单条诊断日志的长度
std::string PathSuffixForDiag(const std::string& path, size_t maxSuffix);
#endif
