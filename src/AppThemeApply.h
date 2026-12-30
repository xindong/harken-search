#pragma once

// 主题应用的诊断入口。ApplyTheme、ApplyCustomColors、ApplyThemeForSettings 声明在 UIRenderer.h。

#include "AppState.h"

#include <string>

// 诊断日志里用的主题名，不给用户看
const char* ThemeDiagName(AppTheme theme);

// 追加一行到程序目录的 theme_path_trace.log；内测版不写
void AppendThemeTraceLineMain(const std::string& line);
