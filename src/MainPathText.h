#pragma once

// 路径与 UTF-8 文本互转。定义在 main.cpp，从那里拆出去的界面文件共用。

#include <filesystem>
#include <string>

std::filesystem::path Utf8ToPathMain(const std::string& str);
std::string PathToUtf8Main(const std::filesystem::path& p);
