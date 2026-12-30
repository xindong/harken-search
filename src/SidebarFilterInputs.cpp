// 侧栏筛选的输入控件：带提示的文本框、统一搜索框、UCS 子类筛选。
// 函数体从 main.cpp 原样搬来；入口说明见 SidebarFilterInputs.h。

#include "SidebarFilterInputs.h"

#include "AppState.h"
#include "Database.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "SearchQuery.h"
#include "SidebarMetadataPicker.h"
#include "Theme.h"
#include "ThemeModuleColors.h"
#include "TooltipHoverDelay.h"
#include "TransientScrollbarHost.h"
#include "ui/TransportContrast.h"
#include "ui/UiScale.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// Global hint-aware wrapper over ImGui::InputTextWithHint. Hides the
// placeholder the moment the widget becomes active (click / Tab focus) so it
// doesn't visually compete with the caret / typed text — iOS / Material style.
// Implementation: remember the previous frame's IsItemActive() in per-window
// ImGuiStorage keyed by the widget id. One-frame delay is imperceptible and
// this stays on public API (no imgui_internal).
// Use this for every InputTextWithHint across the app (search + data-entry).
bool HintAwareInputTextWithHint(
    const char* idLabel,
    const char* hint,
    char* buf, size_t bufSize,
    ImGuiInputTextFlags flags,
    ImGuiInputTextCallback cb,
    void* userData)
{
    ImGuiStorage* storage = ImGui::GetStateStorage();
    const ImGuiID stateKey = ImGui::GetID(idLabel);
    const bool wasActive = storage->GetBool(stateKey, false);
    const char* effectiveHint = wasActive ? "" : hint;
    const bool r = ImGui::InputTextWithHint(idLabel, effectiveHint, buf, bufSize, flags, cb, userData);
    storage->SetBool(stateKey, ImGui::IsItemActive());
    return r;
}

// Unified search-style input. This adapter keeps the legacy char-buffer
// contract used by AppState while routing every search/filter field through
// the reusable Harken Search TextInput component and its generated theme/metric tokens.
bool DrawUnifiedSearchInput(
    const char* idLabel,
    const char* hint,
    char* buf, size_t bufSize,
    ImGuiInputTextFlags flags,
    float width,
    bool inheritContextColors)
{
    if (!buf || bufSize == 0) return false;

    size_t length = 0;
    while (length < bufSize && buf[length] != '\0') ++length;
    std::string value(buf, length);

    aura::ui::TextInputOptions options;
    options.placeholder = hint;
    options.inputFlags = flags;
    options.width = width;
    options.inheritContextColors = inheritContextColors;
    const bool changed = aura::ui::TextInput(idLabel, &value, options);
    // EnterReturnsTrue reports submission, not edits. Always synchronize the
    // live text so realtime search can see it before Enter is pressed.
    if (value.size() >= bufSize) value.resize(bufSize - 1);
    std::memcpy(buf, value.data(), value.size());
    buf[value.size()] = '\0';
    return changed;
}

// Keep these three inputs on the sidebar palette in both docked and floating
// layouts. The shared TextInput itself remains unchanged for other pages.
void PushSidebarMetadataInputColors() {
    const auto& t = ThemeColors::current();
    const ThemeModuleColors modules = ResolveThemeModuleColors(t);
    const auto mix = [](const ImVec4& a, const ImVec4& b, float amount) {
        return ImVec4(a.x + (b.x - a.x) * amount,
                      a.y + (b.y - a.y) * amount,
                      a.z + (b.z - a.z) * amount, 1.0f);
    };
    const ImVec4 warmWhite(0.988f, 0.978f, 0.952f, 1.0f);
    const bool light = (modules.filterBrowser.background.x + modules.filterBrowser.background.y + modules.filterBrowser.background.z) > 2.15f;
    const ImVec4 panel = mix(mix(modules.filterBrowser.background, warmWhite, light ? 0.09f : 0.075f), modules.surface.canvas, 0.05f);
    const ImVec4 section = mix(mix(modules.filterBrowser.section, panel, 0.18f), warmWhite,
                               (light ? 0.11f : 0.098f) + 0.05f);
    const ImVec4 frame = mix(section, modules.filterBrowser.button, 0.40f);
    const ImVec4 text = mix(modules.filterBrowser.text, modules.filterBrowser.selection, 0.03f);
    const ImVec4 hint = TransportContrast::ForSurface(mix(text, frame, 0.38f), frame, 4.5);
    ImVec4 border = mix(mix(modules.filterBrowser.outline, panel, light ? 0.18f : 0.14f),
                        modules.filterBrowser.selection, light ? 0.12f : 0.22f);
    border.w = light ? 0.82f : 0.62f;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, frame);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, mix(frame, modules.filterBrowser.selection, 0.16f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, mix(frame, modules.controls.searchAction, 0.24f));
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::PushStyleColor(ImGuiCol_Text, text);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, hint);
}

