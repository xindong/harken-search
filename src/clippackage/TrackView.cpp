#include "TrackView.h"

#include "ClipPackageFormat.h"
#include "Timeline.h"

#include "AppState.h"
#include "HarkenSearchMetrics.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "Theme.h"
#include "ThemeModuleColors.h"
#include "TransientScrollbarHost.h"
#include "UIRenderer.h"
#include "Utils.h"
#include "WindowsMain.h"
#include "platform/system.h"
#include "ui/TransportContrast.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace harken::clippackage {
namespace {

namespace metrics = aura::ui::metrics;

constexpr float kMinRowHeight = 24.0f;
// Lanes grow to use a tall window, up to this multiple of the list row height.
constexpr float kMaxRowHeightScale = 3.0f;
constexpr float kLaneInset = 2.0f;
constexpr float kMinTrackColumnWidth = 96.0f;
constexpr float kMaxTrackColumnShare = 0.35f;
constexpr float kRulerLabelGap = 28.0f;
constexpr int kMaxRulerTicks = 8;

struct PackageKey {
    std::string path;
    uint64_t size = 0;
    int64_t modified = 0;
    bool operator==(const PackageKey& rhs) const {
        return path == rhs.path && size == rhs.size && modified == rhs.modified;
    }
};

// A timeline together with its event waveforms in the form the shared mini
// waveform renderer draws, converted once when the read completes.
struct Arrangement {
    Timeline timeline;
    // Indexed like timeline.tracks[track].events[event].
    std::vector<std::vector<WaveformData>> waveforms;
};

// Same field mapping the list uses when it publishes an extracted mini waveform.
WaveformData ToDisplayWaveform(WaveformExtractResult&& extracted) {
    WaveformData waveform;
    if (!extracted.ok || extracted.peaks.empty())
        return waveform;
    waveform.peaks = std::move(extracted.peaks);
    waveform.minPeaks = std::move(extracted.minPeaks);
    waveform.rms = std::move(extracted.rms);
    waveform.samplesPerPeak = extracted.samplesPerPeak;
    waveform.numChannels = std::max(1, extracted.channels);
    waveform.isStereo = waveform.numChannels >= 2;
    waveform.isReady = true;
    return waveform;
}

Arrangement ToArrangement(Timeline&& timeline) {
    Arrangement arrangement;
    arrangement.waveforms.reserve(timeline.tracks.size());
    for (auto& track : timeline.tracks) {
        auto& waveforms = arrangement.waveforms.emplace_back();
        waveforms.reserve(track.events.size());
        for (auto& event : track.events)
            waveforms.push_back(ToDisplayWaveform(std::move(event.waveform)));
    }
    arrangement.timeline = std::move(timeline);
    return arrangement;
}

// Reads one arrangement at a time off the UI thread and keeps only the result
// for the most recent package. Changing the package never blocks the UI: the
// running read is asked to stop and its result is dropped when it returns.
class ArrangementLoader {
  public:
    ~ArrangementLoader() {
        if (cancel_)
            cancel_->store(true);
    }

