#pragma once

// 路径与 UTF-8 文本互转，以及诊断日志用的路径缩写。定义在 main.cpp，从那里拆出去的界面文件共用。

#include "BuildConfig.h"

#include <cstddef>
#include <filesystem>
#include <string>

std::filesystem::path Utf8ToPathMain(const std::string& str);
std::string PathToUtf8Main(const std::filesystem::path& p);

#if AURA_BUILD_DIAGNOSTICS
// 只留路径末尾，避免超出单条诊断日志的长度
std::string PathSuffixForDiag(const std::string& path, size_t maxSuffix);
#endif