// One merged UCS subcategory facet list. Rows group by normalized value, but keep the
// original spelling and whether a value came from the vendor or the user column.
struct SidebarUcsSubcategoryUiState {
    uint64_t databaseRevision = UINT64_MAX;
    std::string databasePath;
    std::vector<Database::UcsSubcategoryFacet> facets;
    bool loaded = false;
    bool loadFailed = false;
    bool popupWasOpen = false;
    uint64_t pendingToken = 0;
    int highlightedIndex = -1;
};

// Facet loading runs on one background worker with its own read-only connection, so the first
// sidebar frame never waits for the aggregation query. Results are handed back under a mutex and
// only accepted by the picker that requested them.
namespace {
struct UcsFacetAsyncResult {
    uint64_t revision = 0;
    bool ok = false;
    std::vector<Database::UcsSubcategoryFacet> facets;
};

struct UcsFacetAsyncState {
    std::mutex mutex;
    bool running = false;
    uint64_t nextToken = 1;
    std::unordered_map<uint64_t, UcsFacetAsyncResult> results;
};

UcsFacetAsyncState& UcsFacetAsync() {
    // Intentionally leaked: a detached worker may still be finishing while the app shuts down.
    static UcsFacetAsyncState* state = new UcsFacetAsyncState();
    return *state;
}

uint64_t StartUcsFacetLoad(const std::string& dbPath, uint64_t revision) {
    if (dbPath.empty()) return 0;
    auto& async = UcsFacetAsync();
    std::lock_guard<std::mutex> lock(async.mutex);
    if (async.running) return 0;
    const uint64_t token = async.nextToken++;
    async.running = true;
    std::thread([dbPath, revision, token]() {
        std::vector<Database::UcsSubcategoryFacet> facets;
        std::string error;
        const bool ok = Database::loadUcsSubcategoryFacetSummaryFromFile(dbPath, 2000, &facets, &error);
        auto& async = UcsFacetAsync();
        std::lock_guard<std::mutex> lock(async.mutex);
        async.results[token] = {revision, ok, std::move(facets)};
        for (auto it = async.results.begin(); it != async.results.end();) {
            if (it->first + 8 < token) it = async.results.erase(it);
            else ++it;
        }
        async.running = false;
    }).detach();
    return token;
}

// 0 = still loading (or not this token), 1 = loaded, -1 = failed.
int PollUcsFacetLoad(uint64_t token, std::vector<Database::UcsSubcategoryFacet>* facets,
                     uint64_t* revision) {
    if (token == 0) return 0;
    auto& async = UcsFacetAsync();
    std::lock_guard<std::mutex> lock(async.mutex);
    auto it = async.results.find(token);
    if (it == async.results.end()) return 0;
    const bool ok = it->second.ok;
    if (facets) *facets = std::move(it->second.facets);
    if (revision) *revision = it->second.revision;
    async.results.erase(it);
    return ok ? 1 : -1;
}
} // namespace

static std::vector<std::string> UcsSubcategorySourceLabels(const Database::UcsSubcategoryFacet& facet) {
    std::vector<std::string> labels;
    for (const auto& source : facet.sources) {
        labels.push_back(source == "vendor" ? L(UcsSubcategory_VendorSource)
                                            : L(UcsSubcategory_UserSource));
    }
    return labels;
}