    void Poll(const PackageKey& key) {
        if (!(wanted_ == key)) {
            wanted_ = key;
            arrangement_.reset();
            failed_ = false;
            if (cancel_)
                cancel_->store(true);
        }
        if (worker_.valid()) {
            if (worker_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return;
            const bool current = !cancel_->load() && workerKey_ == wanted_;
            try {
                Timeline timeline = worker_.get();
                if (current)
                    arrangement_ = ToArrangement(std::move(timeline));
            } catch (...) {
                if (current)
                    failed_ = true;
            }
            cancel_.reset();
        }
        if (wanted_.path.empty() || arrangement_ || failed_)
            return;
        workerKey_ = wanted_;
        cancel_ = std::make_shared<std::atomic<bool>>(false);
        worker_ = std::async(std::launch::async, [path = wanted_.path, cancel = cancel_] {
            const auto cancelled = [cancel] { return cancel->load(); };
            return ReadTimeline(Utf8ToPath(path), cancelled);
        });
    }

    const PackageKey& Wanted() const { return wanted_; }
    const Arrangement* Result() const { return arrangement_ ? &*arrangement_ : nullptr; }
    bool Failed() const { return failed_; }

  private:
    PackageKey wanted_;
    PackageKey workerKey_;
    std::optional<Arrangement> arrangement_;
    bool failed_ = false;
    std::shared_ptr<std::atomic<bool>> cancel_;
    std::future<Timeline> worker_;
};

ArrangementLoader& Loader() {
    static ArrangementLoader loader;
    return loader;
}

// The window follows the current selection, like the Info panel.
PackageKey SelectedPackage(const AppState& state) {
    if (state.viewMode == ViewMode::Browser) {
        const auto& entries = state.fileBrowser.activeEntries();
        const int index = state.fileBrowser.getSelectedIndex();
        if (index >= 0 && static_cast<size_t>(index) < entries.size()) {
            const auto& entry = entries[index];
            if (!entry.isDirectory && IsPackagePath(entry.fullPath))
                return {entry.fullPath, entry.fileSize, 0};
        }
        return {};
    }
    const int index = state.selectedResultIndex;
    if (index >= 0 && static_cast<size_t>(index) < state.searchResults.size()) {
        const auto& record = state.searchResults[index];
        if (IsPackagePath(record.filePath))
            return {record.filePath, record.fileSize, record.fileMtime};
    }
    return {};
}

const char* FileNameOf(const std::string& path) {
    const size_t separator = path.find_last_of("/\\");
    return path.c_str() + (separator == std::string::npos ? 0 : separator + 1);
}

struct Palette {
    ImU32 secondaryInk;
    ImU32 divider;
    ImU32 lane;
    ImU32 clip;
    ImU32 clipOutline;
    ImU32 playhead;
    ImVec4 tableHeader;
    ImVec4 borderStrong;
    ImVec4 borderLight;
};

Palette ResolvePalette() {
    const ThemeColorScheme& theme = ThemeColors::current();
    const ThemeModuleColors modules = ResolveThemeModuleColors(theme);
    const ImVec4 surface = TransportContrast::Over(
        ImGui::GetStyleColorVec4(ImGuiCol_ChildBg), ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
    const auto withAlpha = [](ImVec4 color, float alpha) {
        color.w = alpha;
        return color;
    };
    Palette palette;
    palette.secondaryInk =
        ImGui::GetColorU32(TransportContrast::ForSurface(theme.resultsSecondaryText, surface, 4.7));
    const ImVec4 edge = ThemeColors::infoPanelDockEdge(theme);
    palette.borderStrong = withAlpha(edge, 0.45f);
    palette.borderLight = withAlpha(edge, 0.18f);
    palette.divider = ImGui::GetColorU32(withAlpha(edge, 0.32f));
    palette.tableHeader = ImLerp(surface, theme.toolbarBG, 0.14f);
    // Lanes read as strips of the waveform surface; events sit on them in the
    // waveform's secondary tone so the mini waveform colour stays on top.
    palette.lane = ImGui::GetColorU32(withAlpha(modules.waveform.background, 0.55f));
    palette.clip = ImGui::GetColorU32(withAlpha(modules.waveform.secondary, 0.26f));
    palette.clipOutline = ImGui::GetColorU32(withAlpha(modules.waveform.border, 0.70f));
    // Matches the playhead the shared mini waveform renderer draws.
    palette.playhead = ImGui::GetColorU32(withAlpha(modules.waveform.playhead, 0.86f));
    return palette;
}

// Secondary text; `centered` places it in the middle of the remaining body.
void DrawNotice(const char* text, const Palette& palette, bool centered = false) {
    float wrapPos = 0.0f;
    if (centered) {
        const ImVec2 available = ImGui::GetContentRegionAvail();
        const float wrapWidth = std::max(1.0f, available.x - 2.0f * metrics::kGap12);
        const ImVec2 size = ImGui::CalcTextSize(text, nullptr, false, wrapWidth);
        const ImVec2 cursor = ImGui::GetCursorPos();
        ImGui::SetCursorPos(ImVec2(cursor.x + std::max(0.0f, (available.x - size.x) * 0.5f),
                                   cursor.y + std::max(0.0f, (available.y - size.y) * 0.5f)));
        wrapPos = ImGui::GetCursorPosX() + wrapWidth;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, palette.secondaryInk);
    ImGui::PushTextWrapPos(wrapPos);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

// Package name on the left, track count and length on the right.
void DrawHeading(const PackageKey& package, const Timeline* timeline, const Palette& palette) {
    // The count uses the UI font (it is localized text); the length uses the
    // monospace timecode font like the duration column of the lists.
    std::string count, length;
    float countWidth = 0.0f, lengthWidth = 0.0f;
    if (timeline) {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), L(ClipTracks_TrackCountFmt),
                      static_cast<int>(timeline->tracks.size()));
        count = buffer;
        length = FormatTime(static_cast<float>(timeline->duration), true);
        countWidth = ImGui::CalcTextSize(count.c_str()).x;
        ImGui::PushFont(GetUIFontMono());
        lengthWidth = ImGui::CalcTextSize(length.c_str()).x;
        ImGui::PopFont();
    }
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float lineHeight = ImGui::GetTextLineHeight();
    const float summaryWidth = timeline ? countWidth + metrics::kGap12 + lengthWidth : 0.0f;
    const float nameMaxX = origin.x + std::max(1.0f, width - (timeline ? summaryWidth + metrics::kGap12 : 0.0f));
    ImGui::Dummy(ImVec2(width, lineHeight));
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const char* name = FileNameOf(package.path);
    const ImVec2 nameSize = ImGui::CalcTextSize(name);
    ImGui::RenderTextEllipsis(draw, origin, ImVec2(nameMaxX, origin.y + lineHeight), nameMaxX, name, nullptr,
                              &nameSize);
    if (timeline && summaryWidth < width) {
        const float summaryX = origin.x + width - summaryWidth;
        draw->AddText(ImVec2(summaryX, origin.y), palette.secondaryInk, count.c_str());
        ImGui::PushFont(GetUIFontMono());
        draw->AddText(ImVec2(summaryX + countWidth + metrics::kGap12, origin.y), palette.secondaryInk,
                      length.c_str());
        ImGui::PopFont();
    }
    if (hovered)
        aura::ui::Tooltip(package.path.c_str());
}

// Time ruler above the lanes, labelled like the main waveform's time axis.
void DrawRuler(double length, const Palette& palette) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float height = ImGui::GetTextLineHeight();
    ImGui::Dummy(ImVec2(width, height));
    const float labelWidth = ImGui::CalcTextSize(FormatTime(static_cast<float>(length), true).c_str()).x;
    const int ticks = std::clamp(static_cast<int>(width / (labelWidth + kRulerLabelGap)), 1, kMaxRulerTicks);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(origin, ImVec2(origin.x + width, origin.y + height), true);
    for (int tick = 0; tick < ticks; ++tick) {
        const float x = std::floor(origin.x + width * static_cast<float>(tick) / static_cast<float>(ticks));
        const double seconds = length * static_cast<double>(tick) / static_cast<double>(ticks);
        draw->AddLine(ImVec2(x + 0.5f, origin.y), ImVec2(x + 0.5f, origin.y + height), palette.divider);
        draw->AddText(ImVec2(x + metrics::kGap4, origin.y), palette.secondaryInk,
                      FormatTime(static_cast<float>(seconds), true).c_str());
    }
    draw->PopClipRect();
}

void DrawTrackName(const std::string& name, float rowHeight) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float lineHeight = ImGui::GetTextLineHeight();
    ImGui::Dummy(ImVec2(width, rowHeight));
    const ImVec2 textSize = ImGui::CalcTextSize(name.c_str());
    const float y = origin.y + std::max(0.0f, (rowHeight - lineHeight) * 0.5f);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(origin.x, y),
                              ImVec2(origin.x + width, y + lineHeight), origin.x + width, name.c_str(), nullptr,
                              &textSize);
    if (textSize.x > width && ImGui::IsItemHovered())
        aura::ui::Tooltip(name.c_str());
}

