#pragma once

// 信息面板编辑元数据的一次会话。只在 UI 线程调用。
// 离开前的询问（RequestInfoMetadataLeave、GuardInfoMetadataContext、RenderInfoMetadataLeavePrompt）
// 声明在 FileInfoPanel.h。

struct AppState;
struct AudioRecord;

// 定义在 main.cpp。置 true 后信息面板下一帧重新读元数据
extern bool g_forceMetaCacheInvalidate;

// 开始编辑：多选时对象是全部选中的文件，否则是 record。已经在编辑或正在切换数据库时不做事
void BeginInfoMetadataEdit(AppState& state, const AudioRecord& record);
