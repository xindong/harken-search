#pragma once

// 后台任务进度的显示：扫描弹窗的公共部件、相似分析的进度和结果、右下角进度浮层。
// 全部只在 UI 线程、主界面一帧之内调用，不保存传入的 AppState。
// DrawSimilarityIndexPanel / DrawSimilarityIndexProgress 也在这里实现，声明仍在 UIRenderer.h。

#include "BatchFeatureResultState.h"
#include "LibraryTaskProgress.h"
#include "ScanDialogPresentation.h"

#include <string>
#include <vector>

struct AppState;

std::string FormatSimilarityCheckingProgress(const HarkenSearch::BatchFeatureResultSnapshot& progress);

// 扫描弹窗的公共部件
std::string ScanDialogLeafName(const std::string& path);
bool DrawScanDialogHeader(const char* title, bool closable);
void DrawScanWaitingBar(float requestedWidth = -1.0f, float height = 8.0f);
void DrawScanDialogSource(const std::vector<std::string>& folders);
void DrawScanDialogMetrics(const HarkenSearch::ScanDialogMetricsSnapshot& metrics, bool showSpeed);
void ResetScanDialogResult(AppState& state);
void ScanDialogNextAction(float width);
void PlaceDialogInMainViewport(const char* name, float width, float maxHeight);

// 相似分析的进度弹窗和结果弹窗
void DrawScanSimilarityDialogs(AppState& state);

// 右下角进度浮层
enum class LibraryTaskKind { Removal, Scan, Similarity, Waveform, Cover, Backfill, Update, Export, Wwise, Metadata };

struct LibraryTaskRow {
    LibraryTaskKind kind;
    HarkenSearch::LibraryTaskPhase phase;
    const char* title;
    std::string detail;
    float fraction = -1.0f;
};

std::vector<LibraryTaskRow> BuildLibraryTaskRows(
    AppState& state, const HarkenSearch::ScanDialogView& scan, bool scanIsCleanup, bool scanVisible);
void DrawLibraryTaskToasts(AppState& state, const std::vector<LibraryTaskRow>& rows);
