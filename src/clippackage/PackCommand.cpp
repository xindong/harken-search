#include "PackCommand.h"

#include "ClipPackageFormat.h"
#include "TrackView.h"

#include "../AppState.h"
#include "../Localization.h"

namespace harken::clippackage {
namespace {

std::size_t SelectedCount(const AppState& state) {
    return state.allSelected ? state.searchResults.size() : state.selectedIndicesSet.size();
}

} // namespace

void DrawPackMenuItem(AppState& state) {
    if (!AppEnabled) return;
    // Selecting sounds leads to arranging them, not straight to a file save:
    // the workbench opens with those sounds as the new draft, and the package
    // is written from its export dialog.
    if (ImGui::MenuItem(L(Tools_PackClipPackage), nullptr, false, SelectedCount(state) > 0))
        OpenRecordsInWorkbench(state, state.getSelectedRecords());
}

} // namespace harken::clippackage