std::string EventTooltip(const Event& event, bool hasWaveform) {
    std::string text = event.name;
    if (!text.empty())
        text += "\n";
    text += FormatTime(static_cast<float>(event.start), true) + " \xE2\x80\x93 " +
            FormatTime(static_cast<float>(event.start + event.duration), true);
    if (!hasWaveform) {
        text += "\n";
        text += L(ClipTracks_NoWaveform);
    }
    return text;
}

// Give each requested file a private directory so simultaneous drags can keep
// their original basenames. Playback and the drag FIFO retain the returned handle.
struct TemporaryWave {
    std::filesystem::path directory, file;
    std::string path;
    ~TemporaryWave() {
        std::error_code ec;
        if (!file.empty()) std::filesystem::remove(file, ec);
        if (!directory.empty()) std::filesystem::remove(directory, ec);
    }
};

std::shared_ptr<TemporaryWave> NewWaveDirectory() {
    const auto root = Platform::GetTempDragDirectory();
    if (root.empty()) return {};
    static std::atomic<uint64_t> serial{0};
    const auto id = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                    "-" + std::to_string(serial++);
    auto wave = std::make_shared<TemporaryWave>();
    auto dir = Utf8ToPath(root) / ("ClipTrack-" + id);
    std::error_code ec;
    if (!std::filesystem::create_directory(dir, ec)) return {};
    wave->directory = std::move(dir);
    return wave;
}

