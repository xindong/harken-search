#pragma once

// Isolation-only text observation for the scan failure dialog.
//
// The ordinary build keeps the no-op path, so dialog copy is never retained or
// exposed outside the isolation build. The isolation QA reads these entries
// from the scan_dialog_ui state instead of judging a screenshot.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace HarkenSearch {

struct ScanDialogQaText {
    std::string id;
    std::string text;
};

#if ARIS_PREVIEW_ISOLATION
inline std::vector<ScanDialogQaText> g_scanDialogQaTexts;
inline std::uint64_t g_scanDialogQaFrame = 0;

// Called once per frame the failure dialog is drawn, so the isolation QA reads the
// text of the frame it is looking at.
inline void BeginScanDialogQaTexts(std::uint64_t frame) {
    g_scanDialogQaTexts.clear();
    g_scanDialogQaFrame = frame;
}

inline void ObserveScanDialogQaText(std::string id, std::string text) {
    g_scanDialogQaTexts.push_back({std::move(id), std::move(text)});
}
#else
inline void BeginScanDialogQaTexts(std::uint64_t) {}
inline void ObserveScanDialogQaText(std::string, std::string) {}
#endif

}  // namespace HarkenSearch
