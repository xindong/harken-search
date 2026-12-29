#pragma once

// 封面和元数据的批处理：批量粘贴/删除封面、把元数据写回原文件（写前确认）、重建整库封面。
// 界面发起后，每帧调用一次对应的 Pump… 推进；全部只在 UI 线程调用。StartCoverRebuild 声明在 WindowsMain.h。

#include <string>
#include <vector>

struct AppState;

// 给 targets 批量贴上剪贴板里的封面，或去掉封面；上一批没做完时会被这一批取代
void StartCoverBatchPaste(AppState& state, const std::vector<std::string>& targets);
void StartCoverBatchDelete(AppState& state, const std::vector<std::string>& targets);
void PumpCoverBatchOperation(AppState& state);

// 会改动原音频文件的操作先记在 state.pendingOriginalAudioWrite… 里：
// Request 弹确认框（设置里关掉确认时直接写），Apply 执行写入，Clear 放弃
void RequestOriginalAudioWriteConfirm(AppState& state);
void ApplyPendingOriginalAudioWrite(AppState& state);
void ClearPendingOriginalAudioWrite(AppState& state);
void PumpEmbedMetadataBatch(AppState& state);

void PumpCoverRebuild(AppState& state);

#ifdef __APPLE__
// 仍定义在 main.cpp：正在清理缺失记录时不能重建封面
bool IsMissingRecordsCleanupActive(const AppState& state);
#endif