static std::string UcsSubcategoryValueDetail(const Database::UcsSubcategoryFacet& facet) {
    std::string detail;
    std::unordered_set<std::string> seen;
    for (const auto& value : facet.values) {
        const std::string key = value.source + "\n" + value.rawValue;
        if (!seen.insert(key).second) continue;
        if (!detail.empty()) detail += " · ";
        detail += std::string(value.source == "vendor" ? L(UcsSubcategory_VendorSource)
                                                       : L(UcsSubcategory_UserSource));
        detail += ": ";
        detail += harken::sidebar::PickerDisplayName(value.rawValue, L(Filter_DamagedMetadataName));
    }
    return detail;
}

void DrawUcsSubcategoryFilter(AppState& state, const std::string& metadataScope, const std::function<void()>& applyMetaFilters) {
    static std::unordered_map<std::string, SidebarUcsSubcategoryUiState> ucsPickers;
    auto& ui = ucsPickers[metadataScope];
    const uint64_t revision = state.database.dataRevision();
    const std::string& dbPath = state.currentDbPathUtf8;
    const auto startupRepair = state.database.ucsIndexStartupState();
    const bool indexReady = startupRepair == Database::UcsIndexStartupState::Ready;
    if (ui.databasePath != dbPath) {
        const int highlightedIndex = ui.highlightedIndex;
        ui = SidebarUcsSubcategoryUiState{};
        ui.databasePath = dbPath;
        ui.highlightedIndex = highlightedIndex;
    }

    if (indexReady && ui.pendingToken != 0) {
        std::vector<Database::UcsSubcategoryFacet> loadedFacets;
        uint64_t loadedRevision = 0;
        const int loadState = PollUcsFacetLoad(ui.pendingToken, &loadedFacets, &loadedRevision);
        if (loadState != 0) {
            ui.pendingToken = 0;
            ui.databaseRevision = loadedRevision;
            ui.loaded = true;
            ui.loadFailed = loadState < 0;
            if (loadState > 0) ui.facets = std::move(loadedFacets);
        }
    }
    if (indexReady && !ui.loaded && ui.pendingToken == 0) {
        ui.pendingToken = StartUcsFacetLoad(dbPath, revision);
    }

    std::string visible = state.subcategoryFilterNormalized;
    if (visible.empty() && state.subcategoryEmptyFilterActive) visible = L(UcsSubcategory_Unassigned);
    if (visible.empty()) visible = state.subcategoryPrefixFilterBuffer;
    const float arrowWidth = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x;
    const float fieldWidth = std::max(80.0f, ImGui::GetContentRegionAvail().x - arrowWidth);
    PushSidebarMetadataInputColors();
    aura::ui::TextInputOptions inputOptions;
    inputOptions.placeholder = L(UcsSubcategory_InputHint);
    inputOptions.width = fieldWidth;
    inputOptions.inheritContextColors = true;
    ImGui::BeginDisabled(!indexReady);
    const bool changed = aura::ui::TextInput("##UcsSubcategoryPrefix", &visible, inputOptions);
    ImGui::EndDisabled();
    ImGui::PopStyleColor(6);
    if (changed) {
        state.subcategoryPrefixFilterBuffer = visible;
        state.subcategoryFilterNormalized.clear();
        state.subcategoryEmptyFilterActive = false;
        applyMetaFilters();
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##PickUcsSubcategory", ImGuiDir_Down)) {
        ImGui::OpenPopup("##UcsSubcategoryPopup");
    }

    const bool ucsPopupOpen = ImGui::IsPopupOpen("##UcsSubcategoryPopup");
    const bool ucsPopupOpened = ucsPopupOpen && !ui.popupWasOpen;
    ui.popupWasOpen = ucsPopupOpen;
    if (indexReady && ucsPopupOpened && ui.loaded && ui.pendingToken == 0) {
        // A scan commits through its own connection, so refresh once on every open instead of
        // relying only on the primary connection's revision.
        ui.pendingToken = StartUcsFacetLoad(dbPath, revision);
    }
    if (indexReady && ucsPopupOpen && ui.loaded && ui.pendingToken == 0 &&
        (ui.loadFailed || ui.databaseRevision != revision)) {
        ui.pendingToken = StartUcsFacetLoad(dbPath, revision);
    }

    ImGui::SetNextWindowSizeConstraints(ImVec2(320.0f, 180.0f), ImVec2(640.0f, 560.0f));
    if (!BeginTransientScrollbarPopup("##UcsSubcategoryPopup")) return;
    if (!indexReady) {
        ImGui::TextDisabled("%s", startupRepair == Database::UcsIndexStartupState::Pending
            ? L(Msg_Loading) : L(RenStatus_UnknownError));
        ImGui::EndPopup();
        return;
    }
    if (ImGui::Selectable(L(Filter_All), false)) {
        state.subcategoryPrefixFilterBuffer.clear();
        state.subcategoryFilterNormalized.clear();
        state.subcategoryEmptyFilterActive = false;
        applyMetaFilters();
        ImGui::CloseCurrentPopup();
    }
    if (!ui.loaded || ui.pendingToken != 0) {
        ImGui::TextDisabled("%s", L(Msg_Loading));
        }
    BeginTransientScrollbarChild("##UcsSubcategoryFacetList", ImVec2(0.0f, 320.0f), true);
    const std::string query = NormalizeSuggestText(state.subcategoryPrefixFilterBuffer);
    bool hasUnassigned = false;
    for (int i = 0; i < static_cast<int>(ui.facets.size()); ++i) {
        auto& facet = ui.facets[i];
        if (facet.unassigned) {
            hasUnassigned = true;
            continue;
        }
        if (!query.empty() && NormalizeSuggestText(facet.normalizedValue).find(query) == std::string::npos) {
            bool rawMatches = false;
            for (const auto& value : facet.values)
                rawMatches = rawMatches || NormalizeSuggestText(value.rawValue).find(query) != std::string::npos;
            if (!rawMatches) continue;
        }
        const auto sourceLabels = UcsSubcategorySourceLabels(facet);
        std::string line = facet.normalizedValue + "  (" + std::to_string(facet.fileCount) + ")";
        if (!sourceLabels.empty()) {
            line += "  ";
            for (size_t labelIndex = 0; labelIndex < sourceLabels.size(); ++labelIndex) {
                if (labelIndex > 0) line += "/";
                line += "[" + sourceLabels[labelIndex] + "]";
            }
        }
        ImGui::PushID(i);
        const bool selected = state.subcategoryFilterNormalized == facet.normalizedValue &&
                              !state.subcategoryEmptyFilterActive;
        const bool picked = ImGui::Selectable(line.c_str(), selected, 0, ImVec2(0.0f, 0.0f));
        if (ImGui::IsItemHovered()) {
            if (facet.values.empty()) {
                facet.values = state.database.getUcsSubcategoryFacetValues(facet.normalizedValue);
            }
            const std::string detail = UcsSubcategoryValueDetail(facet);
            if (!detail.empty()) HarkenSearch::SetTooltip("%s", detail.c_str());
        }
        if (picked) {
            state.subcategoryPrefixFilterBuffer.clear();
            state.subcategoryFilterNormalized = facet.normalizedValue;
            state.subcategoryEmptyFilterActive = false;
            applyMetaFilters();
        }
        ImGui::PopID();
    }
    if (hasUnassigned) {
        const bool unassignedSelected = state.subcategoryEmptyFilterActive;
        if (ImGui::Selectable(std::string(L(UcsSubcategory_Unassigned)).c_str(), unassignedSelected)) {
            state.subcategoryPrefixFilterBuffer.clear();
            state.subcategoryFilterNormalized.clear();
            state.subcategoryEmptyFilterActive = true;
            applyMetaFilters();
            ImGui::CloseCurrentPopup();
        }
    }
    ImGui::EndChild();
    ImGui::EndPopup();
}