AuditionFile WaveHandle(const std::shared_ptr<TemporaryWave>& wave) {
    wave->path = PathToUtf8(wave->file);
    return AuditionFile(wave, &wave->path);
}

void DragEvent(const std::string& package, const Event& event) {
    try {
        auto wave = NewWaveDirectory();
        if (!wave) return;
        wave->file = ExtractOriginalWave(Utf8ToPath(package), event.sourceResource, wave->directory);
        if (!wave->file.empty()) StartOriginalWaveDrag(WaveHandle(wave));
    } catch (const std::exception&) {
        // The selected package may have been removed during the gesture.
    }
}

// One track: its events placed on the package timeline. `playSeconds` is
// negative while this package is not the loaded file.
void DrawLane(const std::string& package, const Track& track, const std::vector<WaveformData>& waveforms, double length, float rowHeight,
              double playSeconds, const Palette& palette) {
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const ImVec2 laneMin(origin.x, origin.y + kLaneInset);
    const ImVec2 laneMax(origin.x + width, origin.y + rowHeight - kLaneInset);
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(laneMin, laneMax, palette.lane, metrics::kRadiusTight);

    const float mouseX = ImGui::GetMousePos().x;
    int hoveredEvent = -1;
    for (int index = 0; index < static_cast<int>(track.events.size()); ++index) {
        const Event& event = track.events[index];
        const float x0 = std::floor(origin.x + width * static_cast<float>(event.start / length));
        const float x1 = std::min(
            laneMax.x,
            std::max(x0 + 1.0f, origin.x + width * static_cast<float>((event.start + event.duration) / length)));
        if (x1 <= x0)
            continue;
        const ImVec2 clipMin(x0, laneMin.y), clipMax(x1, laneMax.y);
        draw->AddRectFilled(clipMin, clipMax, palette.clip, metrics::kRadiusTight);
        if (waveforms[index].isReady) {
            draw->PushClipRect(clipMin, clipMax, true);
            ImGui::SetCursorScreenPos(clipMin);
            DrawMiniWaveform(waveforms[index], -1.0f, x1 - x0, clipMax.y - clipMin.y);
            draw->PopClipRect();
        }
        draw->AddRect(clipMin, clipMax, palette.clipOutline, metrics::kRadiusTight);
        if (mouseX >= x0 && mouseX < x1)
            hoveredEvent = index;
    }

    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##EventLane", ImVec2(width, rowHeight));
    auto *storage = ImGui::GetStateStorage();
    const auto anchorId = ImGui::GetID("##SourceDragAnchor");
    if (ImGui::IsItemActivated())
        storage->SetInt(anchorId, hoveredEvent);
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const int anchor = storage->GetInt(anchorId, -1);
        if (anchor >= 0 && anchor < static_cast<int>(track.events.size()) && !track.events[anchor].sourceResource.empty()) {
            storage->SetInt(anchorId, -1);
            DragEvent(package, track.events[anchor]);
        }
    }
    if (hoveredEvent >= 0 && ImGui::IsItemHovered()) {
        const Event &event = track.events[hoveredEvent];
        auto tip = EventTooltip(event, waveforms[hoveredEvent].isReady);
        if (!event.sourceResource.empty()) tip += std::string("\n") + L(ClipTracks_DragWave);
        aura::ui::Tooltip(tip.c_str());
    }

    if (playSeconds >= 0.0 && playSeconds <= length) {
        // Span the whole cell so the playhead reads as one line across lanes.
        const ImRect cell = ImGui::TableGetCellBgRect(ImGui::GetCurrentTable(), ImGui::TableGetColumnIndex());
        const float x = origin.x + width * static_cast<float>(playSeconds / length);
        draw->AddLine(ImVec2(x, cell.Min.y), ImVec2(x, cell.Max.y), palette.playhead, 1.5f);
    }
}

void DrawLanes(AppState& state, const PackageKey& package, const Arrangement& arrangement,
               const Palette& palette) {
    const Timeline& timeline = arrangement.timeline;
    const double length = std::max(0.001, timeline.duration);
    const auto& audio = state.audioEngine;
    double playSeconds = -1.0;
    if (audio.isLoaded() && !audio.isLoadFilePending() && audio.getLoadedFilePath() == package.path) {
        playSeconds = static_cast<double>(GetSmoothedPlaybackPosition(state)) *
                      audio.getFileInfo().durationSeconds;
    }

    const auto& info = audio.getFileInfo();
    const std::string currentStem = info.auditionFile && info.filePath == package.path
        ? FileNameOf(*info.auditionFile) : "";

    // Start from the list row height and let the lanes share a taller window.
    const ImVec2 cellPadding(metrics::kGap8, metrics::kGap4);
    const float baseRowHeight = std::max(kMinRowHeight, static_cast<float>(state.settings.rowHeight));
    const float headerHeight = ImGui::GetTextLineHeight() + 2.0f * cellPadding.y;
    const float sharedHeight =
        std::floor((ImGui::GetContentRegionAvail().y - headerHeight) / static_cast<float>(timeline.tracks.size())) -
        2.0f * cellPadding.y - 1.0f;
    const float rowHeight = std::clamp(sharedHeight, baseRowHeight, baseRowHeight * kMaxRowHeightScale);
    const float available = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    float nameWidth = ImGui::CalcTextSize(L(ClipTracks_ColumnTrack)).x;
    for (const Track& track : timeline.tracks)
        nameWidth = std::max(nameWidth, ImGui::CalcTextSize(track.name.c_str()).x);
    const float soloWidth =
        ImGui::CalcTextSize(L(ClipTracks_SoloButton)).x + 2 * ImGui::GetStyle().FramePadding.x;
    nameWidth = std::clamp(nameWidth + soloWidth + 2 * metrics::kGap8, kMinTrackColumnWidth,
                           std::max(kMinTrackColumnWidth, available * kMaxTrackColumnShare));

    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, palette.tableHeader);
    ImGui::PushStyleColor(ImGuiCol_TableBorderStrong, palette.borderStrong);
    ImGui::PushStyleColor(ImGuiCol_TableBorderLight, palette.borderLight);
    ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, cellPadding);
    const ImGuiTableFlags flags = ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_ScrollY |
                                  ImGuiTableFlags_SizingFixedFit;
    if (BeginTransientScrollbarTable("##ClipPackageTracks", 2, flags, ImVec2(0.0f, 0.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn(L(ClipTracks_ColumnTrack), ImGuiTableColumnFlags_WidthFixed, nameWidth);
        ImGui::TableSetupColumn("##Timeline", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        ImGui::TableSetColumnIndex(0);
        ImGui::TableHeader(L(ClipTracks_ColumnTrack));
        ImGui::TableSetColumnIndex(1);
        DrawRuler(length, palette);

        for (int index = 0; index < static_cast<int>(timeline.tracks.size()); ++index) {
            const Track& track = timeline.tracks[index];
            ImGui::PushID(index);
            ImGui::TableNextRow(ImGuiTableRowFlags_None, rowHeight);
            ImGui::TableSetColumnIndex(0);
            const auto rowY = ImGui::GetCursorPosY();
            ImGui::SetCursorPosY(rowY + std::max(0.0f, (rowHeight - ImGui::GetFrameHeight()) * 0.5f));
            const auto stem = std::to_string(index) + ".wav";
            const bool solo = currentStem == stem;
            const bool canSolo = CanSolo(track, timeline.duration);
            ImGui::BeginDisabled(!canSolo);
            // A soloed track keeps its lit button under the pointer as well; the
            // hover tint would otherwise hide the new state right after the click.
            if (solo) {
                const ImVec4 lit = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
                ImGui::PushStyleColor(ImGuiCol_Button, lit);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, lit);
            }
            if (ImGui::Button(L(ClipTracks_SoloButton))) {
                const bool running = audio.isPlaying() && audio.getLoadedFilePath() == package.path;
                const float position = running ? audio.getPlaybackPosition() : 0.0f;
                // Leaving solo reloads the package itself, which plays its mix.
                PrepareAuditionFile prepare;
                if (!solo) {
                    prepare = [source = Utf8ToPath(package.path), track, duration = timeline.duration,
                               stem]() -> AuditionFile {
                        auto wave = NewWaveDirectory();
                        if (!wave) return {};
                        wave->file = wave->directory / stem;
                        if (!RenderSolo(source, track, duration, wave->file)) return {};
                        return WaveHandle(wave);
                    };
                }
                state.audioEngine.stop();
                state.audioEngine.loadFileWithAuditionAsync(package.path, std::move(prepare), !solo || running);
                if (position > 0.0f) state.audioEngine.seekToPosition(position);
            }
            if (solo) ImGui::PopStyleColor(2);
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                aura::ui::Tooltip(canSolo ? L(ClipTracks_Solo) : L(ClipTracks_SoloUnavailable));
            ImGui::SameLine();
            ImGui::SetCursorPosY(rowY);
            DrawTrackName(track.name, rowHeight);
            ImGui::TableSetColumnIndex(1);
            DrawLane(package.path, track, arrangement.waveforms[index], length, rowHeight, playSeconds, palette);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(3);
}

} // namespace

void OpenTrackWindow(AppState& state) {
    constexpr char moduleId[] = "mod-clip-tracks";
    state.panelClipTracks.visible = true;
    // Opens docked like the other function windows; inside a tab group it
    // becomes the selected tab.
    if (const auto* group = state.dockTabGroups.Find(moduleId))
        state.dockTabGroups.Select(group->id, moduleId);
    MarkSettingsDirty(state);
}

void RenderTrackWindowContent(AppState& state) {
    ArrangementLoader& loader = Loader();
    loader.Poll(SelectedPackage(state));
    const PackageKey& package = loader.Wanted();
    const Palette palette = ResolvePalette();

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(metrics::kGap8, metrics::kGap8));
    if (package.path.empty()) {
        DrawNotice(L(ClipTracks_SelectPackage), palette, true);
    } else {
        const Arrangement* arrangement = loader.Result();
        DrawHeading(package, arrangement ? &arrangement->timeline : nullptr, palette);
        if (!arrangement) {
            DrawNotice(loader.Failed() ? L(ClipTracks_Unavailable) : L(ClipTracks_Reading), palette);
        } else {
            if (!arrangement->timeline.hasPreview)
                DrawNotice(L(ClipTracks_NoPreview), palette);
            if (arrangement->timeline.incomplete)
                DrawNotice(L(ClipTracks_Unsupported), palette);
            if (!arrangement->timeline.tracks.empty()) {
                ImGui::PushID(package.path.c_str());
                DrawLanes(state, package, *arrangement, palette);
                ImGui::PopID();
            }
        }
    }
    ImGui::PopStyleVar();
}

} // namespace harken::clippackage
