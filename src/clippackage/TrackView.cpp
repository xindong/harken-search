#include "TrackView.h"

#include "ClipPackageFormat.h"
#include "Draft.h"
#include "PackageWriter.h"
#include "ReaperEditRunner.h"
#include "ReaperProject.h"
#include "Timeline.h"

#include "AppState.h"
#include "DAWPanel.h"
#include "DawBridgeInstaller.h"
#include "HarkenSearchMetrics.h"
#include "HarkenSearchWidgets.h"
#include "Localization.h"
#include "Theme.h"
#include "ThemeModuleColors.h"
#include "TransientScrollbarHost.h"
#include "UIRenderer.h"
#include "Utils.h"
#include "WaveformExtractor.h"
#include "NativeFloatReader.h"
#include "WindowsMain.h"
#include "platform/filesystem.h"
#include "platform/system.h"
#include "ui/TransportContrast.h"
#include "ui/ActionButtonStyle.h"
#include "lucide/IconsLucide.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iterator>
#include <limits>
#include <locale>
#include <memory>
#include <optional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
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
    std::optional<reaper_project::Preview> project;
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

Timeline ReadReaperTimeline(const reaper_project::Preview& preview, const std::atomic<bool>& cancelled) {
    Timeline timeline;
    timeline.duration = preview.Duration();
    timeline.hasPreview = true;
    for (const auto& source : preview.tracks) {
        if (cancelled.load()) throw std::runtime_error("Preview cancelled");
        Track track;
        track.name = source.name;
        track.auditionSource = PathToUtf8(source.stem);
        WaveformExtractResult stem;
        WaveformExtractor::ExtractMini(track.auditionSource, 2048, stem, false, &cancelled);
        const auto count = stem.peaks.size();
        for (const auto& item : source.items) {
            if (item.duration <= 0.0) continue;
            Event event;
            event.name = track.name;
            event.start = item.start;
            event.duration = item.duration;
            if (stem.ok && count > 0) {
                const auto first = std::min(count - 1, static_cast<size_t>(item.start / timeline.duration * count));
                const auto last = std::clamp(
                    static_cast<size_t>(std::ceil((item.start + item.duration) / timeline.duration * count)),
                    first + 1, count);
                auto& waveform = event.waveform;
                waveform.peaks.assign(stem.peaks.begin() + first, stem.peaks.begin() + last);
                if (stem.minPeaks.size() == count)
                    waveform.minPeaks.assign(stem.minPeaks.begin() + first, stem.minPeaks.begin() + last);
                waveform.channels = 1;
                waveform.sampleRate = stem.sampleRate;
                waveform.samplesPerPeak = stem.samplesPerPeak;
                waveform.ok = true;
            }
            track.events.push_back(std::move(event));
        }
        timeline.tracks.push_back(std::move(track));
    }
    return timeline;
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
                Arrangement arrangement = worker_.get();
                if (current)
                    arrangement_ = std::move(arrangement);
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
            if (reaper_project::IsProjectPath(path)) {
                auto preview = reaper_project::ReadPreview(Utf8ToPath(path));
                auto result = ToArrangement(ReadReaperTimeline(preview, *cancel));
                result.project = std::move(preview);
                return result;
            }
            const auto cancelled = [cancel] { return cancel->load(); };
            return ToArrangement(ReadTimeline(Utf8ToPath(path), cancelled));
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
    std::future<Arrangement> worker_;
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
    ImGui::PushFont(GetUIFontMono());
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
    ImGui::PopFont();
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
    std::vector<std::filesystem::path> media;
    ~TemporaryWave() {
        std::error_code ec;
        if (!file.empty()) Platform::FileSystem::RemovePath(file, ec);
        for (const auto& source : media) Platform::FileSystem::RemovePath(source, ec);
        if (!directory.empty()) Platform::FileSystem::RemovePath(directory, ec);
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
    if (!Platform::FileSystem::CreateSingleDirectory(dir, ec)) return {};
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
            const bool nativeProject = reaper_project::IsProjectPath(package.path);
            const std::string stem = nativeProject ? FileNameOf(track.auditionSource) : std::to_string(index) + ".wav";
            const bool solo = currentStem == stem;
            const bool canSolo = nativeProject ? !track.auditionSource.empty() : CanSolo(track, timeline.duration);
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
                const float position = (nativeProject && audio.getLoadedFilePath() == package.path) || running
                    ? audio.getPlaybackPosition() : 0.0f;
                // Leaving solo reloads the package itself, which plays its mix.
                PrepareAuditionFile prepare;
                if (!solo && nativeProject) {
                    prepare = [source = Utf8ToPath(package.path), index,
                               expected = track.auditionSource]() -> AuditionFile {
                        const auto preview = reaper_project::ReadPreview(source);
                        if (index >= preview.tracks.size() || PathToUtf8(preview.tracks[index].stem) != expected)
                            return {};
                        return std::make_shared<const std::string>(expected);
                    };
                } else if (!solo) {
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

enum class DraftGesture { Move, Left, Right, FadeIn, FadeOut, Gain };

struct DraftDrag {
    DraftClip original;
    DraftClip preview;
    std::size_t track = 0;
    std::size_t destination = 0;
    DraftGesture action = DraftGesture::Move;
    float originX = 0;
    float originY = 0;
    bool valid = false;
};

struct DraftWaveResult {
    std::vector<float> peaks;
    bool keep = false;
};

struct DraftSourceProbe {
    std::vector<DraftSource> sources;
    std::string invalidName;
};

struct DraftPlaylistKey {
    std::string databasePath;
    std::int64_t id = -1;
    std::int64_t count = -1;
    // Renames and moves keep the count but change stored paths, so the cache
    // key also tracks the database revision.
    std::uint64_t revision = 0;

    bool operator==(const DraftPlaylistKey& other) const {
        return databasePath == other.databasePath && id == other.id && count == other.count &&
               revision == other.revision;
    }
};

struct DraftWorkbench {
    Draft editor;
    DraftTime nativeDuration = 0;
    // Imported start and end of each trimmable REAPER clip; a trim can be dragged back to them.
    std::map<ClipId, std::pair<DraftTime, DraftTime>> nativeTrimmable;
    ClipId selected = 0;
    std::size_t track = 0;
    bool trackSelected = false;
    std::optional<DraftDrag> gesture;
    DraftTime playhead = 0;
    bool editing = false;
    bool snap = true;
    bool singleKeys = true;
    bool libraryOpen = true;
    bool inspectorOpen = false;
    bool reaperTarget = true;
    bool useSourceRate = false;
    bool requestExport = false;
    bool requestTrackDelete = false;
    int focusedFrame = -2;
    float zoom = 1;
    std::size_t menuTrack = 0;
    ClipId menuClip = 0;
    bool menuFadeOut = false;
    std::optional<DraftClip> clipboard;
    std::string libraryQuery;
    int64_t libraryPlaylist = -1;
    int64_t libraryFolder = -1;
    std::vector<AudioRecord> libraryFiles;
    DraftPlaylistKey libraryFilesKey;
    DraftPlaylistKey libraryJobKey;
    std::future<std::vector<AudioRecord>> libraryFilesJob;
    std::vector<std::size_t> libraryMatches;
    std::optional<std::string> libraryFilteredQuery;
    std::future<DraftSourceProbe> dropJob;
    std::uint64_t dropRevision = 0;
    DraftTime pendingDropTime = 0;
    std::optional<std::size_t> pendingDropTrack;
    std::string trackName;
    std::string exportName;
    double nextMissingCheck = 0;
    double nextRecoveryAttempt = 0;
    std::uint64_t persisted = 0;
    std::uint64_t persistedView = 0;
    std::uint64_t outputRevision = 0;
    std::uint64_t auditionRevision = 0;
    std::uint64_t exportingRevision = 0;
    std::uint32_t exportingRate = 0;
    std::uint32_t outputRate = 0;
    std::string status;
    // Package the panel is showing read-only; selecting the same package again
    // does not reopen it as a draft.
    std::string viewerPackage;
    std::string auditionId;
    std::string writtenPath;
    std::string exportingPath;
    std::set<std::string> missing;
    std::unordered_map<std::string, std::vector<float>> peaks;
    // Zoomed clip windows. Kept in memory for the open draft and never written out.
    std::unordered_map<std::string, std::vector<float>> detail;
    std::future<DraftWaveResult> waveformJob;
    // Finished only after the worker returns. Destroying a running future waits
    // on the interface thread, which is the stall commercial editors avoid.
    std::vector<std::future<DraftWaveResult>> retiredWaveforms;
    std::string waveformPath;
    bool waveformDetail = false;
    int waveformBuckets = 0;
    std::shared_ptr<std::atomic<bool>> stopWaveform;
    std::future<PackOutcome> exportJob;
    std::shared_ptr<std::atomic<bool>> cancel;
#if defined(_WIN32) || defined(__APPLE__)
    struct ReaperMedia {
        DraftContent content;
        std::shared_ptr<TemporaryWave> transfer;
        PackOutcome outcome;
    };
    std::optional<std::pair<std::uint64_t, std::uint32_t>> reaperMediaKey;
    std::future<ReaperMedia> reaperMediaJob;
    std::optional<ReaperMedia> reaperMedia;
    std::shared_ptr<std::atomic<bool>> cancelReaperMedia;
#endif
    ~DraftWorkbench() {
        if (cancel) cancel->store(true);
        if (stopWaveform) stopWaveform->store(true);
#if defined(_WIN32) || defined(__APPLE__)
        if (cancelReaperMedia) cancelReaperMedia->store(true);
#endif
    }
};

std::filesystem::path RecoveryPath()
{
    return Utf8ToPath(Platform::GetAppDataDir()) / "clip-drafts" / "current.harkendraft";
}

void CheckMissing(DraftWorkbench& workbench)
{
    workbench.missing.clear();
    for (const auto& track : workbench.editor.Content().tracks)
        for (const auto& clip : track.clips) {
            std::error_code error;
            if (!Platform::FileSystem::IsRegularFile(Utf8ToPath(clip.path), error))
                workbench.missing.insert(clip.path);
        }
}

DraftWorkbench& Workbench()
{
    static DraftWorkbench workbench;
    static bool restored = false;
    if (!restored) {
        restored = true;
        if (auto loaded = LoadDraft(RecoveryPath())) {
            workbench.editor.Reset(std::move(*loaded));
            workbench.persisted = workbench.editor.Revision();
            workbench.persistedView = workbench.editor.ViewRevision();
            workbench.editing = true;
            CheckMissing(workbench);
        }
        workbench.auditionId = RecoveryPath().u8string();
    }
    return workbench;
}

bool RecoverDraft(DraftWorkbench& workbench, bool archive = false)
{
    const auto recovery = RecoveryPath();
    std::error_code error;
    Platform::FileSystem::CreateDirectoryTree(recovery.parent_path(), error);
    if (error)
        return false;
    auto destination = recovery;
    if (archive) {
        const auto index = std::chrono::system_clock::now().time_since_epoch().count();
        destination = recovery.parent_path() / ("draft-" + std::to_string(index) + ".harkendraft");
    }
    if (!SaveDraft(destination, workbench.editor.Content()))
        return false;
    if (!archive) {
        workbench.persisted = workbench.editor.Revision();
        workbench.persistedView = workbench.editor.ViewRevision();
    }
    return true;
}

void ReportDraft(AppState& state, DraftWorkbench& workbench, const char* status, const std::string& detail = {})
{
    workbench.status = status;
    if (!detail.empty())
        workbench.status += ": " + detail;
    state.loadErrorToast = workbench.status;
    state.loadErrorToastUntil = ImGui::GetTime() + 5;
}

// A stem can disappear or be cut short while its project stays open; the next
// solo or play says so instead of going silent. Only headers are read.
bool ReaperPreviewReadable(const std::string& project)
{
    try {
        reaper_project::ReadPreview(Utf8ToPath(project));
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void SetDraftAudition(AppState& state, DraftWorkbench& workbench, bool play)
{
    auto& audio = state.audioEngine;
    const auto end = DraftEnd(workbench.editor.Content());
    if (end <= 0) {
        if (audio.getLoadedFilePath() == workbench.auditionId)
            audio.stop();
        return;
    }
    audio.stop();
    workbench.auditionRevision = workbench.editor.Revision();
    audio.loadFileWithAuditionAsync(workbench.auditionId,
        [content = workbench.editor.Content()]() -> AuditionFile {
            auto wave = NewWaveDirectory();
            if (!wave)
                return {};
            wave->file = wave->directory / "draft.wav";
            return WriteDraftPreview(wave->file, content) ? WaveHandle(wave) : AuditionFile{};
        }, play);
    if (workbench.playhead > 0)
        audio.seekToPosition(static_cast<float>(double(workbench.playhead) / end));
}

bool SwitchDraft(AppState& state, DraftWorkbench& workbench, DraftContent content)
{
    if (!workbench.editor.Content().tracks.empty() && !RecoverDraft(workbench, true)) {
        ReportDraft(state, workbench, L(ClipDraft_SaveFailed));
        return false;
    }
    if (state.audioEngine.getLoadedFilePath() == workbench.auditionId ||
        reaper_project::IsProjectPath(state.audioEngine.getLoadedFilePath()))
        state.audioEngine.stop();
    workbench.editor.Reset(std::move(content));
    workbench.selected = 0;
    workbench.track = 0;
    workbench.trackSelected = false;
    workbench.gesture.reset();
    workbench.playhead = 0;
    workbench.editing = true;
    if (workbench.stopWaveform)
        workbench.stopWaveform->store(true);
    workbench.peaks.clear();
    workbench.detail.clear();
    CheckMissing(workbench);
    OpenTrackWindow(state);
    return true;
}

std::string PackageMediaKey(const std::filesystem::path& package)
{
    // Same-named packages from different folders must not share extracted
    // media. Fold the full path and the file stamp into a stable suffix so a
    // reopened package keeps its media while a changed one gets a fresh copy.
    std::string key = package.u8string();
    std::error_code ec;
    key += "|" + std::to_string(Platform::FileSystem::FileByteSize(package, ec));
    std::int64_t nanos = 0;
    if (Platform::FileSystem::LastWriteNanoseconds(package, nanos, ec))
        key += "|" + std::to_string(nanos);
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char byte : key) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    char buffer[17];
    std::snprintf(buffer, sizeof(buffer), "%016llx", static_cast<unsigned long long>(hash));
    return buffer;
}

std::filesystem::path PackageMediaDir(const std::string& package)
{
    const auto path = Utf8ToPath(package);
    return Utf8ToPath(Platform::GetAppDataDir()) / "clip-drafts" / "media" /
           (path.stem().u8string() + "-" + PackageMediaKey(path));
}

// Opens a clip package as an editable draft: its audio is unpacked next to the
// drafts and the arrangement is restored from the package.
bool OpenPackageAsDraft(AppState& state, DraftWorkbench& workbench, const std::string& package)
{
    if (package.empty())
        return false;
    std::string error;
    auto content = ReadDraftFromPackage(Utf8ToPath(package), PackageMediaDir(package), &error);
    if (!content) {
        workbench.viewerPackage = package;
        ReportDraft(state, workbench, L(ClipDraft_OpenFailed), Utf8ToPath(package).filename().u8string());
        return false;
    }
    content->title = Utf8ToPath(package).stem().u8string();
    if (!SwitchDraft(state, workbench, std::move(*content)))
        return false;
    workbench.exportName = workbench.editor.Content().title;
    workbench.viewerPackage = package;
    workbench.status.clear();
    return true;
}

DraftTime SecondsToDraft(double seconds)
{
    if (!std::isfinite(seconds) || seconds <= 0)
        return 0;
    return std::llround(std::min(seconds, double(DraftTimeLimit) / DraftSecond) * DraftSecond);
}

DraftSourceProbe ProbeDraftRecords(const std::vector<AudioRecord>& records)
{
    DraftSourceProbe probe;
    probe.sources.reserve(records.size());
    for (const auto& record : records) {
        const auto path = Utf8ToPath(record.filePath);
        std::error_code error;
        if (record.filePath.empty() || IsPackagePath(std::string_view(record.filePath)) ||
            !Platform::FileSystem::IsRegularFile(path, error))
            return {{}, record.fileName};
        // The package writer decodes the source itself, so a file that only plays
        // through the Media Foundation fallback would fail later at export time.
        // Probe with the same decoder and refuse the drop instead.
        const auto length = ProbeDraftSource(path);
        if (!length)
            return {{}, record.fileName};
        probe.sources.push_back({record.filePath, path.stem().u8string(), length});
    }
    return probe;
}

bool ApplyDraftSources(AppState& state, DraftWorkbench& workbench, const DraftSourceProbe& probe,
                       bool makeNew, DraftTime start, std::optional<std::size_t> singleTrack)
{
    const auto& sources = probe.sources;
    if (sources.empty()) {
        ReportDraft(state, workbench, L(ClipDraft_InvalidSource), probe.invalidName);
        return false;
    }
    const std::string group = sources.size() > 1 ? L(ClipDraft_Group) : "";
    if (makeNew || !workbench.editing) {
        Draft next;
        next.SetTitle(sources.front().name);
        if (!next.Add(sources, 0, std::nullopt, group) || !SwitchDraft(state, workbench, next.Content()))
            return false;
    } else if (!workbench.editor.Add(sources, start, sources.size() == 1 ? singleTrack : std::nullopt, group)) {
        ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
        return false;
    }
    return true;
}

bool AddRecordsToDraft(AppState& state, const std::vector<AudioRecord>& records, bool makeNew,
                       DraftTime start, std::optional<std::size_t> singleTrack = std::nullopt)
{
    if (records.empty() || records.size() + 1 > DraftTrackLimit)
        return false;
    auto& workbench = Workbench();
    if (!ApplyDraftSources(state, workbench, ProbeDraftRecords(records), makeNew, start, singleTrack))
        return false;
    if (!RecoverDraft(workbench))
        ReportDraft(state, workbench, L(ClipDraft_SaveFailed));
    OpenTrackWindow(state);
    return true;
}

void QueueDraftDrop(AppState& state, DraftWorkbench& workbench, std::vector<AudioRecord> records,
                    DraftTime start, std::optional<std::size_t> track)
{
    if (workbench.dropJob.valid()) {
        ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
        return;
    }
    workbench.dropRevision = workbench.editor.Revision();
    workbench.pendingDropTime = start;
    workbench.pendingDropTrack = track;
    workbench.dropJob = std::async(std::launch::async,
        [records = std::move(records)] { return ProbeDraftRecords(records); });
}

void PollDraftDrop(AppState& state, DraftWorkbench& workbench)
{
    if (!workbench.dropJob.valid() ||
        workbench.dropJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    try {
        auto probe = workbench.dropJob.get();
        if (!workbench.editing || workbench.dropRevision != workbench.editor.Revision()) {
            ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
            return;
        }
        ApplyDraftSources(state, workbench, probe, false, workbench.pendingDropTime, workbench.pendingDropTrack);
    } catch (const std::exception&) {
        ReportDraft(state, workbench, L(ClipDraft_InvalidSource));
    }
}

DraftTime SnapDraftTime(const DraftWorkbench& workbench, DraftTime time, DraftTime threshold, ClipId exclude = 0)
{
    time = std::clamp(time, DraftTime{0}, DraftTimeLimit);
    if (!workbench.snap)
        return time;
    auto best = time;
    auto distance = threshold;
    const auto offer = [&](DraftTime candidate) {
        const auto delta = std::abs(candidate - time);
        if (delta <= distance) {
            best = candidate;
            distance = delta;
        }
    };
    constexpr DraftTime step = 100000;
    offer(((time + step / 2) / step) * step);
    offer(workbench.playhead);
    for (const auto& track : workbench.editor.Content().tracks)
        for (const auto& clip : track.clips)
            if (clip.id != exclude) {
                offer(clip.start);
                offer(clip.start + clip.length);
            }
    return best;
}

void UpdateGesture(DraftWorkbench& workbench, std::size_t lane, DraftTime delta, DraftTime snapDistance, float gainDelta)
{
    auto& gesture = *workbench.gesture;
    auto& prospective = gesture.preview;
    const auto& original = gesture.original;
    prospective = original;
    gesture.destination = gesture.track;
    const auto snapped = [&](DraftTime value) {
        return SnapDraftTime(workbench, value, snapDistance, original.id);
    };
    // A REAPER clip can give back what was trimmed, never more than it was imported with.
    std::pair<DraftTime, DraftTime> imported{original.start, original.start + original.length};
    const auto found = workbench.nativeTrimmable.find(original.id);
    if (found != workbench.nativeTrimmable.end())
        imported = found->second;
    switch (gesture.action) {
    case DraftGesture::Move:
        prospective.start = snapped(original.start + delta);
        gesture.destination = lane;
        break;
    case DraftGesture::Left: {
        const auto shift = std::clamp(snapped(original.start + delta) - original.start,
                                      workbench.nativeDuration ? imported.first - original.start : -original.sourceIn,
                                      original.length - 1);
        prospective.start = original.start + shift;
        prospective.sourceIn += shift;
        prospective.length -= shift;
        break;
    }
    case DraftGesture::Right:
        prospective.length = std::clamp(snapped(original.start + original.length + delta) - original.start,
                                        DraftTime{1}, workbench.nativeDuration ? imported.second - original.start :
                                            original.sourceLength - original.sourceIn);
        break;
    case DraftGesture::FadeIn:
        prospective.fadeIn = std::clamp(original.fadeIn + delta, DraftTime{0},
                                        original.length - original.fadeOut);
        break;
    case DraftGesture::FadeOut:
        prospective.fadeOut = std::clamp(original.fadeOut - delta, DraftTime{0},
                                         original.length - original.fadeIn);
        break;
    case DraftGesture::Gain:
        prospective.gainDb = std::clamp(std::round((original.gainDb + gainDelta) * 2) / 2, -60.0, 12.0);
        break;
    }
    prospective.fadeIn = std::min(prospective.fadeIn, prospective.length);
    prospective.fadeOut = std::min(prospective.fadeOut, prospective.length - prospective.fadeIn);
    gesture.valid = workbench.editor.CanPlace(prospective, gesture.destination);
}

// One layout for the whole workbench, so the toolbar, the three column
// headers and the rows share the same lines.
struct DraftMetrics {
    float control = 0;   // every toolbar and header control
    float toolbar = 0;
    float header = 0;    // library header, track header and ruler
    float row = 0;
    float status = 0;
    float rail = 0;      // track header column
    float library = 0;
    float inspector = 0;
    float inset = 0;     // horizontal inset of column content
};

DraftMetrics ResolveDraftMetrics(float width)
{
    DraftMetrics m;
    const float line = ImGui::GetTextLineHeight();
    float rulerLine;
    {
        ReadingTextScope reading;
        rulerLine = ImGui::GetTextLineHeight();
    }
    m.control = std::max(metrics::kHeightMd, line + 2.0f);
    m.toolbar = m.control + 2 * metrics::kGap8 + metrics::kGap4;
    m.header = std::round(std::max(m.control + metrics::kGap8, rulerLine + 2 * metrics::kGap12));
    m.row = std::round(std::max(3 * m.control + 2 * metrics::kGap8, line * 2 + m.control + 30));
    m.status = std::round(m.control + metrics::kGap8);
    m.rail = std::round(std::clamp(width * .15f, 156.0f, 192.0f));
    m.library = std::round(std::clamp(width * .197f, 196.0f, 248.0f));
    m.inspector = std::round(std::clamp(width * .2f, 204.0f, 252.0f));
    m.inset = metrics::kGap12;
    return m;
}

struct DraftStyle {
    ImU32 panel, tools, lane, folderLane, selected, edge, grid, text, muted, wave, playhead;
    ImVec4 clipBody, clipTop, clipEdge, selection, accent, warning;
};

DraftStyle ResolveDraftStyle()
{
    const auto& theme = ThemeColors::current();
    const auto waveform = ResolveThemeModuleColors(theme).waveform;
    const auto background = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
    const auto controls = ImLerp(TransportContrast::Over(theme.toolbarBG, background),
                                theme.controlAccent, .095f);
    const auto lane = ImLerp(background, TransportContrast::Over(waveform.background, background), .46f);
    const auto header = ImLerp(lane, controls, .63f);
    const auto grid = ImLerp(lane, ImGui::GetStyleColorVec4(ImGuiCol_Text), .12f);
    const auto stroke = ImLerp(lane, waveform.secondary, .61f);
    const auto ink = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    const auto color = [](const ImVec4& value) { return ImGui::GetColorU32(ImVec4(value.x, value.y, value.z, 1)); };
    DraftStyle style;
    style.panel = color(header);
    style.tools = color(controls);
    style.lane = color(lane);
    style.folderLane = color(ImLerp(lane, controls, .32f));
    style.selected = color(ImLerp(lane, waveform.secondary, .32f));
    style.edge = color(ImLerp(grid, controls, .35f));
    style.grid = color(grid);
    style.text = color(ink);
    style.muted = color(TransportContrast::ForSurface(theme.resultsSecondaryText, header, 4.5f));
    style.wave = color(TransportContrast::ForSurface(waveform.primary, header, 3.5f));
    style.playhead = color(waveform.playhead);
    style.clipBody = ImLerp(lane, waveform.secondary, .31f);
    style.clipTop = ImLerp(lane, waveform.secondary, .48f);
    style.clipEdge = stroke;
    style.selection = TransportContrast::ForSurface(waveform.primary, lane, 3.5f);
    style.accent = TransportContrast::Over(theme.controlAccent, header);
    style.warning = TransportContrast::Over(theme.meterWarning, header);
    return style;
}

constexpr auto kUndoIcon = "\xee\x8a\xa1";
constexpr auto kRedoIcon = "\xee\x8a\xa0";
constexpr auto kSnapIcon = "\xee\x8a\xb5";
constexpr auto kSplitIcon = "\xee\x85\x8e";
constexpr auto kMoreIcon = "\xee\x82\xb6";
constexpr auto kFolderPlusIcon = "\xee\x83\x99";
constexpr auto kTrashIcon = "\xee\x86\x8e";
constexpr auto kWaveIcon = "\xee\x95\x9b";

bool DraftButton(const char* label, const char* icon = nullptr, bool active = false,
                 bool enabled = true, const char* tooltip = nullptr,
                 aura::ui::ButtonVariant variant = aura::ui::ButtonVariant::Secondary,
                 aura::ui::ButtonSize size = aura::ui::ButtonSize::Md, bool centerInk = true)
{
    using namespace aura::ui;
    return Button(label, {active ? ButtonVariant::Selected : variant, size, icon, false, !enabled, tooltip,
                          centerInk, icon && label});
}

float DraftButtonWidth(const char* label, const char* icon = nullptr,
                       aura::ui::ButtonSize size = aura::ui::ButtonSize::Md)
{
    char buffer[512];
    if (icon && label)
        std::snprintf(buffer, sizeof(buffer), "%s  %s", icon, label);
    else
        std::snprintf(buffer, sizeof(buffer), "%s", icon ? icon : label ? label : "");
    const float pad = size == aura::ui::ButtonSize::Sm ? metrics::kPadXSm :
                      size == aura::ui::ButtonSize::Lg ? metrics::kPadXLg : metrics::kPadXMd;
    return ImGui::CalcTextSize(buffer, nullptr, true).x + 2 * pad;
}

// Icon-only tool: the glyph stays centred because no label follows it.
bool DraftIcon(const char* id, const char* icon, const char* tooltip, bool enabled = true, bool active = false,
               aura::ui::ButtonSize size = aura::ui::ButtonSize::Md)
{
    const std::string label = std::string(icon) + "##" + id;
    return DraftButton(label.c_str(), nullptr, active, enabled, tooltip,
                       active ? aura::ui::ButtonVariant::Selected : aura::ui::ButtonVariant::Icon, size);
}

float DraftIconWidth(const char* icon, aura::ui::ButtonSize size = aura::ui::ButtonSize::Md)
{
    return DraftButtonWidth(icon, nullptr, size);
}

float DraftLabelY(ImFont* font, float size, const char* label, float center)
{
    return aura::ui::CenteredInkY(font, size, label, label + std::strlen(label), center);
}

void DrawDraftLabel(ImDrawList* draw, ImFont* font, float x, float center, ImU32 color,
                    const char* label, const ImVec4* clip = nullptr)
{
    const float size = ImGui::GetFontSize();
    draw->AddText(font, size, ImVec2(x, DraftLabelY(font, size, label, center)), color, label, nullptr, 0, clip);
}

bool DraftTitleIcon(const char* id, const char* icon, const char* tooltip, float x, float center,
                    bool enabled = true, bool centerInk = true)
{
    constexpr auto size = aura::ui::ButtonSize::Sm;
    const bool close = std::string_view(icon) == ICON_LC_X;
    const float fontSize = ImGui::GetFontSize();
    const float iconCenter = centerInk || close ? center :
        DraftLabelY(ImGui::GetFont(), fontSize, icon, center) + fontSize * .5f;
    ImGui::SetCursorScreenPos(ImVec2(x, std::round(iconCenter - metrics::kHeightSm * .5f)));
    ImGui::PushID(id);
    const bool clicked = aura::ui::Button(icon, {aura::ui::ButtonVariant::Icon, size, nullptr, false, !enabled,
                                                 tooltip, centerInk, centerInk});
    ImGui::PopID();
    return clicked;
}

bool DrawDraftColumnTitle(const DraftStyle& style, const DraftMetrics& m, const ImRect& band,
                          const char* title, const char* id, const char* icon, const char* tooltip,
                          bool enabled = true)
{
    const float center = band.GetCenter().y;
    const float action = band.Max.x - m.inset + metrics::kGap4 - DraftIconWidth(icon, aura::ui::ButtonSize::Sm);
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec4 clip(band.Min.x, band.Min.y, action - metrics::kGap4, band.Max.y);
    DrawDraftLabel(draw, GetUIFontEmphasis(), band.Min.x + m.inset, center, style.text, title, &clip);
    draw->AddLine(ImVec2(band.Min.x, band.Max.y - .5f), ImVec2(band.Max.x, band.Max.y - .5f), style.edge);
    return DraftTitleIcon(id, icon, tooltip, action, center, enabled, false);
}

// Mute and solo keep the shared button shape; a lit state takes the meter
// warning colour for mute and the interaction accent for solo.
bool DraftTrackToggle(const char* label, bool on, const ImVec4& accent, const ImVec2& size, const char* tooltip)
{
    namespace paint = aura::ui::ActionButtonStyle;
    const auto& theme = ThemeColors::current();
    const auto surface = TransportContrast::Over(paint::CurrentSurface(), theme.mainWindowBG);
    const paint::Scope scope(on ? paint::Make(surface, accent, theme.interfaceText, theme.interfaceText,
                                              aura::ui::ButtonVariant::Selected)
                                : paint::Make(theme, surface, aura::ui::ButtonVariant::Secondary));
    ImGui::PushFont(GetUIFontEmphasis());
    const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0, 0, 0, 0));
    const bool clicked = paint::Draw(label, size);
    ImGui::PopStyleColor();
    if (ImGui::IsItemVisible()) {
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        const ImVec4 clip(low.x, low.y, high.x, high.y);
        auto* font = ImGui::GetFont();
        const float fontSize = ImGui::GetFontSize();
        const char* end = label + std::strlen(label);
        const ImVec2 center((low.x + high.x) * .5f, (low.y + high.y) * .5f);
        ImGui::GetWindowDrawList()->AddText(font, fontSize,
            aura::ui::CenteredInkPosition(font, fontSize, label, end, center), ink, label, end, 0, &clip);
    }
    ImGui::PopFont();
    aura::ui::DrawFocusRing();
    if (tooltip && ImGui::IsItemHovered())
        aura::ui::Tooltip(tooltip);
    return clicked;
}

const char* FadeShapeLabel(FadeShape shape)
{
    switch (shape) {
    case FadeShape::SCurve: return L(ClipDraft_ShapeS);
    case FadeShape::Exponential: return L(ClipDraft_ShapeExponential);
    case FadeShape::Logarithmic: return L(ClipDraft_ShapeLogarithmic);
    case FadeShape::Rounded: return L(ClipDraft_ShapeRounded);
    case FadeShape::Linear: break;
    }
    return L(ClipDraft_ShapeLinear);
}

void ForgetDraftWaveform(DraftWorkbench& workbench, const std::string& path)
{
    workbench.peaks.erase(path);
    const auto prefix = path + "\n";
    for (auto item = workbench.detail.begin(); item != workbench.detail.end();) {
        if (item->first.rfind(prefix, 0) == 0)
            item = workbench.detail.erase(item);
        else
            ++item;
    }
}

// Peaks for the clip's own source range, one bucket per displayed pixel (capped).
// The samples are reduced while reading, so the fine waveform is not stored on disk
// and the decoded file is not kept.
std::vector<float> PeaksForClipWindow(const std::string& path, DraftTime sourceIn, DraftTime length, int buckets,
                                      const std::atomic<bool>* cancel)
{
    if (path.empty() || length <= 0 || buckets <= 0)
        return {};
    NativeFloatReader reader;
    if (!reader.open(path))
        return {};
    const auto rate = reader.metadata().sampleRate;
    const auto channels = std::max<std::uint32_t>(1, reader.metadata().channels);
    if (rate == 0)
        return {};
    const auto total = reader.metadata().hasReportedFrames ? reader.metadata().reportedFrames : 0;
    auto start = static_cast<std::uint64_t>(std::max<DraftTime>(0, sourceIn)) * rate / 1000000ull;
    auto count = std::max<std::uint64_t>(1, static_cast<std::uint64_t>(length) * rate / 1000000ull);
    if (total > 0) {
        if (start >= total)
            return {};
        count = std::min(count, total - start);
    }
    const auto seek = reader.seek(start, cancel);
    if (seek.status == NativeFloatReader::ReadStatus::Cancelled ||
        seek.status == NativeFloatReader::ReadStatus::Error)
        return {};
    const int used = static_cast<int>(std::min<std::uint64_t>(static_cast<std::uint64_t>(buckets), count));
    std::vector<float> peaks(static_cast<std::size_t>(std::max(used, 1)), 0.0f);
    std::vector<float> buffer(8192 * static_cast<std::size_t>(channels));
    std::uint64_t seen = 0;
    while (seen < count) {
        if (cancel && cancel->load(std::memory_order_acquire))
            return {};
        const auto want = std::min<std::uint64_t>(8192, count - seen);
        const auto read = reader.read(buffer.data(), want, cancel);
        if (read.status == NativeFloatReader::ReadStatus::Cancelled)
            return {};
        if (read.framesRead == 0 || read.status == NativeFloatReader::ReadStatus::Error)
            break;
        for (std::uint64_t frame = 0; frame < read.framesRead && seen + frame < count; ++frame) {
            const auto index = seen + frame;
            const auto slot = std::min(peaks.size() - 1,
                                       static_cast<std::size_t>(index * peaks.size() / count));
            float peak = 0;
            const auto base = static_cast<std::size_t>(frame) * static_cast<std::size_t>(channels);
            for (std::uint32_t channel = 0; channel < channels; ++channel)
                peak = std::max(peak, std::abs(buffer[base + channel]));
            peaks[slot] = std::max(peaks[slot], peak);
        }
        seen += read.framesRead;
    }
    return peaks;
}

void StoreDraftWaveform(DraftWorkbench& workbench, DraftWaveResult result)
{
    if (!workbench.stopWaveform || workbench.stopWaveform->load() || !result.keep)
        return;
    auto& slot = workbench.waveformDetail ? workbench.detail : workbench.peaks;
    if (slot.size() >= DraftClipLimit && !slot.count(workbench.waveformPath))
        slot.erase(slot.begin());
    slot.insert_or_assign(workbench.waveformPath, std::move(result.peaks));
}

// The interface thread never waits for a worker. A replaced job is cancelled and
// kept until it has actually returned, then discarded.
void RetireDraftWaveform(DraftWorkbench& workbench)
{
    if (workbench.stopWaveform)
        workbench.stopWaveform->store(true, std::memory_order_release);
    if (workbench.waveformJob.valid())
        workbench.retiredWaveforms.push_back(std::move(workbench.waveformJob));
    workbench.stopWaveform.reset();
    workbench.waveformDetail = false;
    workbench.waveformBuckets = 0;
}

void ReleaseRetiredWaveforms(DraftWorkbench& workbench)
{
    for (auto job = workbench.retiredWaveforms.begin(); job != workbench.retiredWaveforms.end();) {
        if (!job->valid() || job->wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            if (job->valid())
                job->get();
            job = workbench.retiredWaveforms.erase(job);
        } else {
            ++job;
        }
    }
}

void PollDraftWaveform(DraftWorkbench& workbench)
{
    ReleaseRetiredWaveforms(workbench);
    if (!workbench.waveformJob.valid() ||
        workbench.waveformJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    StoreDraftWaveform(workbench, workbench.waveformJob.get());
    workbench.stopWaveform.reset();
    workbench.waveformDetail = false;
    workbench.waveformBuckets = 0;
}

void StartDraftOverview(DraftWorkbench& workbench, const std::string& path)
{
    RetireDraftWaveform(workbench);
    workbench.waveformPath = path;
    workbench.waveformDetail = false;
    workbench.waveformBuckets = 1024;
    workbench.stopWaveform = std::make_shared<std::atomic<bool>>(false);
    workbench.waveformJob = std::async(std::launch::async, [path, cancel = workbench.stopWaveform] {
        DraftWaveResult result;
        if (cancel->load())
            return result;
        try {
            WaveformExtractResult extracted;
            if (!cancel->load() &&
                WaveformExtractor::ExtractMini(path, 1024, extracted, false, cancel.get()))
                result.peaks = std::move(extracted.peaks);
            result.keep = !cancel->load();
        } catch (...) {
            result.keep = cancel && !cancel->load();
        }
        return result;
    });
}

struct DraftWaveWindow {
    DraftTime sourceIn = 0;
    DraftTime length = 0;
    int buckets = 0;
    std::string key;
};

struct DraftPeakView {
    const std::vector<float>* peaks = nullptr;
    DraftTime sourceIn = 0;
    DraftTime length = 0;
    int buckets = 0;
    bool window = false;
};

std::string DraftWindowKey(const std::string& path, DraftTime sourceIn, DraftTime length, int buckets)
{
    return path + "\n" + std::to_string(sourceIn) + ":" + std::to_string(length) + ":" + std::to_string(buckets);
}

bool ParseDraftWaveKey(std::string_view key, std::string_view path, DraftTime& sourceIn, DraftTime& length, int& buckets)
{
    const auto header = path.size() + 1;
    if (key.size() <= header || key.substr(0, path.size()) != path || key[path.size()] != '\n')
        return false;
    const auto text = std::string(key.substr(header));
    char* end = nullptr;
    const auto startValue = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != ':')
        return false;
    const auto lengthText = end + 1;
    const auto lengthValue = std::strtoll(lengthText, &end, 10);
    if (end == lengthText || *end != ':')
        return false;
    const auto bucketText = end + 1;
    const auto bucketValue = std::strtol(bucketText, &end, 10);
    if (end == bucketText || *end != '\0' || lengthValue <= 0 || bucketValue <= 0)
        return false;
    sourceIn = static_cast<DraftTime>(startValue);
    length = static_cast<DraftTime>(lengthValue);
    buckets = static_cast<int>(bucketValue);
    return true;
}

// The visible slice, padded and snapped so a small scroll reuses the same peaks.
DraftWaveWindow VisibleDraftWindow(const DraftClip& clip, double t0, double t1, float visiblePixels)
{
    t0 = std::clamp(t0, 0.0, 1.0);
    t1 = std::clamp(t1, t0, 1.0);
    const double span = std::max(t1 - t0, 1.0 / 1024.0);
    const double quantum = std::max(span * 0.5, 1.0 / 64.0);
    const double start = std::clamp(std::floor(std::max(0.0, t0 - span * 0.5) / quantum) * quantum, 0.0, 1.0);
    double end = std::clamp(std::ceil(std::min(1.0, t1 + span * 0.5) / quantum) * quantum, start, 1.0);
    if (end <= start)
        end = std::min(1.0, start + span);
    DraftWaveWindow window;
    const auto clipEnd = clip.sourceIn + std::max<DraftTime>(clip.length, 1);
    window.sourceIn = std::clamp(clip.sourceIn + static_cast<DraftTime>(std::llround(double(clip.length) * start)),
                                 clip.sourceIn, clipEnd);
    const auto windowEnd = std::clamp(clip.sourceIn + static_cast<DraftTime>(std::llround(double(clip.length) * end)),
                                      window.sourceIn + 1, std::max(window.sourceIn + 1, clipEnd));
    window.length = std::max<DraftTime>(1, windowEnd - window.sourceIn);
    const double cover = double(window.length) / std::max(1.0, double(clip.length) * span);
    window.buckets = DraftWaveformBuckets(static_cast<float>(double(visiblePixels) * cover));
    window.key = DraftWindowKey(clip.path, window.sourceIn, window.length, window.buckets);
    return window;
}

DraftPeakView FindDraftPeakView(const DraftWorkbench& workbench, const DraftClip& clip,
                                DraftTime viewIn, DraftTime viewOut)
{
    DraftPeakView best;
    auto bestLength = std::numeric_limits<DraftTime>::max();
    for (const auto& [key, peaks] : workbench.detail) {
        DraftTime sourceIn = 0;
        DraftTime length = 0;
        int buckets = 0;
        if (peaks.empty() || !ParseDraftWaveKey(key, clip.path, sourceIn, length, buckets))
            continue;
        if (sourceIn > viewIn || sourceIn + length < viewOut)
            continue;
        const bool tighter = length < bestLength || (length == bestLength && buckets > best.buckets);
        if (!tighter)
            continue;
        best.peaks = &peaks;
        best.sourceIn = sourceIn;
        best.length = length;
        best.buckets = buckets;
        best.window = true;
        bestLength = length;
    }
    return best;
}

void StartDraftDetail(DraftWorkbench& workbench, const std::string& path, const DraftWaveWindow& window)
{
    RetireDraftWaveform(workbench);
    workbench.waveformPath = window.key;
    workbench.waveformDetail = true;
    workbench.waveformBuckets = window.buckets;
    workbench.stopWaveform = std::make_shared<std::atomic<bool>>(false);
    workbench.waveformJob = std::async(std::launch::async,
        [path, sourceIn = window.sourceIn, length = window.length, buckets = window.buckets,
         cancel = workbench.stopWaveform] {
            DraftWaveResult result;
            if (cancel->load())
                return result;
            try {
                result.peaks = PeaksForClipWindow(path, sourceIn, length, buckets, cancel.get());
                result.keep = !cancel->load();
            } catch (...) {
                result.keep = cancel && !cancel->load();
            }
            return result;
        });
}

void RequestDraftWaveform(DraftWorkbench& workbench, const DraftClip& clip, float visiblePixels, double t0, double t1)
{
    if (workbench.gesture || clip.path.empty() || workbench.missing.count(clip.path) || !(visiblePixels > 2) ||
        clip.length <= 0)
        return;
    if (!workbench.peaks.count(clip.path)) {
        if (!workbench.waveformJob.valid())
            StartDraftOverview(workbench, clip.path);
        return;
    }
    const double visible = std::clamp(t1, 0.0, 1.0) - std::clamp(t0, 0.0, 1.0);
    const auto visibleLength = std::max<DraftTime>(
        1, static_cast<DraftTime>(std::llround(double(clip.length) * std::clamp(visible, 0.0, 1.0))));
    const auto sourceLength = clip.sourceLength > 0 ? clip.sourceLength : clip.length;
    if (!DraftWaveformNeedsDetail(sourceLength, visibleLength, visiblePixels))
        return;
    const auto window = VisibleDraftWindow(clip, t0, t1, visiblePixels);
    const auto viewIn = clip.sourceIn +
        static_cast<DraftTime>(std::llround(double(clip.length) * std::clamp(t0, 0.0, 1.0)));
    const auto viewOut = clip.sourceIn +
        static_cast<DraftTime>(std::llround(double(clip.length) * std::clamp(t1, 0.0, 1.0)));
    const auto ready = FindDraftPeakView(workbench, clip, viewIn, std::max(viewIn + 1, viewOut));
    if (ready.window && ready.buckets >= window.buckets)
        return;
    // One detail job at a time: clips of the same source otherwise cancel each
    // other's windows every frame and detail waveforms never finish. The next
    // request starts once the current job completes and its result is cached.
    if (workbench.waveformJob.valid())
        return;
    StartDraftDetail(workbench, clip.path, window);
}

float DraftPeakAt(const std::vector<float>& values, double begin, double end)
{
    if (values.empty())
        return 0;
    const double last = static_cast<double>(values.size());
    const auto first = static_cast<std::size_t>(std::clamp(begin, 0.0, last - 1));
    auto stop = static_cast<std::size_t>(std::clamp(std::ceil(end), begin + 1.0, last));
    if (stop <= first)
        stop = std::min(values.size(), first + 1);
    float peak = 0;
    for (std::size_t index = first; index < stop; ++index)
        peak = std::max(peak, std::abs(values[index]));
    return peak;
}

ImVec4 TrackTint(const DraftTrack& track, const DraftStyle& style)
{
    if (!track.color)
        return style.clipEdge;
    return ImVec4(float((track.color >> 16) & 255) / 255, float((track.color >> 8) & 255) / 255,
                  float(track.color & 255) / 255, 1);
}

struct ClipBox {
    ImVec2 min, max;
    float headerBottom, tool, trim;
    ImRect gain() const { return {ImVec2(max.x - tool * 2, min.y), ImVec2(max.x - tool, headerBottom)}; }
    ImRect menu() const { return {ImVec2(max.x - tool, min.y), ImVec2(max.x, headerBottom)}; }
    bool ShowTools() const { return max.x - min.x >= tool * 3.6f; }
};

std::pair<float, float> DraftLaneTitleBounds(float top, float row)
{
    const float titleTop = top + std::min(row * .1f, 10.0f);
    return {titleTop, titleTop + std::round(ImGui::GetTextLineHeight() + metrics::kGap8)};
}

ClipBox GetClipBox(const DraftClip& clip, float timeLeft, double scale, float top, float row)
{
    const auto x0 = timeLeft + static_cast<float>(clip.start * scale);
    const auto x1 = std::max(x0 + 2, timeLeft + static_cast<float>((clip.start + clip.length) * scale));
    const auto [titleTop, titleBottom] = DraftLaneTitleBounds(top, row);
    return {ImVec2(x0, titleTop), ImVec2(x1, top + row - (titleTop - top)), titleBottom, titleBottom - titleTop,
            std::min(7.0f, (x1 - x0) * .24f)};
}

std::optional<DraftGesture> FadeGestureAt(const DraftClip& clip, const ClipBox& box, ImVec2 mouse, double scale)
{
    if (std::abs(mouse.y - box.headerBottom) > 6)
        return std::nullopt;
    const float fromLeft = mouse.x - box.min.x;
    const float fromRight = box.max.x - mouse.x;
    const bool fadeIn = std::abs(fromLeft - clip.fadeIn * scale) <= 7;
    const bool fadeOut = std::abs(fromRight - clip.fadeOut * scale) <= 7;
    if (!fadeIn && !fadeOut)
        return std::nullopt;
    return fadeIn && (!fadeOut || fromLeft < fromRight) ? DraftGesture::FadeIn : DraftGesture::FadeOut;
}

std::optional<DraftGesture> ClipGestureAt(const DraftClip& clip, const ClipBox& box, ImVec2 mouse, double scale)
{
    if (box.ShowTools()) {
        if (box.menu().Contains(mouse))
            return std::nullopt;
        if (box.gain().Contains(mouse))
            return DraftGesture::Gain;
    }
    if (const auto fade = FadeGestureAt(clip, box, mouse, scale))
        return fade;
    if (mouse.x - box.min.x < box.trim)
        return DraftGesture::Left;
    if (box.max.x - mouse.x < box.trim)
        return DraftGesture::Right;
    if (mouse.y <= box.headerBottom)
        return DraftGesture::Move;
    return std::nullopt;
}

bool IsTrimGesture(DraftGesture action)
{
    return action == DraftGesture::Left || action == DraftGesture::Right;
}

void DrawTrimEdge(ImDrawList* draw, const ClipBox& box, DraftGesture action, ImU32 color)
{
    const float inset = std::min(1.5f, (box.max.x - box.min.x) * .25f);
    const float edge = action == DraftGesture::Left ? box.min.x + inset : box.max.x - inset;
    draw->AddLine(ImVec2(edge, box.min.y + 3), ImVec2(edge, box.max.y - 3), color, 2);
}

// The fade curve runs from the silent clip edge at the bottom to full level
// at the header line; the attenuated part above it is shaded.
void DrawFade(ImDrawList* draw, const ClipBox& box, float edge, float inner, FadeShape shape, ImU32 line, ImU32 shade)
{
    constexpr int kSteps = 24;
    const int steps = shape == FadeShape::Linear ? 1 : kSteps;
    const float top = box.headerBottom, bottom = box.max.y - 1;
    ImVec2 points[kSteps + 1];
    for (int step = 0; step <= steps; ++step) {
        const float t = float(step) / float(steps);
        points[step] = ImVec2(ImLerp(edge, inner, t), bottom - (bottom - top) * float(DraftFadeCurve(shape, t)));
    }
    // Adjacent strips would show seams where their anti-aliased edges overlap.
    const auto flags = draw->Flags;
    draw->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    for (int step = 0; step < steps; ++step)
        draw->AddQuadFilled(ImVec2(points[step].x, top), ImVec2(points[step + 1].x, top), points[step + 1],
                            points[step], shade);
    draw->Flags = flags;
    draw->AddPolyline(points, steps + 1, line, ImDrawFlags_None, 1.3f);
}

void DrawDraftClip(DraftWorkbench& workbench, const DraftStyle& style,
                   ImDrawList* draw, const DraftClip& clip, const DraftTrack* track,
                   const ClipBox& box, bool valid, bool audible, bool hovered)
{
    if (!ImGui::IsRectVisible(box.min, box.max))
        return;
    const bool selected = clip.id == workbench.selected;
    const auto tint = track ? TrackTint(*track, style) : style.clipEdge;
    auto body = ImLerp(style.clipBody, tint, selected ? .34f : .12f);
    auto header = ImLerp(style.clipTop, tint, selected ? .5f : .14f);
    const float alpha = audible ? 1.0f : .45f;
    body.w = header.w = alpha;
    auto ink = TransportContrast::ForSurface(ImGui::GetStyleColorVec4(ImGuiCol_Text), header, 4.5f);
    ink.w = alpha;
    const auto text = ImGui::GetColorU32(ink);
    constexpr float rounding = 5.0f;
    draw->AddRectFilled(box.min, box.max, ImGui::GetColorU32(body), rounding);
    draw->AddRectFilled(box.min, ImVec2(box.max.x, box.headerBottom), ImGui::GetColorU32(header), rounding,
                        ImDrawFlags_RoundCornersTop);
    draw->AddRect(box.min, box.max, (!valid || workbench.missing.count(clip.path)) ?
        ImGui::GetColorU32(ImGuiCol_PlotHistogramHovered) :
        ImGui::GetColorU32(selected ? style.selection : tint), rounding, ImDrawFlags_None, selected ? 1.6f : 1.0f);
    if (box.max.x - box.min.x < 7)
        return;
    draw->PushClipRect(box.min, box.max, true);
    const auto middle = (box.headerBottom + box.max.y) * .5f;
    const auto clipWidth = box.max.x - box.min.x;
    const float visibleLeft = std::max(box.min.x, draw->GetClipRectMin().x);
    const float visibleRight = std::min(box.max.x, draw->GetClipRectMax().x);
    const double visibleT0 = std::clamp(double(visibleLeft - box.min.x) / clipWidth, 0.0, 1.0);
    const double visibleT1 = std::clamp(double(visibleRight - box.min.x) / clipWidth, visibleT0, 1.0);
    if (visibleRight - visibleLeft >= 1)
        RequestDraftWaveform(workbench, clip, visibleRight - visibleLeft, visibleT0, visibleT1);
    draw->AddLine(ImVec2(box.min.x, middle), ImVec2(box.max.x, middle), style.grid);
    const auto viewIn = clip.sourceIn +
        static_cast<DraftTime>(std::llround(double(clip.length) * visibleT0));
    const auto viewOut = clip.sourceIn +
        static_cast<DraftTime>(std::llround(double(clip.length) * visibleT1));
    auto view = FindDraftPeakView(workbench, clip, viewIn, std::max(viewIn + 1, viewOut));
    if (!view.peaks) {
        const auto overview = workbench.peaks.find(clip.path);
        if (overview != workbench.peaks.end() && !overview->second.empty())
            view.peaks = &overview->second;
    }
    if (view.peaks && clip.length > 0 && visibleRight > visibleLeft && (view.window || clip.sourceLength > 0)) {
        // One solid column per visible pixel, submitted as a single mesh.
        // Anti-aliased lines were one draw each and dropped the frame rate as
        // soon as the timeline opened.
        const int columns = std::clamp(static_cast<int>(std::ceil(visibleRight - visibleLeft)), 1, 4096);
        const float span = std::max(1.0f, visibleRight - visibleLeft);
        const auto halfHeight = (box.max.y - box.headerBottom) * .46f;
        auto wave = ImGui::ColorConvertU32ToFloat4(style.wave);
        wave.w = alpha;
        const auto waveColor = ImGui::GetColorU32(wave);
        constexpr int kBatch = 1024;
        for (int batch = 0; batch < columns; batch += kBatch) {
            const int count = std::min(kBatch, columns - batch);
            draw->PrimReserve(count * 6, count * 4);
            for (int column = batch; column < batch + count; ++column) {
                const float x0 = visibleLeft + span * static_cast<float>(column) / static_cast<float>(columns);
                const float x1 = visibleLeft + span * static_cast<float>(column + 1) / static_cast<float>(columns);
                const double t0 = std::clamp(double(x0 - box.min.x) / clipWidth, 0.0, 1.0);
                const double t1 = std::clamp(double(x1 - box.min.x) / clipWidth, 0.0, 1.0);
                const double source0 = double(clip.sourceIn) + double(clip.length) * t0;
                const double source1 = double(clip.sourceIn) + double(clip.length) * t1;
                double begin, end;
                if (view.window && view.length > 0) {
                    const double scale = static_cast<double>(view.peaks->size()) / static_cast<double>(view.length);
                    begin = (source0 - static_cast<double>(view.sourceIn)) * scale;
                    end = (source1 - static_cast<double>(view.sourceIn)) * scale;
                } else {
                    const double scale = static_cast<double>(view.peaks->size()) /
                                         static_cast<double>(std::max<DraftTime>(clip.sourceLength, 1));
                    begin = source0 * scale;
                    end = source1 * scale;
                }
                const auto relative = static_cast<DraftTime>(static_cast<double>(clip.length) * (t0 + t1) * 0.5);
                const auto level = std::min(1.0f, DraftPeakAt(*view.peaks, begin, end) *
                                                       static_cast<float>(DraftGainAt(clip, relative)));
                const auto half = std::max(.5f, level * halfHeight);
                draw->PrimRect(ImVec2(x0, middle - half), ImVec2(std::max(x0 + 1.0f, x1), middle + half), waveColor);
            }
        }
    }
    const auto fadeInX = box.min.x + clipWidth * float(double(clip.fadeIn) / clip.length);
    const auto fadeOutX = box.max.x - clipWidth * float(double(clip.fadeOut) / clip.length);
    const auto shade = ImGui::GetColorU32(ImVec4(0, 0, 0, .22f * alpha));
    if (clip.fadeIn)
        DrawFade(draw, box, box.min.x, fadeInX, clip.fadeInShape, text, shade);
    if (clip.fadeOut)
        DrawFade(draw, box, box.max.x, fadeOutX, clip.fadeOutShape, text, shade);
    if (selected || hovered) {
        const float handle = 3.5f;
        for (const float x : {std::clamp(fadeInX, box.min.x + handle, box.max.x - handle),
                              std::clamp(fadeOutX, box.min.x + handle, box.max.x - handle)})
            draw->AddRectFilled(ImVec2(x - handle, box.headerBottom - handle),
                                ImVec2(x + handle, box.headerBottom + handle), text, 1.5f);
    }
    if (box.ShowTools()) {
        const auto center = box.gain().GetCenter();
        const float angle = static_cast<float>(std::clamp(clip.gainDb, -60.0, 12.0) < 0 ?
            clip.gainDb / 60 * 2.35 : clip.gainDb / 12 * 2.35);
        const float radius = std::min(6.0f, box.tool * .3f);
        draw->AddCircle(center, radius, text, 18, 1.2f);
        draw->AddLine(center, ImVec2(center.x + std::sin(angle) * (radius - 1),
                                     center.y - std::cos(angle) * (radius - 1)), text, 1.2f);
        const auto menu = box.menu().GetCenter();
        for (int dot = -1; dot <= 1; ++dot)
            draw->AddCircleFilled(ImVec2(menu.x + dot * 3.4f, menu.y), 1.1f, text, 6);
    }
    const auto textEnd = box.ShowTools() ? box.gain().Min.x : box.max.x;
    const ImVec4 clipText(box.min.x + 4, box.min.y, textEnd - 2, box.headerBottom);
    DrawDraftLabel(draw, GetUIFontEmphasis(), box.min.x + 7, (box.min.y + box.headerBottom) * .5f,
                   text, clip.name.c_str(), &clipText);
    draw->PopClipRect();
}


// Matches the label drawn in the clip header, including the part scrolled out of view.
bool DraftClipNameCut(const DraftClip& clip, const ClipBox& box, float viewLeft, float viewRight)
{
    const float left = box.min.x + 7;
    const float width = GetUIFontEmphasis()->CalcTextSizeA(ImGui::GetFontSize(), FLT_MAX, 0.0f, clip.name.c_str()).x;
    const float right = std::min((box.ShowTools() ? box.gain().Min.x : box.max.x) - 2, viewRight);
    return left < viewLeft || left + width > right;
}

void DrawDraftTrackMenu(AppState& state, DraftWorkbench& workbench);
void DrawDraftClipMenu(AppState& state, DraftWorkbench& workbench);
void DrawDraftFadeMenu(DraftWorkbench& workbench);
void DrawDraftTrackDelete(DraftWorkbench& workbench);

void SelectDraftTrack(DraftWorkbench& workbench, std::size_t track)
{
    workbench.track = track;
    workbench.selected = 0;
    workbench.trackSelected = true;
}

void RequestDraftTrackDelete(DraftWorkbench& workbench, std::size_t track)
{
    const auto& content = workbench.editor.Content();
    if (track >= content.tracks.size())
        return;
    if (DraftBranchEnd(content, track) == track + 1 && content.tracks[track].clips.empty()) {
        if (workbench.editor.RemoveTrack(track))
            workbench.trackSelected = false;
        return;
    }
    workbench.menuTrack = track;
    workbench.requestTrackDelete = true;
}

void OpenTrackMenu(DraftWorkbench& workbench, std::size_t track)
{
    workbench.menuTrack = workbench.track = track;
    workbench.trackName = workbench.editor.Content().tracks[track].name;
    if (workbench.editor.TrackOf(workbench.selected) != track)
        SelectDraftTrack(workbench, track);
    ImGui::OpenPopup("##draft-track-actions");
}

void DrawDraftTimeline(AppState& state, DraftWorkbench& workbench, const DraftStyle& style,
                       const DraftMetrics& m, float bodyHeight)
{
    const auto& content = workbench.editor.Content();
    const auto& tracks = content.tracks;
    const auto rows = DraftVisibleTracks(content);
    const auto audible = DraftAudibleTracks(content);
    const bool nativeProject = workbench.nativeDuration > 0;
    std::vector<int> rowOf(tracks.size(), -1);
    for (std::size_t row = 0; row < rows.size(); ++row)
        rowOf[rows[row]] = static_cast<int>(row);
    const float rail = m.rail;
    const float ruler = m.header;
    const float row = m.row;
    const float line = ImGui::GetTextLineHeight();
    ImGui::PushStyleColor(ImGuiCol_ChildBg, style.lane);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##draft-timeline", ImVec2(0, bodyHeight), 0, ImGuiWindowFlags_HorizontalScrollbar);
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    // Inner size, so the unzoomed timeline fits without a scrollbar.
    const float width = ImGui::GetContentRegionAvail().x;
    const float timeWidth = std::max(130.0f, width - rail);
    const float zoomedWidth = timeWidth * workbench.zoom;
    const float height = std::max(ruler + row * (rows.size() + .58f), ImGui::GetContentRegionAvail().y);
    const auto end = nativeProject ? workbench.nativeDuration : DraftEnd(content);
    const auto span = std::max<DraftTime>(2400000, end + end / 4);
    const double scale = double(zoomedWidth - 3) / span;

    const auto start = ImGui::GetCursorScreenPos();
    const auto viewport = ImGui::GetWindowPos();
    const float frozenY = viewport.y;
    const float timeLeft = start.x + rail;
    const float clipLeft = viewport.x + rail;
    const float timeRight = timeLeft + zoomedWidth;
    const float viewRight = viewport.x + ImGui::GetWindowWidth();
    const auto toX = [&](DraftTime time) { return timeLeft + static_cast<float>(time * scale); };
    const auto mouse = ImGui::GetMousePos();
    const auto visibleRow = static_cast<std::size_t>(std::clamp(std::floor(double((mouse.y - start.y - ruler) / row)),
                                                                0.0, double(rows.size())));
    // A row past the last one stands for a new track.
    const std::size_t lane = visibleRow < rows.size() ? rows[visibleRow] : tracks.size();
    const auto rawTime = static_cast<DraftTime>(std::clamp((mouse.x - timeLeft) / scale, 0.0, double(DraftTimeLimit)));
    const auto snapDistance = static_cast<DraftTime>(6.0 / scale);
    const auto rowTop = [&](std::size_t visible) { return start.y + ruler + visible * row; };
    ImGui::SetCursorScreenPos(ImVec2(clipLeft, start.y));
    ImGui::InvisibleButton("##draft-surface", ImVec2(std::max(1.0f, timeRight - clipLeft), height));
    const auto afterCanvas = ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y);
    const bool onSurface = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
    if (ImGui::IsWindowFocused() && !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        workbench.focusedFrame = ImGui::GetFrameCount();
    auto& audio = state.audioEngine;
    const bool audition = audio.getLoadedFilePath() == workbench.auditionId &&
                          workbench.auditionRevision == workbench.editor.Revision();
    if (audition && audio.isPlaying())
        workbench.playhead = static_cast<DraftTime>(audio.getPlaybackPosition() * end);
    const bool inLane = mouse.y >= frozenY + ruler && visibleRow < rows.size();
    const DraftClip* hoveredClip = nullptr;
    ClipBox hoverBox{};
    std::optional<DraftGesture> hoverGesture;
    if (onSurface && inLane) {
        const auto& clips = tracks[lane].clips;
        for (auto item = clips.rbegin(); item != clips.rend(); ++item) {
            const auto& clip = *item;
            const auto box = GetClipBox(clip, timeLeft, scale, rowTop(visibleRow), row);
            if (!ImRect(box.min, box.max).Contains(mouse))
                continue;
            hoveredClip = &clip;
            hoverBox = box;
            hoverGesture = ClipGestureAt(clip, box, mouse, scale);
            if (nativeProject && hoverGesture && *hoverGesture != DraftGesture::Gain &&
                (!IsTrimGesture(*hoverGesture) || !workbench.nativeTrimmable.count(clip.id)))
                hoverGesture.reset();
            break;
        }
    }
    const ClipId hoveredId = hoveredClip ? hoveredClip->id : 0;
    // Copied now: an edit later in this frame can move the clip in memory.
    const std::string cutName = hoveredClip && DraftClipNameCut(*hoveredClip, hoverBox, clipLeft, viewRight)
        ? hoveredClip->name : std::string();
    if (onSurface && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        const bool rightClick = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        if (hoveredClip) {
            workbench.track = lane;
            workbench.selected = hoveredId;
            workbench.trackSelected = false;
            const auto fade = !nativeProject && rightClick ?
                FadeGestureAt(*hoveredClip, hoverBox, mouse, scale) : std::nullopt;
            if (fade) {
                workbench.menuClip = hoveredId;
                workbench.menuFadeOut = *fade == DraftGesture::FadeOut;
                ImGui::OpenPopup("##draft-fade-shape");
            } else if (!nativeProject && (rightClick || (hoverBox.ShowTools() && hoverBox.menu().Contains(mouse)))) {
                workbench.menuClip = hoveredId;
                ImGui::OpenPopup("##draft-clip-actions");
            } else if (hoverGesture) {
                workbench.gesture = DraftDrag{*hoveredClip, *hoveredClip, lane, lane, *hoverGesture, mouse.x, mouse.y, true};
            }
        } else if (!rightClick) {
            if (inLane)
                SelectDraftTrack(workbench, lane);
            workbench.playhead = std::min(rawTime, end);
            if (audition && end > 0)
                audio.seekToPosition(static_cast<float>(double(workbench.playhead) / end));
        }
    }
    if (hoveredClip && !workbench.gesture && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        // Double-clicking the gain knob returns the clip to unity gain.
        if (hoveredClip->gainDb != 0 && hoverBox.ShowTools() && hoverBox.gain().Contains(mouse)) {
            auto edit = *hoveredClip;
            edit.gainDb = 0;
            workbench.editor.Replace(edit.id, edit);
        }
    }
    if (workbench.gesture) {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
            workbench.gesture.reset();
        } else {
            const auto& pending = *workbench.gesture;
            const auto delta = static_cast<DraftTime>(std::clamp((mouse.x - pending.originX) / scale,
                                                               -double(DraftTimeLimit), double(DraftTimeLimit)));
            const auto gainDelta = (pending.originY - mouse.y) / 4;
            const bool moved = pending.action == DraftGesture::Gain ? std::abs(gainDelta) > .35f :
                std::abs(mouse.x - pending.originX) > 2 ||
                (pending.action == DraftGesture::Move && lane != pending.track);
            if (moved)
                UpdateGesture(workbench, lane, delta, snapDistance, gainDelta);
            if (pending.action == DraftGesture::Gain) {
                char gain[32];
                std::snprintf(gain, sizeof(gain), "%+.1f dB", workbench.gesture->preview.gainDb);
                aura::ui::Tooltip(gain);
            }
            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                const auto gesture = std::move(*workbench.gesture);
                workbench.gesture.reset();
                const bool canRelease = onSurface || gesture.action == DraftGesture::Gain;
                if (moved && canRelease && gesture.valid) {
                    if (gesture.action == DraftGesture::Move) {
                        if (workbench.editor.Move(gesture.original.id, gesture.destination, gesture.preview.start))
                            workbench.track = gesture.destination;
                    } else {
                        workbench.editor.Replace(gesture.original.id, gesture.preview);
                    }
                } else if (moved && canRelease) {
                    ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
                }
            }
        }
    }

    const bool trimHover = !workbench.gesture && !ImGui::IsAnyMouseDown() && !ImGui::GetDragDropPayload() &&
                           hoverGesture && IsTrimGesture(*hoverGesture);
    if (trimHover) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
        aura::ui::Tooltip(*hoverGesture == DraftGesture::Left ? L(ClipDraft_DragTrimStart) : L(ClipDraft_DragTrimEnd));
    } else if (!cutName.empty() && !workbench.gesture && !ImGui::IsAnyMouseDown() && !ImGui::GetDragDropPayload()) {
        aura::ui::Tooltip(cutName.c_str());
    } else if (workbench.gesture && IsTrimGesture(workbench.gesture->action)) {
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    }

    std::vector<AudioRecord> dropped;
    std::optional<std::size_t> dropTrack;
    DraftTime dropTime = 0;
    bool dropPreview = false;
    if (!nativeProject && mouse.x >= clipLeft && mouse.y >= frozenY + ruler && ImGui::BeginDragDropTarget()) {
        const auto* pending = ImGui::GetDragDropPayload();
        if (pending && (pending->IsDataType("AUDIO_FILES") || pending->IsDataType(kBrowserAudioPathPayload))) {
            const auto* data = ImGui::AcceptDragDropPayload(pending->DataType,
                ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect);
            std::size_t count = 0;
            if (data && data->DataSize > 0 && data->IsDataType(kBrowserAudioPathPayload)) {
                auto paths = std::string_view(static_cast<const char*>(data->Data), data->DataSize);
                if (paths.back() == '\0') {
                    count = static_cast<std::size_t>(std::count(paths.begin(), paths.end(), '\0'));
                    if (count < DraftTrackLimit && data->IsDelivery()) {
                        while (!paths.empty()) {
                            const auto endOfPath = paths.find('\0');
                            auto& record = dropped.emplace_back();
                            record.filePath.assign(paths.substr(0, endOfPath));
                            record.fileName = Utf8ToPath(record.filePath).filename().u8string();
                            paths.remove_prefix(endOfPath + 1);
                        }
                    }
                }
            } else if (data && data->DataSize > 0 && data->DataSize % sizeof(std::int64_t) == 0) {
                const auto* ids = static_cast<const std::int64_t*>(data->Data);
                count = data->DataSize / sizeof(std::int64_t);
                if (count < DraftTrackLimit && data->IsDelivery()) {
                    for (std::size_t index = 0; index < count; ++index) {
                        auto record = state.database.getFileById(ids[index]);
                        if (record.id > 0)
                            dropped.push_back(std::move(record));
                    }
                }
            }
            if (count && count < DraftTrackLimit) {
                dropPreview = true;
                dropTime = SnapDraftTime(workbench, rawTime, snapDistance);
                if (count == 1 && inLane)
                    dropTrack = lane;
                if (dropped.size() != count)
                    dropped.clear();
            }
        }
        ImGui::EndDragDropTarget();
    }

    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(ImVec2(clipLeft, frozenY + ruler), ImVec2(viewRight, start.y + height + 1), true);
    for (std::size_t visible = 0; visible <= rows.size(); ++visible) {
        const auto top = rowTop(visible);
        const bool real = visible < rows.size();
        const auto fill = dropPreview && visible == visibleRow ? style.selected :
                          !real ? style.lane : rows[visible] == workbench.track ? style.selected :
                          DraftIsFolder(content, rows[visible]) ? style.folderLane : style.lane;
        draw->AddRectFilled(ImVec2(clipLeft, top), ImVec2(viewRight, std::min(start.y + height, top + row)), fill);
        draw->AddLine(ImVec2(clipLeft, top), ImVec2(viewRight, top), style.edge);
    }
    DraftTime tick = 500000;
    while (tick * scale < 84)
        tick *= 2;
    while (tick > 62500 && tick * scale > 250)
        tick /= 2;
    const auto gridStep = std::max<DraftTime>(1, tick / 5);
    DraftTime gridTime = 0;
    if (scale > 0) {
        const double first = double(clipLeft - timeLeft) / scale;
        if (first > 0)
            gridTime = static_cast<DraftTime>(first / double(gridStep)) * gridStep;
    }
    for (DraftTime time = gridTime; time <= span; time += gridStep) {
        const auto x = std::floor(toX(time)) + .5f;
        if (x > viewRight)
            break;
        if (x >= clipLeft)
            draw->AddLine(ImVec2(x, frozenY + ruler), ImVec2(x, start.y + height), style.grid);
    }
    for (std::size_t visible = 0; visible < rows.size(); ++visible) {
        const auto index = rows[visible];
        for (const auto& clip : tracks[index].clips)
            if (!workbench.gesture || workbench.gesture->original.id != clip.id)
                DrawDraftClip(workbench, style, draw, clip, &tracks[index],
                              GetClipBox(clip, timeLeft, scale, rowTop(visible), row), true, audible[index],
                              clip.id == hoveredId);
    }
    if (trimHover)
        DrawTrimEdge(draw, hoverBox, *hoverGesture, ImGui::GetColorU32(style.selection));
    if (workbench.gesture) {
        const auto& edit = *workbench.gesture;
        const auto visible = edit.destination < tracks.size() && rowOf[edit.destination] >= 0 ?
            static_cast<std::size_t>(rowOf[edit.destination]) : rows.size();
        const auto box = GetClipBox(edit.preview, timeLeft, scale, rowTop(visible), row);
        DrawDraftClip(workbench, style, draw, edit.preview,
                      edit.destination < tracks.size() ? &tracks[edit.destination] : nullptr, box, edit.valid,
                      edit.destination >= tracks.size() || audible[edit.destination], true);
        if (IsTrimGesture(edit.action))
            DrawTrimEdge(draw, box, edit.action, ImGui::GetColorU32(edit.valid ? style.selection : style.warning));
    }
    if (dropPreview) {
        const float position = toX(dropTime);
        const float top = rowTop(visibleRow);
        draw->AddLine(ImVec2(position, top), ImVec2(position, top + row), style.playhead, 2);
    }
    draw->PopClipRect();

    // Ruler, frozen at the top.
    draw->AddRectFilled(viewport, ImVec2(viewRight, frozenY + ruler), style.panel);
    draw->PushClipRect(ImVec2(clipLeft, frozenY), ImVec2(viewRight, frozenY + ruler), true);
    const float headerCenter = frozenY + ruler * .5f;
    {
        ReadingTextScope reading;
        ImGui::PushFont(GetUIFontMono());
        float nextLabel = clipLeft;
        for (DraftTime time = 0; time <= span; time += tick / 5) {
            const auto x = std::floor(toX(time)) + .5f;
            if (x < clipLeft - 1)
                continue;
            if (x >= viewRight)
                break;
            const bool major = time % tick == 0;
            draw->AddLine(ImVec2(x, frozenY + ruler - (major ? 9 : 4)), ImVec2(x, frozenY + ruler), style.edge);
            if (!major)
                continue;
            char mark[48];
            std::snprintf(mark, sizeof(mark), "%.3f s", double(time) / DraftSecond);
            const float left = x + metrics::kGap4;
            const float right = left + ImGui::CalcTextSize(mark).x;
            if (left >= nextLabel && right <= viewRight - metrics::kGap4) {
                DrawDraftLabel(draw, ImGui::GetFont(), left, headerCenter, style.muted, mark);
                nextLabel = right + metrics::kGap12;
            }
        }
        ImGui::PopFont();
    }
    draw->PopClipRect();
    draw->AddLine(ImVec2(clipLeft, frozenY + ruler - .5f), ImVec2(viewRight, frozenY + ruler - .5f), style.edge);
    const auto play = std::floor(toX(workbench.playhead)) + .5f;
    draw->PushClipRect(ImVec2(clipLeft, frozenY), ImVec2(viewRight, start.y + height + 1), true);
    draw->AddLine(ImVec2(play, frozenY + 5), ImVec2(play, start.y + height), style.playhead, 1.2f);
    draw->AddTriangleFilled(ImVec2(play - 5, frozenY + 1), ImVec2(play + 5, frozenY + 1),
                            ImVec2(play, frozenY + 8), style.playhead);
    draw->PopClipRect();

    // Track headers, frozen at the left.
    const auto railTop = frozenY + ruler;
    draw->PushClipRect(ImVec2(viewport.x, railTop), ImVec2(clipLeft, start.y + height + 1), true);
    draw->AddRectFilled(ImVec2(viewport.x, railTop), ImVec2(clipLeft, start.y + height), style.panel);
    std::optional<std::pair<std::size_t, bool>> auditionToggle;
    std::optional<std::size_t> foldToggle;
    const float more = DraftIconWidth(kMoreIcon, aura::ui::ButtonSize::Sm);
    const ImVec2 toggleSize(std::round(m.control * .92f), std::round(m.control * .82f));
    for (std::size_t visible = 0; visible < rows.size(); ++visible) {
        const auto index = rows[visible];
        const auto y = rowTop(visible);
        if (y + row <= railTop || y >= viewport.y + bodyHeight)
            continue;
        const auto& track = tracks[index];
        const bool folder = DraftIsFolder(content, index);
        const float indent = float(std::min<int>(track.depth, 4)) * 12.0f;
        if (index == workbench.track)
            draw->AddRectFilled(ImVec2(viewport.x, y), ImVec2(clipLeft, y + row), style.selected);
        if (track.color || index == workbench.track)
            draw->AddRectFilled(ImVec2(viewport.x, y), ImVec2(viewport.x + 3, y + row),
                                ImGui::GetColorU32(track.color ? TrackTint(track, style) : style.selection));
        for (int level = 1; level <= std::min<int>(track.depth, 4); ++level) {
            const float guide = viewport.x + m.inset + 5 + (level - 1) * 12.0f;
            draw->AddLine(ImVec2(guide, y), ImVec2(guide, y + row), style.edge);
        }
        draw->AddLine(ImVec2(viewport.x, y + row), ImVec2(clipLeft, y + row), style.edge);
        if (y < railTop)
            continue;
        const auto [titleTop, titleBottom] = DraftLaneTitleBounds(y, row);
        const float titleCenter = (titleTop + titleBottom) * .5f;
        const float lead = viewport.x + m.inset + indent;
        ImGui::PushID(static_cast<int>(index));
        if (folder) {
            const auto chevron = track.collapsed ? ICON_LC_CHEVRON_RIGHT : ICON_LC_CHEVRON_DOWN;
            if (DraftTitleIcon("fold", chevron, track.collapsed ? L(ClipDraft_Unfold) : L(ClipDraft_Fold),
                               lead - metrics::kGap4, titleCenter))
                foldToggle = index;
        } else {
            char number[8];
            std::snprintf(number, sizeof(number), "%02u", unsigned(index + 1));
            DrawDraftLabel(draw, GetUIFontMono(), lead, titleCenter, style.muted, number);
        }
        const float nameX = lead + std::max(22.0f, GetUIFontMono()->CalcTextSizeA(
            ImGui::GetFontSize(), FLT_MAX, 0.0f, "00").x + metrics::kGap8);
        const float nameRight = std::max(nameX, clipLeft - more - 12);
        ImGui::PushFont(GetUIFontEmphasis());
        const ImVec2 nameSize = ImGui::CalcTextSize(track.name.c_str());
        const float nameY = DraftLabelY(GetUIFontEmphasis(), ImGui::GetFontSize(), track.name.c_str(), titleCenter);
        ImGui::PushStyleColor(ImGuiCol_Text, style.text);
        ImGui::RenderTextEllipsis(draw, ImVec2(nameX, nameY), ImVec2(nameRight, y + row), nameRight,
                                  track.name.c_str(), nullptr, &nameSize);
        ImGui::PopStyleColor();
        ImGui::PopFont();
        const bool menu = DraftTitleIcon("track-more", kMoreIcon, L(ClipDraft_TrackMenu),
                                         clipLeft - m.inset - more + metrics::kGap4, titleCenter);
        const ImRect railRow(ImVec2(viewport.x, y), ImVec2(clipLeft, y + row));
        const bool context = ImGui::IsWindowHovered() && railRow.Contains(mouse) &&
                             ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        ImGui::SetCursorScreenPos(ImVec2(lead, std::round(y + m.inset + line + 10)));
        if (DraftTrackToggle("M", track.muted, style.warning, toggleSize, L(ClipDraft_MuteTrack)))
            auditionToggle = std::make_pair(index, false);
        ImGui::SameLine(0, 6);
        if (DraftTrackToggle("S", track.solo, style.accent, toggleSize, L(ClipTracks_SoloButton)))
            auditionToggle = std::make_pair(index, true);
        ImGui::SetCursorScreenPos(railRow.Min);
        ImGui::InvisibleButton("##track-row", railRow.GetSize());
        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
            SelectDraftTrack(workbench, index);
        if (nameSize.x > nameRight - nameX && ImGui::IsItemHovered())
            aura::ui::Tooltip(track.name.c_str());
        ImGui::PopID();
        if (!nativeProject && (menu || context))
            OpenTrackMenu(workbench, index);
    }
    draw->PopClipRect();
    draw->AddLine(ImVec2(clipLeft, frozenY), ImVec2(clipLeft, start.y + height), style.edge);
    const ImRect trackHeader(viewport, ImVec2(clipLeft, railTop));
    const bool add = DrawDraftColumnTitle(style, m, trackHeader, L(ClipTracks_ColumnTrack), "new-track",
                                          ICON_LC_PLUS, L(ClipDraft_NewTrack), !nativeProject && tracks.size() < DraftTrackLimit);
    // End exactly at the canvas bottom: the item spacing below it would
    // otherwise add a scroll range the timeline does not have. Submit a
    // zero-size item so the content size still grows to the canvas bottom
    // (SetCursorScreenPos alone no longer extends the parent boundaries).
    ImGui::SetCursorScreenPos(ImVec2(afterCanvas.x, start.y + height));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));

    if (auditionToggle) {
        if (auditionToggle->second)
            workbench.editor.ToggleTrackSolo(auditionToggle->first);
        else
            workbench.editor.ToggleTrackMute(auditionToggle->first);
    }
    if (foldToggle) {
        const bool collapse = !tracks[*foldToggle].collapsed;
        if (collapse && workbench.track > *foldToggle && workbench.track < DraftBranchEnd(content, *foldToggle))
            workbench.track = *foldToggle;
        workbench.editor.SetCollapsed(*foldToggle, collapse);
    }
    if (add && workbench.editor.AddTrack(L(ClipTracks_ColumnTrack)))
        SelectDraftTrack(workbench, tracks.size() - 1);
    if (!nativeProject) {
        DrawDraftTrackMenu(state, workbench);
        DrawDraftTrackDelete(workbench);
        DrawDraftClipMenu(state, workbench);
        DrawDraftFadeMenu(workbench);
    }
    ImGui::EndChild();
    if (!dropped.empty())
        QueueDraftDrop(state, workbench, std::move(dropped), dropTime, dropTrack);
}


std::string DraftFilter()
{
    return std::string(L(ClipDraft_FileType)) + "|*.harkendraft";
}

void ToggleDraftPlayback(AppState& state, DraftWorkbench& workbench)
{
    auto& audio = state.audioEngine;
    if (audio.getLoadedFilePath() == workbench.auditionId &&
        workbench.auditionRevision == workbench.editor.Revision() && audio.isPlaying()) {
        audio.pause();
    } else if (!workbench.missing.empty()) {
        ReportDraft(state, workbench, L(ClipDraft_Missing), *workbench.missing.begin());
    } else {
        if (workbench.playhead >= DraftEnd(workbench.editor.Content()))
            workbench.playhead = 0;
        SetDraftAudition(state, workbench, true);
    }
}

std::string DraftFileStem(const std::string& title)
{
    std::string stem = title.empty() ? std::string(L(ClipDraft_Untitled)) : title;
    for (auto& letter : stem)
        if (std::strchr("<>:\"/\\|?*", letter) || static_cast<unsigned char>(letter) < 32)
            letter = '_';
    while (!stem.empty() && (stem.back() == '.' || stem.back() == ' '))
        stem.pop_back();
    return stem.empty() ? std::string("clip-package") : stem;
}

void SaveDraftFromWindow(AppState& state, DraftWorkbench& workbench)
{
    const auto chosen = Platform::SaveFileDialog(g_hwnd, L(ClipDraft_Save), DraftFilter(), {}, true,
                                                 DraftFileStem(workbench.editor.Content().title) + ".harkendraft");
    if (chosen.empty())
        return;
    auto path = Utf8ToPath(chosen);
    if (path.extension() != ".harkendraft")
        path += ".harkendraft";
    if (!SaveDraft(path, workbench.editor.Content()))
        ReportDraft(state, workbench, L(ClipDraft_SaveFailed));
    else
        workbench.status.clear();
}

void DrawDraftFileItems(AppState& state, DraftWorkbench& workbench)
{
    if (ImGui::MenuItem(L(ClipDraft_New))) {
        DraftContent blank;
        blank.title = L(ClipDraft_Untitled);
        SwitchDraft(state, workbench, std::move(blank));
    }
    if (ImGui::MenuItem(L(ClipDraft_Open))) {
        const auto path = Platform::OpenFileDialog(g_hwnd, L(ClipDraft_Open), DraftFilter());
        if (!path.empty()) {
            const auto content = LoadDraft(Utf8ToPath(path));
            if (content)
                SwitchDraft(state, workbench, *content);
            else
                ReportDraft(state, workbench, L(ClipDraft_OpenFailed));
        }
    }
    if (ImGui::MenuItem(L(ClipDraft_OpenPackage))) {
        const auto filter = std::string(L(ClipPack_FileType)) + "|*" + Extension;
        const auto path = Platform::OpenFileDialog(g_hwnd, L(ClipDraft_OpenPackage), filter);
        if (!path.empty())
            OpenPackageAsDraft(state, workbench, path);
    }
    if (ImGui::MenuItem(L(ClipDraft_Resume), nullptr, false, !workbench.editing && workbench.editor.Revision() > 0)) {
        workbench.editing = true;
        CheckMissing(workbench);
    }
    if (ImGui::MenuItem(L(ClipDraft_Save), nullptr, false, workbench.editing))
        SaveDraftFromWindow(state, workbench);
    {
#ifdef __APPLE__
        constexpr auto shortcut = "Cmd+Shift+E";
#else
        constexpr auto shortcut = "Ctrl+Shift+E";
#endif
        if (ImGui::MenuItem(L(ClipDraft_ActionExport), shortcut, false,
                            workbench.editing && DraftEnd(workbench.editor.Content()) > 0))
            workbench.requestExport = true;
    }
    const auto* browseLabel = reaper_project::AppEnabled ? L(ReaperProject_Library) : L(ClipDraft_ViewPackage);
    if (ImGui::MenuItem(browseLabel, nullptr, !workbench.editing, workbench.editing)) {
        if (state.audioEngine.getLoadedFilePath() == workbench.auditionId)
            state.audioEngine.stop();
        workbench.editing = false;
        workbench.gesture.reset();
        // Stay on the read-only view even though the package is still selected.
        workbench.viewerPackage = SelectedPackage(state).path;
    }
}

std::uint32_t DraftExportRate(const DraftWorkbench& workbench)
{
    return workbench.useSourceRate ? 0u : 48000u;
}

void StartDraftExport(AppState& state, DraftWorkbench& workbench)
{
    CheckMissing(workbench);
    if (!workbench.missing.empty()) {
        ReportDraft(state, workbench, L(ClipDraft_Missing), *workbench.missing.begin());
        return;
    }
    const auto filter = std::string(L(ClipPack_FileType)) + " (*" + Extension + ")|*" + Extension;
    auto path = Platform::SaveFileDialog(g_hwnd, L(ClipPack_SaveTitle), filter,
                                         state.settings.defaultExportPath, false,
                                         DraftFileStem(workbench.exportName) + Extension);
    if (path.empty())
        return;
    if (!IsPackagePath(std::string_view(path)))
        path += Extension;
    auto content = workbench.editor.Content();
    content.title = workbench.exportName;
    workbench.exportingRevision = workbench.editor.Revision();
    workbench.exportingRate = DraftExportRate(workbench);
    workbench.exportingPath = path;
    workbench.cancel = std::make_shared<std::atomic<bool>>(false);
    workbench.status = L(ClipDraft_Exporting);
    workbench.exportJob = std::async(std::launch::async,
        [destination = Utf8ToPath(path), content = std::move(content), cancel = workbench.cancel,
         rate = workbench.exportingRate] {
            try {
                return PackDraft(destination, content, [cancel] { return cancel->load(); }, rate);
            } catch (...) {
                return PackOutcome{PackResult::WriteFailed, {}};
            }
        });
}

void PollDraftExport(AppState& state, DraftWorkbench& workbench)
{
    if (!workbench.exportJob.valid() ||
        workbench.exportJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    const auto result = workbench.exportJob.get();
    switch (result.result) {
    case PackResult::Ok:
        workbench.outputRevision = workbench.exportingRevision;
        workbench.outputRate = workbench.exportingRate;
        workbench.writtenPath = workbench.exportingPath;
        workbench.status.clear();
        break;
    case PackResult::Cancelled:
        workbench.status.clear();
        break;
    case PackResult::DestinationExists:
        ReportDraft(state, workbench, L(ClipDraft_NoOverwrite));
        break;
    case PackResult::DecodeFailed:
        ReportDraft(state, workbench, L(ClipDraft_InvalidSource), result.detail);
        break;
    case PackResult::TooLong:
        ReportDraft(state, workbench, L(ClipDraft_TooLong), result.detail);
        break;
    default:
        ReportDraft(state, workbench, L(ClipPack_Failed));
        break;
    }
}

// The package name becomes a file name, so it must be usable as one.
const char* ExportNameProblem(const std::string& name)
{
    if (name.empty() || std::all_of(name.begin(), name.end(), [](char letter) { return letter == ' '; }))
        return L(ClipDraft_NameEmpty);
    if (name.size() > 240 || name.back() == '.' ||
        std::any_of(name.begin(), name.end(), [](char letter) {
            return std::strchr("<>:\"/\\|?*", letter) || static_cast<unsigned char>(letter) < 32;
        }))
        return L(ClipDraft_NameInvalid);
    return nullptr;
}

#if defined(_WIN32) || defined(__APPLE__)
void UpdateReaperMedia(DraftWorkbench& workbench, bool enabled)
{
    const auto key = std::make_pair(workbench.editor.Revision(), DraftExportRate(workbench));
    if (!enabled || workbench.reaperMediaKey != key) {
        if (workbench.cancelReaperMedia)
            workbench.cancelReaperMedia->store(true);
        workbench.reaperMedia.reset();
        workbench.reaperMediaKey.reset();
    }
    if (workbench.reaperMediaJob.valid()) {
        if (workbench.reaperMediaJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return;
        auto result = workbench.reaperMediaJob.get();
        workbench.cancelReaperMedia.reset();
        if (workbench.reaperMediaKey == key)
            workbench.reaperMedia = std::move(result);
    }
    if (!enabled || workbench.reaperMedia)
        return;
    workbench.reaperMediaKey = key;
    workbench.cancelReaperMedia = std::make_shared<std::atomic<bool>>(false);
    workbench.reaperMediaJob = std::async(std::launch::async,
        [content = workbench.editor.Content(), rate = key.second, stop = workbench.cancelReaperMedia]() mutable {
            try {
                if (auto transfer = NewWaveDirectory()) {
                    const auto result = PrepareReaperMedia(content, transfer->directory, transfer->media,
                                                          [stop] { return stop->load(); }, rate);
                    if (result.result == PackResult::Ok) {
                        transfer->file = transfer->directory / "arrangement.harkenreaper";
                        return DraftWorkbench::ReaperMedia{std::move(content), std::move(transfer), result};
                    }
                    return DraftWorkbench::ReaperMedia{{}, {}, result};
                }
            } catch (...) {
            }
            return DraftWorkbench::ReaperMedia{{}, {}, {PackResult::WriteFailed, {}}};
        });
}
#endif

// The package file written to disk, with the actions that belong to it. Both
// targets show the same row so the exported result reads the same everywhere.
void DrawWrittenPackage(DraftWorkbench& workbench, bool dragToNuendo)
{
    if (workbench.outputRevision != workbench.editor.Revision() ||
        workbench.outputRate != DraftExportRate(workbench) || workbench.writtenPath.empty() ||
        workbench.exportJob.valid())
        return;
    std::error_code error;
    const bool exists = Platform::FileSystem::IsRegularFile(Utf8ToPath(workbench.writtenPath), error);
    ImGui::TextUnformatted(FileNameOf(workbench.writtenPath));
    if (dragToNuendo) {
        DraftButton(L(ClipDraft_DragNuendo), ICON_LC_UPLOAD, false, exists);
        if (exists && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
            StartClipPackageDrag(workbench.writtenPath);
        ImGui::SameLine();
    }
    if (DraftButton(L(ClipDraft_Reveal), ICON_LC_FOLDER_OPEN, false, exists))
        Platform::OpenInFileManager(workbench.writtenPath);
}

void DrawDraftExport(AppState& state, DraftWorkbench& workbench)
{
    ReadingTextScope reading;
    const char* title = L(ClipDraft_ExportTitle);
    if (workbench.requestExport) {
        workbench.requestExport = false;
        workbench.exportName = workbench.editor.Content().title;
        ImGui::OpenPopup(title);
    }
    const float width = std::clamp(25.0f * ImGui::GetTextLineHeight(), 460.0f, 840.0f);
    ImGui::SetNextWindowSize(ImVec2(std::min(width, ImGui::GetWindowViewport()->WorkSize.x - 2 * metrics::kGap8), 0),
                             ImGuiCond_Always);
    if (!aura::ui::BeginAlertDialog(title, title)) {
#if defined(_WIN32) || defined(__APPLE__)
        UpdateReaperMedia(workbench, false);
#endif
        return;
    }
    const auto& content = workbench.editor.Content();
    const float labelWidth = std::max({ImGui::CalcTextSize(L(ClipDraft_PackageName)).x,
                                       ImGui::CalcTextSize(L(ClipDraft_ExportTarget)).x,
                                       ImGui::CalcTextSize(L(ClipDraft_SampleRate)).x}) + 32;
    const char* problem = ExportNameProblem(workbench.exportName);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(L(ClipDraft_PackageName));
    ImGui::SameLine(labelWidth);
    aura::ui::TextInputOptions name;
    name.maxLength = 240;
    name.errorText = problem && !workbench.exportName.empty() ? problem : nullptr;
    aura::ui::TextInput("##draft-export-name", &workbench.exportName, name);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(L(ClipDraft_ExportTarget));
    ImGui::SameLine(labelWidth);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##draft-target", workbench.reaperTarget ? L(ClipDraft_TargetReaper) : L(ClipDraft_TargetNuendo))) {
#if defined(_WIN32) || defined(__APPLE__)
        if (ImGui::Selectable(L(ClipDraft_TargetReaper), workbench.reaperTarget))
            workbench.reaperTarget = true;
#endif
        if (ImGui::Selectable(L(ClipDraft_TargetNuendo), !workbench.reaperTarget))
            workbench.reaperTarget = false;
        ImGui::EndCombo();
    }
#if !defined(_WIN32) && !defined(__APPLE__)
    workbench.reaperTarget = false;
#endif
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(L(ClipDraft_SampleRate));
    ImGui::SameLine(labelWidth);
    ImGui::SetNextItemWidth(-1);
    if (ImGui::BeginCombo("##draft-sample-rate", workbench.useSourceRate ? L(ClipDraft_SourceRate) : L(ClipDraft_Rate48k))) {
        if (ImGui::Selectable(L(ClipDraft_Rate48k), !workbench.useSourceRate))
            workbench.useSourceRate = false;
        if (ImGui::Selectable(L(ClipDraft_SourceRate), workbench.useSourceRate))
            workbench.useSourceRate = true;
        ImGui::EndCombo();
    }
    ImGui::Separator();
    const bool hasAudio = DraftEnd(content) > 0 && workbench.missing.empty() && !problem;
#if defined(_WIN32) || defined(__APPLE__)
    UpdateReaperMedia(workbench, workbench.reaperTarget && DraftEnd(content) > 0 && workbench.missing.empty());
#endif
    if (!workbench.missing.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(ImGuiCol_PlotHistogramHovered));
        ImGui::TextWrapped("%s: %s", L(ClipDraft_Missing),
                           FileNameOf(*workbench.missing.begin()));
        ImGui::PopStyleColor();
    }
    if (workbench.reaperTarget) {
#ifdef __APPLE__
        if (DraftButton(L(Main_InstallReaperBridge))) {
            const auto result = InstallMacReaperClipDrop();
            const auto* message = result == MacReaperClipDropInstall::Installed ? L(ClipDraft_ReaperInstallDone)
                : result == MacReaperClipDropInstall::ReaperRunning ? L(ClipDraft_ReaperInstallClose)
                : L(ClipDraft_ReaperInstallFailed);
            ReportDraft(state, workbench, message);
        }
#endif
#if defined(_WIN32) || defined(__APPLE__)
        auto* media = workbench.reaperMedia ? &*workbench.reaperMedia : nullptr;
        const bool ready = hasAudio && media && media->transfer;
        DraftButton(L(ClipDraft_DragReaper), ICON_LC_UPLOAD, false, ready, L(ClipDraft_ReaperDropHint),
                    aura::ui::ButtonVariant::PrimaryTransfer);
        if (ready && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            const auto transfer = media->transfer;
            media->content.title = workbench.exportName;
            if (SaveDraft(transfer->file, media->content))
                StartClipPackageDrag(transfer->file.u8string(), true, transfer);
            else
                ReportDraft(state, workbench, L(ClipDraft_SaveFailed));
        }
        ImGui::SameLine();
        if (workbench.exportJob.valid()) {
            if (DraftButton(L(ClipDraft_CancelExport)))
                workbench.cancel->store(true);
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(L(ClipDraft_Exporting));
        } else if (DraftButton(L(ClipDraft_ExportPackage), ICON_LC_DOWNLOAD, false, hasAudio, nullptr,
                               aura::ui::ButtonVariant::Secondary)) {
            StartDraftExport(state, workbench);
        }
        if (hasAudio && !media)
            ImGui::TextUnformatted(L(ClipDraft_Exporting));
        if (hasAudio && media && !media->transfer) {
            const auto result = media->outcome.result;
            const char* reason = result == PackResult::DecodeFailed ? L(ClipDraft_InvalidSource) :
                                 result == PackResult::TooLong ? L(ClipDraft_TooLong) : L(ClipPack_Failed);
            ImGui::TextWrapped("%s%s%s", reason, media->outcome.detail.empty() ? "" : ": ",
                               media->outcome.detail.c_str());
        }
        DrawWrittenPackage(workbench, false);
#endif
    } else {
        if (workbench.exportJob.valid()) {
            if (DraftButton(L(ClipDraft_CancelExport)))
                workbench.cancel->store(true);
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(L(ClipDraft_Exporting));
        } else if (DraftButton(L(ClipDraft_ExportNuendo), ICON_LC_DOWNLOAD, false, hasAudio, nullptr,
                               aura::ui::ButtonVariant::PrimaryTransfer)) {
            StartDraftExport(state, workbench);
        }
        DrawWrittenPackage(workbench, true);
    }
    aura::ui::EndAlertDialog();
}

void DraftFollowEdit(AppState& state, DraftWorkbench& workbench, std::uint64_t previous)
{
    if (previous == workbench.editor.Revision())
        return;
    workbench.playhead = std::min(workbench.playhead, DraftEnd(workbench.editor.Content()));
    const auto count = workbench.editor.Content().tracks.size();
    if (const auto track = workbench.editor.TrackOf(workbench.selected)) {
        workbench.track = *track;
    } else {
        workbench.selected = 0;
        workbench.track = count ? std::min(workbench.track, count - 1) : 0;
        if (!count)
            workbench.trackSelected = false;
    }
    if (state.audioEngine.getLoadedFilePath() == workbench.auditionId ||
        (state.audioEngine.isLoadFilePending() && workbench.auditionRevision == previous))
        SetDraftAudition(state, workbench, state.audioEngine.isPlaying());
    CheckMissing(workbench);
}

bool EditDraftNumber(const char* label, double& value, const char* format)
{
    char text[64]{};
    std::snprintf(text, sizeof(text), format, value);
    if (!ImGui::InputText(label, text, sizeof(text), ImGuiInputTextFlags_EnterReturnsTrue |
                          ImGuiInputTextFlags_AutoSelectAll | ImGuiInputTextFlags_CharsScientific))
        return false;
    std::istringstream input(text);
    input.imbue(std::locale::classic());
    if (!(input >> value) || !input.eof())
        value = -std::numeric_limits<double>::infinity();
    return true;
}

// A small drawing of the curve beside its name: rising for a fade-in,
// falling for a fade-out, the same curve the clip draws.
void DrawShapeIcon(ImDrawList* draw, ImVec2 min, ImVec2 max, FadeShape shape, bool fadeOut)
{
    constexpr int kSteps = 20;
    ImVec2 points[kSteps + 1];
    for (int step = 0; step <= kSteps; ++step) {
        const float t = float(step) / float(kSteps);
        const float level = float(DraftFadeCurve(shape, fadeOut ? 1.0f - t : t));
        points[step] = ImVec2(ImLerp(min.x, max.x, t), ImLerp(max.y, min.y, level));
    }
    draw->AddLine(ImVec2(min.x, max.y + .5f), ImVec2(max.x, max.y + .5f), ImGui::GetColorU32(ImGuiCol_TextDisabled));
    draw->AddPolyline(points, kSteps + 1, ImGui::GetColorU32(ImGuiCol_Text), ImDrawFlags_None, 1.6f);
}

bool DrawShapeChoices(FadeShape current, FadeShape& chosen, bool fadeOut)
{
    bool picked = false;
    const float icon = std::round(ImGui::GetFontSize() * 1.8f);
    const float space = std::max(1.0f, ImGui::CalcTextSize(" ").x);
    const std::string indent(static_cast<std::size_t>(std::ceil((icon + 10) / space)), ' ');
    for (const auto shape : FadeShapes) {
        const std::string label = indent + FadeShapeLabel(shape) + "##" + FadeShapeKey(shape);
        if (ImGui::MenuItem(label.c_str(), nullptr, shape == current)) {
            chosen = shape;
            picked = true;
        }
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        const float inset = std::round(std::max(3.0f, (high.y - low.y) * .22f));
        DrawShapeIcon(ImGui::GetWindowDrawList(), ImVec2(low.x + 2, low.y + inset),
                      ImVec2(low.x + 2 + icon, high.y - inset), shape, fadeOut);
    }
    return picked;
}

void SetClipShape(DraftWorkbench& workbench, ClipId id, bool fadeOut, FadeShape shape)
{
    const auto* found = workbench.editor.Find(id);
    if (!found)
        return;
    auto clip = *found;
    (fadeOut ? clip.fadeOutShape : clip.fadeInShape) = shape;
    workbench.editor.Replace(id, clip);
}

void DrawDraftInspector(AppState& state, DraftWorkbench& workbench, const DraftStyle& style, const DraftMetrics& m)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const ImRect header(origin, ImVec2(origin.x + width, origin.y + m.header));
    if (DrawDraftColumnTitle(style, m, header, L(ClipDraft_Parameters), "inspector-close",
                             ICON_LC_X, L(ClipDraft_Parameters)))
        workbench.inspectorOpen = false;
    ImGui::SetCursorScreenPos(ImVec2(origin.x + m.inset, origin.y + m.header + metrics::kGap8));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6, 5));
    ImGui::BeginGroup();
    ImGui::PushItemWidth(width - 2 * m.inset);
    const auto* clip = workbench.editor.Find(workbench.selected);
    if (!clip) {
        ImGui::PushStyleColor(ImGuiCol_Text, style.muted);
        ImGui::TextUnformatted(L(ClipDraft_NoClip));
        ImGui::PopStyleColor();
    } else {
        ImGui::PushID(std::to_string(clip->id).c_str());
        const auto current = *clip;
        ImGui::PushTextWrapPos(origin.x + width - m.inset);
        ImGui::TextUnformatted(current.name.c_str());
        ImGui::PopTextWrapPos();
        const auto editTime = [&](LStr key, const char* id, DraftTime DraftClip::*field) {
            double seconds = double(current.*field) / DraftSecond;
            ImGui::PushStyleColor(ImGuiCol_Text, style.muted);
            ImGui::TextUnformatted(GetLocalizedString(key));
            ImGui::PopStyleColor();
            if (EditDraftNumber(id, seconds, "%.3f")) {
                auto edit = *workbench.editor.Find(current.id);
                edit.*field = !std::isfinite(seconds) || seconds < 0 || seconds > double(DraftTimeLimit) / DraftSecond ?
                    -1 : SecondsToDraft(seconds);
                if (!workbench.editor.Replace(current.id, edit))
                    ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
            }
        };
        const auto editShape = [&](LStr key, const char* id, bool fadeOut) {
            ImGui::PushStyleColor(ImGuiCol_Text, style.muted);
            ImGui::TextUnformatted(GetLocalizedString(key));
            ImGui::PopStyleColor();
            const auto shape = fadeOut ? current.fadeOutShape : current.fadeInShape;
            if (ImGui::BeginCombo(id, FadeShapeLabel(shape))) {
                FadeShape chosen = shape;
                if (DrawShapeChoices(shape, chosen, fadeOut) && chosen != shape)
                    SetClipShape(workbench, current.id, fadeOut, chosen);
                ImGui::EndCombo();
            }
        };
        editTime(LStr::ClipDraft_TimelineIn, "##timeline-in", &DraftClip::start);
        editTime(LStr::ClipDraft_SourceIn, "##source-in", &DraftClip::sourceIn);
        editTime(LStr::ClipDraft_Duration, "##duration", &DraftClip::length);
        editTime(LStr::ClipDraft_FadeIn, "##fade-in", &DraftClip::fadeIn);
        editShape(LStr::ClipDraft_FadeInShape, "##fade-in-shape", false);
        editTime(LStr::ClipDraft_FadeOut, "##fade-out", &DraftClip::fadeOut);
        editShape(LStr::ClipDraft_FadeOutShape, "##fade-out-shape", true);
        double gain = current.gainDb;
        ImGui::PushStyleColor(ImGuiCol_Text, style.muted);
        ImGui::TextUnformatted(L(ClipDraft_Gain));
        ImGui::PopStyleColor();
        if (EditDraftNumber("##gain", gain, "%.1f")) {
            auto edit = *workbench.editor.Find(current.id);
            edit.gainDb = std::isfinite(gain) ? gain : 1000;
            if (edit.gainDb < -60 || edit.gainDb > 12 || !workbench.editor.Replace(current.id, edit))
                ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
        }
        if (workbench.missing.count(current.path) && DraftButton(L(ClipDraft_Relink))) {
            const auto path = Platform::OpenFileDialog(g_hwnd, L(ClipDraft_Relink));
            if (!path.empty()) {
                const auto file = Utf8ToPath(path);
                if (!workbench.editor.Relink(current.path, {path, file.stem().u8string(), ProbeDraftSource(file)}))
                    ReportDraft(state, workbench, L(ClipDraft_InvalidSource), path);
                else
                    ForgetDraftWaveform(workbench, current.path);
            }
        }
        ImGui::PopID();
    }
    ImGui::PopItemWidth();
    ImGui::EndGroup();
    ImGui::PopStyleVar();
}

enum class DraftAction { Rewind, Play, Stop, Undo, Redo, Split, TrimLeft, TrimRight, FadeIn, FadeOut,
                         Cut, Copy, Paste, Delete, Left, Right, ZoomOut, ZoomIn, Export };

struct DraftBinding {
    DraftAction action;
    LStr label;
    ImGuiKeyChord key;
    ImGuiKeyChord single;
    const char* display;
    const char* singleDisplay;
};

#ifdef __APPLE__
constexpr ImGuiKeyChord kDraftPrimary = ImGuiMod_Super;
#define DRAFT_MOD "Cmd+"
#else
constexpr ImGuiKeyChord kDraftPrimary = ImGuiMod_Ctrl;
#define DRAFT_MOD "Ctrl+"
#endif
constexpr DraftBinding kDraftBindings[] = {
    {DraftAction::Rewind, LStr::ClipDraft_Rewind, ImGuiKey_Enter, 0, "Enter", nullptr},
    {DraftAction::Play, LStr::ClipDraft_Play, ImGuiKey_Space, 0, "Space", nullptr},
    {DraftAction::Stop, LStr::ClipDraft_Stop, 0, 0, nullptr, nullptr},
    {DraftAction::Undo, LStr::ClipDraft_Undo, kDraftPrimary | ImGuiKey_Z, ImGuiKey_Z, DRAFT_MOD "Z", "Z"},
    {DraftAction::Redo, LStr::ClipDraft_Redo, kDraftPrimary | ImGuiMod_Shift | ImGuiKey_Z,
        ImGuiMod_Shift | ImGuiKey_Z, DRAFT_MOD "Shift+Z", "Shift+Z"},
    {DraftAction::Split, LStr::ClipDraft_Split, kDraftPrimary | ImGuiKey_E, ImGuiKey_B, DRAFT_MOD "E", "B"},
    {DraftAction::TrimLeft, LStr::ClipDraft_TrimLeft, 0, ImGuiKey_A, nullptr, "A"},
    {DraftAction::TrimRight, LStr::ClipDraft_TrimRight, 0, ImGuiKey_S, nullptr, "S"},
    {DraftAction::FadeIn, LStr::ClipDraft_FadeTo, 0, ImGuiKey_D, nullptr, "D"},
    {DraftAction::FadeOut, LStr::ClipDraft_FadeFrom, 0, ImGuiKey_G, nullptr, "G"},
    {DraftAction::Cut, LStr::ClipDraft_CutClip, kDraftPrimary | ImGuiKey_X, ImGuiKey_X, DRAFT_MOD "X", "X"},
    {DraftAction::Copy, LStr::ClipDraft_CopyClip, kDraftPrimary | ImGuiKey_C, ImGuiKey_C, DRAFT_MOD "C", "C"},
    {DraftAction::Paste, LStr::ClipDraft_PasteClip, kDraftPrimary | ImGuiKey_V, ImGuiKey_V, DRAFT_MOD "V", "V"},
    {DraftAction::Delete, LStr::ClipDraft_DeleteClip, ImGuiKey_Delete, 0, "Delete", nullptr},
    {DraftAction::Left, LStr::ClipDraft_NudgeLeft, ImGuiKey_LeftArrow, ImGuiKey_Comma, u8"←", ","},
    {DraftAction::Right, LStr::ClipDraft_NudgeRight, ImGuiKey_RightArrow, ImGuiKey_Period, u8"→", "."},
    {DraftAction::ZoomOut, LStr::ClipDraft_ZoomOut, 0, ImGuiKey_R, nullptr, "R"},
    {DraftAction::ZoomIn, LStr::ClipDraft_ZoomIn, 0, ImGuiKey_T, nullptr, "T"},
    {DraftAction::Export, LStr::ClipDraft_ActionExport, kDraftPrimary | ImGuiMod_Shift | ImGuiKey_E, 0,
        DRAFT_MOD "Shift+E", nullptr}
};
#undef DRAFT_MOD

const DraftBinding& DraftBindingFor(DraftAction action)
{
    return kDraftBindings[static_cast<std::size_t>(action)];
}

std::string BindingText(const DraftBinding& binding)
{
    // Two ways to run one action: the usual chord, and the timeline's
    // single-key editing mode. Name the second one instead of printing a
    // cryptic "A–Z" range next to the chord.
    std::string text = binding.display ? binding.display : "";
    if (binding.singleDisplay) {
        const std::string single = std::string(L(ClipDraft_SingleKey)) + " " + binding.singleDisplay;
        text = text.empty() ? single : text + u8" · " + single;
    }
    return text;
}

bool CanRunDraftAction(const DraftWorkbench& workbench, DraftAction action)
{
    const auto* clip = workbench.editor.Find(workbench.selected);
    switch (action) {
    case DraftAction::Undo: return workbench.editor.CanUndo();
    case DraftAction::Redo: return workbench.editor.CanRedo();
    case DraftAction::Split: return workbench.editor.CanSplit(workbench.selected, workbench.playhead);
    case DraftAction::TrimLeft:
    case DraftAction::TrimRight:
    case DraftAction::FadeIn:
    case DraftAction::FadeOut:
        return clip && workbench.playhead > clip->start && workbench.playhead < clip->start + clip->length;
    case DraftAction::Paste: return workbench.clipboard && workbench.track < workbench.editor.Content().tracks.size();
    case DraftAction::ZoomOut: return workbench.zoom > 1;
    case DraftAction::ZoomIn: return workbench.zoom < 12;
    case DraftAction::Export: return DraftEnd(workbench.editor.Content()) > 0;
    case DraftAction::Rewind:
    case DraftAction::Play:
    case DraftAction::Stop: return DraftEnd(workbench.editor.Content()) > 0;
    default: return clip != nullptr;
    }
}

void RunDraftAction(AppState& state, DraftWorkbench& workbench, DraftAction action)
{
    if (!CanRunDraftAction(workbench, action))
        return;
    auto& editor = workbench.editor;
    const auto selected = workbench.selected;
    auto& audio = state.audioEngine;
    switch (action) {
    case DraftAction::Rewind:
    case DraftAction::Stop:
        workbench.playhead = 0;
        if (action == DraftAction::Stop) {
            // A draft audition may still be decoding in the background; dropping
            // the pending auto-play keeps Stop silent once it finishes.
            audio.cancelPendingAutoplay();
            if (audio.getLoadedFilePath() == workbench.auditionId)
                audio.stop();
        } else if (audio.getLoadedFilePath() == workbench.auditionId) {
            audio.seekToPosition(0);
        }
        return;
    case DraftAction::Play: ToggleDraftPlayback(state, workbench); return;
    case DraftAction::Undo: editor.Undo(); return;
    case DraftAction::Redo: editor.Redo(); return;
    case DraftAction::Split: editor.Split(selected, workbench.playhead); return;
    case DraftAction::Copy: workbench.clipboard = *editor.Find(selected); return;
    case DraftAction::Cut:
        workbench.clipboard = *editor.Find(selected);
        editor.Remove(selected);
        return;
    case DraftAction::Delete: editor.Remove(selected); return;
    case DraftAction::ZoomOut: workbench.zoom = std::max(1.0f, workbench.zoom / 1.25f); return;
    case DraftAction::ZoomIn: workbench.zoom = std::min(12.0f, workbench.zoom * 1.25f); return;
    case DraftAction::Export: workbench.requestExport = true; return;
    default: break;
    }
    if (action == DraftAction::Paste) {
        if (!editor.Paste(*workbench.clipboard, workbench.track, workbench.playhead))
            ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
        return;
    }
    auto clip = *editor.Find(selected);
    if (action == DraftAction::Left || action == DraftAction::Right) {
        const auto step = DraftTime{workbench.snap ? 100000 : 1000};
        if (!editor.Move(selected, *editor.TrackOf(selected),
                         std::max<DraftTime>(0, clip.start + (action == DraftAction::Left ? -step : step))))
            ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
        return;
    }
    const auto before = workbench.playhead - clip.start;
    const auto after = clip.length - before;
    if (action == DraftAction::TrimLeft) {
        clip.start += before;
        clip.sourceIn += before;
        clip.length = after;
    } else if (action == DraftAction::TrimRight) {
        clip.length = before;
    } else if (action == DraftAction::FadeIn) {
        clip.fadeIn = before;
        clip.fadeOut = std::min(clip.fadeOut, after);
    } else if (action == DraftAction::FadeOut) {
        clip.fadeOut = after;
        clip.fadeIn = std::min(clip.fadeIn, before);
    }
    if (action == DraftAction::TrimLeft || action == DraftAction::TrimRight) {
        clip.fadeIn = std::min(clip.fadeIn, clip.length);
        clip.fadeOut = std::min(clip.fadeOut, clip.length - clip.fadeIn);
    }
    if (!editor.Replace(selected, clip))
        ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
}

void DrawDraftActionMenu(AppState& state, DraftWorkbench& workbench, DraftAction action)
{
    const auto& binding = DraftBindingFor(action);
    const auto shortcut = BindingText(binding);
    if (ImGui::MenuItem(GetLocalizedString(binding.label), shortcut.empty() ? u8"—" : shortcut.c_str(),
                        false, CanRunDraftAction(workbench, action)))
        RunDraftAction(state, workbench, action);
}

void DrawDraftClipMenu(AppState& state, DraftWorkbench& workbench)
{
    MenuTextScope menuFont;
    if (!ImGui::BeginPopup("##draft-clip-actions"))
        return;
    if (const auto* clip = workbench.editor.Find(workbench.menuClip)) {
        const auto id = clip->id;
        const auto inShape = clip->fadeInShape, outShape = clip->fadeOutShape;
        DrawDraftActionMenu(state, workbench, DraftAction::Split);
        ImGui::Separator();
        FadeShape chosen{};
        if (ImGui::BeginMenu(L(ClipDraft_FadeInShape))) {
            if (DrawShapeChoices(inShape, chosen, false))
                SetClipShape(workbench, id, false, chosen);
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu(L(ClipDraft_FadeOutShape))) {
            if (DrawShapeChoices(outShape, chosen, true))
                SetClipShape(workbench, id, true, chosen);
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem(L(ClipDraft_Parameters)))
            workbench.inspectorOpen = true;
        ImGui::Separator();
        DrawDraftActionMenu(state, workbench, DraftAction::Delete);
    }
    ImGui::EndPopup();
}

void DrawDraftFadeMenu(DraftWorkbench& workbench)
{
    MenuTextScope menuFont;
    if (!ImGui::BeginPopup("##draft-fade-shape"))
        return;
    if (const auto* clip = workbench.editor.Find(workbench.menuClip)) {
        ImGui::TextDisabled("%s", workbench.menuFadeOut ? L(ClipDraft_FadeOutShape) : L(ClipDraft_FadeInShape));
        FadeShape chosen{};
        if (DrawShapeChoices(workbench.menuFadeOut ? clip->fadeOutShape : clip->fadeInShape, chosen,
                             workbench.menuFadeOut))
            SetClipShape(workbench, clip->id, workbench.menuFadeOut, chosen);
    }
    ImGui::EndPopup();
}

int BranchClips(const DraftContent& content, std::size_t track)
{
    int clips = 0;
    for (auto index = track; index < DraftBranchEnd(content, track); ++index)
        clips += static_cast<int>(content.tracks[index].clips.size());
    return clips;
}

void DrawDraftTrackMenu(AppState& state, DraftWorkbench& workbench)
{
    MenuTextScope menuFont;
    ImGui::SetNextWindowSizeConstraints(ImVec2(232, 0), ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::BeginPopup("##draft-track-actions"))
        return;
    const auto index = workbench.menuTrack;
    const auto& content = workbench.editor.Content();
    const auto& tracks = content.tracks;
    if (index < tracks.size()) {
        ImGui::TextDisabled("%s", L(ClipDraft_TrackName));
        aura::ui::TextInputOptions field;
        field.maxLength = 1024;
        field.inputFlags = ImGuiInputTextFlags_EnterReturnsTrue;
        if (aura::ui::TextInput("##draft-track-name", &workbench.trackName, field) &&
            !workbench.trackName.empty() && workbench.trackName != tracks[index].name &&
            !workbench.editor.Rename(index, workbench.trackName))
            ReportDraft(state, workbench, L(ClipDraft_InvalidEdit));
        if (ImGui::IsItemDeactivatedAfterEdit() && !workbench.trackName.empty() &&
            workbench.trackName != tracks[index].name)
            workbench.editor.Rename(index, workbench.trackName);
        ImGui::TextDisabled("%s", L(ClipDraft_TrackColor));
        // Same swatches as the web preview the colours were chosen in.
        constexpr std::uint32_t colors[] = {0, 0xd49b54, 0x5bb6a5, 0x75a4dc, 0xa18ddd, 0xd47a98, 0x86ad69};
        for (const auto color : colors) {
            ImGui::PushID(static_cast<int>(color));
            const auto fill = color ? IM_COL32((color >> 16) & 255, (color >> 8) & 255, color & 255, 255) :
                                      ImGui::GetColorU32(ImGuiCol_Button);
            if (ImGui::ColorButton("##track-color", ImGui::ColorConvertU32ToFloat4(fill),
                                   ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(24, 20)))
                workbench.editor.SetTrackColor(index, color);
            if (tracks[index].color == color) {
                const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddRect(ImVec2(low.x - 2, low.y - 2), ImVec2(high.x + 2, high.y + 2),
                                                    ImGui::GetColorU32(ImGuiCol_Text), 3);
            }
            ImGui::PopID();
            if (color != colors[std::size(colors) - 1])
                ImGui::SameLine(0, 6);
        }
        ImGui::Separator();
        if (ImGui::MenuItem(L(ClipDraft_WrapTrack), nullptr, false, tracks.size() < DraftTrackLimit))
            if (workbench.editor.WrapTrack(index, L(ClipDraft_Group)))
                workbench.track = index;
        if (ImGui::MenuItem(L(ClipDraft_AddChild), nullptr, false,
                            tracks.size() < DraftTrackLimit && tracks[index].depth < DraftDepthLimit))
            if (workbench.editor.AddChildTrack(index, L(ClipTracks_ColumnTrack)))
                workbench.track = DraftBranchEnd(workbench.editor.Content(), index) - 1;
        if (ImGui::BeginMenu(L(ClipDraft_MoveInto))) {
            const auto parent = DraftParent(content, index);
            const auto branchEnd = DraftBranchEnd(content, index);
            if (ImGui::MenuItem(L(ClipDraft_TopLevel), nullptr, !parent, parent.has_value()))
                workbench.editor.MoveTrackInto(index, std::nullopt);
            for (std::size_t candidate = 0; candidate < tracks.size(); ++candidate) {
                if ((candidate >= index && candidate < branchEnd) || tracks[candidate].depth >= DraftDepthLimit)
                    continue;
                std::string label(static_cast<std::size_t>(tracks[candidate].depth) * 2, ' ');
                label += tracks[candidate].name + "##into" + std::to_string(candidate);
                if (ImGui::MenuItem(label.c_str(), nullptr, parent == candidate, parent != candidate))
                    workbench.editor.MoveTrackInto(index, candidate);
            }
            ImGui::EndMenu();
        }
        ImGui::Separator();
        if (ImGui::MenuItem(L(ClipDraft_MoveTrackUp), nullptr, false, workbench.editor.CanMoveTrack(index, true)))
            workbench.editor.MoveTrack(index, true);
        if (ImGui::MenuItem(L(ClipDraft_MoveTrackDown), nullptr, false, workbench.editor.CanMoveTrack(index, false)))
            workbench.editor.MoveTrack(index, false);
        if (DraftIsFolder(content, index) &&
            ImGui::MenuItem(tracks[index].collapsed ? L(ClipDraft_Unfold) : L(ClipDraft_Fold)))
            workbench.editor.SetCollapsed(index, !tracks[index].collapsed);
        ImGui::Separator();
        if (ImGui::MenuItem(L(ClipDraft_DeleteTrack), "Delete"))
            RequestDraftTrackDelete(workbench, index);
    }
    ImGui::EndPopup();
}

void DrawDraftTrackDelete(DraftWorkbench& workbench)
{
    const char* title = L(ClipDraft_DeleteTrack);
    if (workbench.requestTrackDelete) {
        workbench.requestTrackDelete = false;
        ImGui::OpenPopup(title);
    }
    if (!aura::ui::BeginAlertDialog(title, title))
        return;
    const auto& content = workbench.editor.Content();
    const auto index = workbench.menuTrack;
    if (index >= content.tracks.size()) {
        ImGui::CloseCurrentPopup();
        aura::ui::EndAlertDialog();
        return;
    }
    const int children = static_cast<int>(DraftBranchEnd(content, index) - index - 1);
    if (children)
        ImGui::Text(L(ClipDraft_DeleteBranchFmt), content.tracks[index].name.c_str(), children,
                    BranchClips(content, index));
    else
        ImGui::Text(L(ClipDraft_DeleteTrackFmt), content.tracks[index].name.c_str(), BranchClips(content, index));
    if (DraftButton(L(Cancel), nullptr, false, true, nullptr, aura::ui::ButtonVariant::Quiet))
        ImGui::CloseCurrentPopup();
    ImGui::SameLine();
    if (DraftButton(L(ClipDraft_DeleteTrack), kTrashIcon, false, true, nullptr, aura::ui::ButtonVariant::Danger)) {
        if (workbench.editor.RemoveTrack(index))
            workbench.trackSelected = false;
        ImGui::CloseCurrentPopup();
    }
    aura::ui::EndAlertDialog();
}


void DrawDraftMenuBar(AppState& state, DraftWorkbench& workbench)
{
    MenuTextScope menuFont;
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    float buttonRight = right;
    const auto menu = [&](const char* label, const char* id) {
        constexpr auto size = aura::ui::ButtonSize::Sm;
        if (buttonRight + metrics::kGap4 + DraftButtonWidth(label, nullptr, size) <= right)
            ImGui::SameLine(0, metrics::kGap4);
        if (DraftButton(label, nullptr, false, true, nullptr, aura::ui::ButtonVariant::Ghost,
                        size))
            ImGui::OpenPopup(id);
        buttonRight = ImGui::GetItemRectMax().x;
        return ImGui::BeginPopup(id);
    };
    if (menu(L(Menu_File), "##draft-file")) {
        DrawDraftFileItems(state, workbench);
        ImGui::EndPopup();
    }
    if (!workbench.editing)
        return;
    if (menu(L(ClipDraft_EditMenu), "##draft-edit")) {
        for (const auto action : {DraftAction::Undo, DraftAction::Redo, DraftAction::Cut, DraftAction::Copy,
            DraftAction::Paste, DraftAction::Delete, DraftAction::Split, DraftAction::TrimLeft,
            DraftAction::TrimRight, DraftAction::FadeIn, DraftAction::FadeOut, DraftAction::Left, DraftAction::Right})
            DrawDraftActionMenu(state, workbench, action);
        ImGui::EndPopup();
    }
    if (menu(L(ClipTracks_ColumnTrack), "##draft-track")) {
        const auto& tracks = workbench.editor.Content().tracks;
        const bool room = tracks.size() < DraftTrackLimit;
        const bool current = workbench.track < tracks.size();
        if (ImGui::MenuItem(L(ClipDraft_NewTrack), u8"—", false, room) &&
            workbench.editor.AddTrack(L(ClipTracks_ColumnTrack)))
            SelectDraftTrack(workbench, workbench.editor.Content().tracks.size() - 1);
        if (ImGui::MenuItem(L(ClipDraft_AddChild), u8"—", false, room && current) &&
            workbench.editor.AddChildTrack(workbench.track, L(ClipTracks_ColumnTrack)))
            workbench.track = DraftBranchEnd(workbench.editor.Content(), workbench.track) - 1;
        if (ImGui::MenuItem(L(ClipDraft_WrapTrack), u8"—", false, room && current))
            workbench.editor.WrapTrack(workbench.track, L(ClipDraft_Group));
        if (ImGui::MenuItem(L(ClipDraft_DeleteTrack), workbench.trackSelected ? "Delete" : nullptr, false, current))
            RequestDraftTrackDelete(workbench, workbench.track);
        ImGui::EndPopup();
    }
    if (menu(L(ClipDraft_Play), "##draft-transport")) {
        for (const auto action : {DraftAction::Rewind, DraftAction::Play, DraftAction::Stop})
            DrawDraftActionMenu(state, workbench, action);
        ImGui::EndPopup();
    }
    if (menu(L(Menu_View), "##draft-view")) {
        ImGui::MenuItem(L(ClipDraft_Library), u8"—", &workbench.libraryOpen);
        ImGui::MenuItem(L(ClipDraft_Parameters), u8"—", &workbench.inspectorOpen);
        ImGui::MenuItem(L(ClipDraft_Snap), u8"—", &workbench.snap);
        ImGui::MenuItem(L(ClipDraft_SingleKeys), u8"—", &workbench.singleKeys);
        DrawDraftActionMenu(state, workbench, DraftAction::ZoomOut);
        DrawDraftActionMenu(state, workbench, DraftAction::ZoomIn);
        ImGui::EndPopup();
    }
    if (menu(L(ClipDraft_Shortcuts), "##draft-shortcuts")) {
        if (ImGui::BeginTable("##key-list", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg)) {
            ImGui::TableSetupColumn(L(ClipDraft_Action), ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn(L(ClipDraft_Shortcuts), ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableHeadersRow();
            for (const auto& binding : kDraftBindings) {
                const auto shortcut = BindingText(binding);
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(GetLocalizedString(binding.label));
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(shortcut.empty() ? u8"—" : shortcut.c_str());
            }
            ImGui::EndTable();
        }
        ImGui::EndPopup();
    }
}

const Playlist* FindDraftPlaylist(const AppState& state, int64_t id)
{
    if (id < 0)
        return nullptr;
    for (const auto& playlist : state.playlists)
        if (playlist.id == id)
            return &playlist;
    return nullptr;
}

void EnsureDraftPlaylistFiles(AppState& state, DraftWorkbench& workbench, const Playlist* playlist)
{
    const DraftPlaylistKey wanted = playlist
        ? DraftPlaylistKey{state.database.getMainDbPath(), playlist->id, playlist->fileCount,
                            state.database.dataRevision()}
        : DraftPlaylistKey{};
    if (workbench.libraryFilesJob.valid() &&
        workbench.libraryFilesJob.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        std::vector<AudioRecord> files;
        try {
            files = workbench.libraryFilesJob.get();
        } catch (const std::exception&) {}
        if (workbench.libraryJobKey == wanted) {
            workbench.libraryFiles = std::move(files);
            workbench.libraryFilesKey = wanted;
            workbench.libraryFilteredQuery.reset();
        }
    }
    if (workbench.libraryFilesKey == wanted)
        return;
    if (!workbench.libraryFiles.empty()) {
        workbench.libraryFiles.clear();
        workbench.libraryFilteredQuery.reset();
    }
    workbench.libraryFilesKey = {};
    if (!playlist || wanted.databasePath.empty() || workbench.libraryFilesJob.valid())
        return;
    workbench.libraryJobKey = wanted;
    workbench.libraryFilesJob = std::async(std::launch::async, [wanted] {
        Database database;
        if (!database.openReadOnly(wanted.databasePath))
            return std::vector<AudioRecord>{};
        auto files = database.getPlaylistFiles(wanted.id);
        files.erase(std::remove_if(files.begin(), files.end(), [](const AudioRecord& record) {
            return record.filePath.empty() || IsPackagePath(std::string_view(record.filePath));
        }), files.end());
        return files;
    });
}

std::string FoldDraftQuery(std::string value)
{
    for (auto& letter : value)
        if (static_cast<unsigned char>(letter) < 128)
            letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    return value;
}

void FilterDraftPlaylistFiles(DraftWorkbench& workbench)
{
    if (workbench.libraryFilteredQuery && *workbench.libraryFilteredQuery == workbench.libraryQuery)
        return;
    workbench.libraryFilteredQuery = workbench.libraryQuery;
    workbench.libraryMatches.clear();
    const auto query = FoldDraftQuery(workbench.libraryQuery);
    if (!query.empty())
        for (std::size_t index = 0; index < workbench.libraryFiles.size(); ++index)
            if (FoldDraftQuery(workbench.libraryFiles[index].fileName).find(query) != std::string::npos)
                workbench.libraryMatches.push_back(index);
}

void DrawLeftChevron(ImDrawList* draw, ImVec2 center, float size, ImU32 color)
{
    const ImVec2 points[] = {ImVec2(center.x + size * .28f, center.y - size * .42f),
                             ImVec2(center.x - size * .22f, center.y),
                             ImVec2(center.x + size * .28f, center.y + size * .42f)};
    draw->AddPolyline(points, 3, color, ImDrawFlags_None, 1.6f);
}

void DrawDraftLibrary(AppState& state, DraftWorkbench& workbench, const DraftStyle& style, const DraftMetrics& m)
{
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float bottom = origin.y + ImGui::GetContentRegionAvail().y;
    const float line = ImGui::GetTextLineHeight();
    auto* draw = ImGui::GetWindowDrawList();
    const ImRect header(origin, ImVec2(origin.x + width, origin.y + m.header));
    if (DrawDraftColumnTitle(style, m, header, L(ClipDraft_Library), "library-close", ICON_LC_X, L(ClipDraft_Library)))
        workbench.libraryOpen = false;

    if (workbench.libraryPlaylist >= 0 && !FindDraftPlaylist(state, workbench.libraryPlaylist))
        workbench.libraryPlaylist = -1;
    if (workbench.libraryFolder >= 0 && !FindDraftPlaylist(state, workbench.libraryFolder))
        workbench.libraryFolder = -1;
    const Playlist* open = FindDraftPlaylist(state, workbench.libraryPlaylist);
    EnsureDraftPlaylistFiles(state, workbench, open);

    ImGui::SetCursorScreenPos(ImVec2(origin.x + m.inset - 2, origin.y + m.header + metrics::kGap8));
    aura::ui::TextInputOptions input;
    input.placeholder = L(ClipDraft_LibrarySearch);
    input.leadingIcon = ICON_LC_SEARCH;
    input.trailingIcon = workbench.libraryQuery.empty() ? nullptr : ICON_LC_X;
    input.width = width - 2 * m.inset + 4;
    bool clear = false;
    aura::ui::TextInput("##asset-search", &workbench.libraryQuery, input, &clear);
    if (clear)
        workbench.libraryQuery.clear();
    const auto query = FoldDraftQuery(workbench.libraryQuery);

    std::vector<const Playlist*> lists;
    std::string backName;
    if (open) {
        backName = open->name;
        FilterDraftPlaylistFiles(workbench);
    } else {
        if (const auto* folder = FindDraftPlaylist(state, workbench.libraryFolder))
            backName = folder->name;
        for (const auto& playlist : state.playlists) {
            if (playlist.parent_id != workbench.libraryFolder)
                continue;
            if (!query.empty() && FoldDraftQuery(playlist.name).find(query) == std::string::npos)
                continue;
            lists.push_back(&playlist);
        }
        std::stable_sort(lists.begin(), lists.end(), [](const Playlist* left, const Playlist* right) {
            if (left->is_folder != right->is_folder)
                return left->is_folder;
            return false;
        });
    }

    const float rowHeight = std::round(m.control + metrics::kGap8);
    const float listTop = ImGui::GetCursorScreenPos().y + metrics::kGap4;
    const float listHeight = std::max(1.0f, bottom - metrics::kGap8 - listTop);
    ImGui::SetCursorScreenPos(ImVec2(origin.x, listTop));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::BeginChild("##draft-asset-list", ImVec2(width, listHeight));
    auto* rowsDraw = ImGui::GetWindowDrawList();
    if (!backName.empty()) {
        ImGui::PushID("library-back");
        const auto pos = ImGui::GetCursorScreenPos();
        const float rowWidth = ImGui::GetContentRegionAvail().x;
        ImGui::PushStyleColor(ImGuiCol_Header, style.selected);
        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, .5f));
        const bool up = ImGui::Selectable("##back", false, 0, ImVec2(rowWidth, rowHeight));
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
        const float center = pos.y + rowHeight * .5f;
        DrawLeftChevron(rowsDraw, ImVec2(pos.x + m.inset + line * .45f, center), line, style.text);
        const float nameX = pos.x + m.inset + line + 8;
        const ImVec4 nameClip(nameX, pos.y, pos.x + rowWidth - m.inset, pos.y + rowHeight);
        rowsDraw->AddText(GetUIFontEmphasis(), ImGui::GetFontSize(), ImVec2(nameX, std::round(center - line * .5f)),
                          style.text, backName.c_str(), nullptr, 0, &nameClip);
        ImGui::PopID();
        if (up) {
            workbench.libraryQuery.clear();
            if (open)
                workbench.libraryPlaylist = -1;
            else if (const auto* folder = FindDraftPlaylist(state, workbench.libraryFolder))
                workbench.libraryFolder = folder->parent_id;
            else
                workbench.libraryFolder = -1;
        }
    }
    ImGuiListClipper clipper;
    const bool filtered = open && !query.empty();
    const auto rowCount = open ? (filtered ? workbench.libraryMatches.size() : workbench.libraryFiles.size())
                               : lists.size();
    clipper.Begin(static_cast<int>(rowCount), rowHeight);
    while (clipper.Step()) {
        for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
            const auto* record = open ? &workbench.libraryFiles[filtered ? workbench.libraryMatches[index] : index] : nullptr;
            const auto* playlist = open ? nullptr : lists[index];
            const bool file = record != nullptr;
            const char* name = file ? record->fileName.c_str() : playlist->name.c_str();
            const int identity = file ? static_cast<int>(record->id) : static_cast<int>(playlist->id);
            ImGui::PushID(identity);
            const auto pos = ImGui::GetCursorScreenPos();
            const float rowWidth = ImGui::GetContentRegionAvail().x;
            ImGui::PushStyleColor(ImGuiCol_Header, style.selected);
            ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, .5f));
            const bool clicked = ImGui::Selectable("##row", false, 0, ImVec2(rowWidth, rowHeight));
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            if (file && ImGui::BeginDragDropSource()) {
                ImGui::SetDragDropPayload(kBrowserAudioPathPayload, record->filePath.c_str(),
                                          record->filePath.size() + 1, ImGuiCond_Once);
                ImGui::TextUnformatted(record->fileName.c_str());
                ImGui::EndDragDropSource();
            }
            if (ImGui::IsItemHovered())
                aura::ui::Tooltip(name);
            const float center = pos.y + rowHeight * .5f;
            const float textY = std::round(center - line * .5f);
            const char* icon = file ? ICON_LC_FILE_AUDIO : playlist->is_folder ? ICON_LC_FOLDER : ICON_LC_FILE_MUSIC;
            rowsDraw->AddText(ImVec2(pos.x + m.inset, textY), style.muted, icon);
            char trailing[48] = "";
            if (file)
                std::snprintf(trailing, sizeof(trailing), "%.3f s", double(record->durationSeconds));
            else if (!playlist->is_folder && playlist->fileCount >= 0)
                std::snprintf(trailing, sizeof(trailing), "%lld", static_cast<long long>(playlist->fileCount));
            float textRight = pos.x + rowWidth - m.inset;
            if (trailing[0]) {
                ImGui::PushFont(GetUIFontMono());
                const auto trailingWidth = ImGui::CalcTextSize(trailing).x;
                const auto trailingX = textRight - trailingWidth;
                rowsDraw->AddText(ImVec2(trailingX, textY), style.muted, trailing);
                ImGui::PopFont();
                textRight = trailingX - 8;
            }
            const float nameX = pos.x + m.inset + line + 8;
            const ImVec4 nameClip(nameX, pos.y, std::max(nameX, textRight), pos.y + rowHeight);
            rowsDraw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(nameX, textY), style.text,
                              name, nullptr, 0, &nameClip);
            ImGui::PopID();
            if (clicked && !file) {
                workbench.libraryQuery.clear();
                if (playlist->is_folder)
                    workbench.libraryFolder = playlist->id;
                else
                    workbench.libraryPlaylist = playlist->id;
            }
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

std::optional<DraftAction> PressedDraftAction(bool singleKeys)
{
    const auto modifiers = ImGui::GetIO().KeyMods;
    const auto pressed = [modifiers](ImGuiKeyChord chord, bool repeat) {
        return chord && (chord & ImGuiMod_Mask_) == modifiers &&
               ImGui::IsKeyPressed(static_cast<ImGuiKey>(chord & ~ImGuiMod_Mask_), repeat);
    };
    for (const auto& binding : kDraftBindings) {
        const auto repeat = binding.action == DraftAction::Left || binding.action == DraftAction::Right;
        if (pressed(binding.key, repeat) || (singleKeys && pressed(binding.single, repeat)))
            return binding.action;
    }
    return std::nullopt;
}

float DrawDraftToolbar(AppState& state, DraftWorkbench& workbench, const DraftStyle& style, const DraftMetrics& m,
                       ImVec2 origin, float width)
{
    using aura::ui::ButtonVariant;
    using aura::ui::ButtonSize;
    const auto play = state.audioEngine.getLoadedFilePath() == workbench.auditionId && state.audioEngine.isPlaying();
    const float gap = metrics::kGap4;
    char clock[32];
    const auto millis = workbench.playhead / 1000;
    std::snprintf(clock, sizeof(clock), "%02lld:%02lld.%03lld", static_cast<long long>(millis / 60000),
                  static_cast<long long>(millis / 1000 % 60), static_cast<long long>(millis % 1000));
    ImGui::PushFont(GetUIFontMono());
    const float clockWidth = ImGui::CalcTextSize("00:00.000").x;
    ImGui::PopFont();
    const float diameter = std::round(m.control + 2);
    const float transportWidth = DraftIconWidth(ICON_LC_SKIP_BACK) + diameter + DraftIconWidth(ICON_LC_STOP) +
        clockWidth + DraftIconWidth(kUndoIcon) + DraftIconWidth(kRedoIcon) +
        DraftButtonWidth(L(ClipDraft_Split), kSplitIcon);
    char zoomText[16];
    std::snprintf(zoomText, sizeof(zoomText), "%d%%", static_cast<int>(std::round(workbench.zoom * 100)));
    const float zoomLabel = ImGui::CalcTextSize("1200%").x;
    const float zoomWidth = 2 * DraftIconWidth(ICON_LC_MINUS) + zoomLabel + 8;
    const float viewWidth = DraftButtonWidth(L(ClipDraft_Snap), kSnapIcon) + zoomWidth +
        DraftButtonWidth(u8"A–Z") + DraftButtonWidth(L(ClipDraft_Parameters), ICON_LC_PANEL_RIGHT) + 3 * metrics::kGap8;
    const float fileWidth = DraftButtonWidth(L(ClipDraft_Library), ICON_LC_FOLDER_OPEN) +
        DraftButtonWidth(L(ClipDraft_ActionSave), ICON_LC_SAVE) +
        DraftButtonWidth(L(ClipDraft_ActionExport), ICON_LC_DOWNLOAD) + DraftIconWidth(kMoreIcon) + 3 * metrics::kGap8;
    const float groupGap = metrics::kGap16;
    const float available = width - 2 * m.inset;
    const bool wrapView = transportWidth + gap + 5 * metrics::kGap12 + fileWidth + viewWidth + 2 * groupGap > available;
    const float wide = wrapView ? metrics::kGap8 : metrics::kGap12;
    const bool wrapFiles = wrapView && transportWidth + gap + 5 * wide + fileWidth + metrics::kGap8 > available;
    const float rowStep = m.control + metrics::kGap12;
    const float band = m.toolbar + rowStep * (int(wrapFiles) + int(wrapView));
    const float firstRow = std::round(origin.y + m.toolbar * .5f);
    const float right = origin.x + width - m.inset;
    auto* draw = ImGui::GetWindowDrawList();
    draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + band), style.tools);
    draw->AddLine(ImVec2(origin.x, origin.y + band - .5f), ImVec2(origin.x + width, origin.y + band - .5f), style.edge);
    float mid = firstRow;
    float x = origin.x + m.inset;
    const auto at = [&](float itemHeight) { ImGui::SetCursorScreenPos(ImVec2(x, std::round(mid - itemHeight * .5f))); };
    const auto advance = [&](float space) { x = ImGui::GetItemRectMax().x + space; };
    const auto divider = [&] {
        x += wide - gap;
        draw->AddLine(ImVec2(std::floor(x) + .5f, mid - 9), ImVec2(std::floor(x) + .5f, mid + 9), style.edge);
        x += wide;
    };
    const auto actionButton = [&](DraftAction action, const char* id, const char* icon) {
        const auto& binding = DraftBindingFor(action);
        auto tooltip = std::string(GetLocalizedString(binding.label));
        const auto shortcut = BindingText(binding);
        if (!shortcut.empty())
            tooltip += " (" + shortcut + ")";
        at(m.control);
        if (DraftIcon(id, icon, tooltip.c_str(), CanRunDraftAction(workbench, action)))
            RunDraftAction(state, workbench, action);
        advance(gap);
    };
    actionButton(DraftAction::Rewind, "rewind", ICON_LC_SKIP_BACK);
    {
        namespace paint = aura::ui::ActionButtonStyle;
        const paint::Scope palette(paint::Make(ThemeColors::current(), paint::CurrentSurface(),
                                               ButtonVariant::PrimaryTransfer));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, diameter * .5f);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
        ImGui::BeginDisabled(!CanRunDraftAction(workbench, DraftAction::Play));
        at(diameter);
        const char* icon = play ? ICON_LC_PAUSE : ICON_LC_PLAY;
        const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
        const bool clicked = ImGui::Button("##draft-play", ImVec2(diameter, diameter));
        if (ImGui::IsItemVisible()) {
            const auto low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
            DrawDraftLabel(draw, ImGui::GetFont(), std::round((low.x + high.x - ImGui::CalcTextSize(icon).x) * .5f),
                           (low.y + high.y) * .5f, ink, icon);
        }
        if (clicked)
            RunDraftAction(state, workbench, DraftAction::Play);
        aura::ui::DrawFocusRing();
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            aura::ui::Tooltip((std::string(play ? L(ClipDraft_Pause) : L(ClipDraft_Play)) + " " + L(ClipDraft_ShortcutSpace)).c_str());
        ImGui::PopStyleVar(2);
        advance(gap);
    }
    actionButton(DraftAction::Stop, "stop", ICON_LC_STOP);
    x += wide - gap;
    ImGui::PushFont(GetUIFontMono());
    DrawDraftLabel(draw, ImGui::GetFont(), x, mid, style.text, clock);
    ImGui::PopFont();
    x += clockWidth;
    divider();
    actionButton(DraftAction::Undo, "undo", kUndoIcon);
    actionButton(DraftAction::Redo, "redo", kRedoIcon);
    x -= gap;
    divider();
    {
        const auto& binding = DraftBindingFor(DraftAction::Split);
        const auto tooltip = std::string(GetLocalizedString(binding.label)) + " (" + BindingText(binding) + ")";
        at(m.control);
        if (DraftButton(L(ClipDraft_Split), kSplitIcon, false, CanRunDraftAction(workbench, DraftAction::Split),
                        tooltip.c_str(), ButtonVariant::Ghost))
            RunDraftAction(state, workbench, DraftAction::Split);
    }
    mid = wrapView ? firstRow + rowStep * (wrapFiles ? 2 : 1) : firstRow;
    x = std::max(origin.x + m.inset, right - viewWidth - (wrapView ? 0 : fileWidth + groupGap));
    at(m.control);
    if (DraftButton(L(ClipDraft_Snap), kSnapIcon, workbench.snap, true, L(ClipDraft_Snap)))
        workbench.snap = !workbench.snap;
    advance(metrics::kGap8);
    {
        const float left = x;
        draw->AddRect(ImVec2(left, std::round(mid - m.control * .5f)),
                      ImVec2(left + zoomWidth, std::round(mid + m.control * .5f)), style.edge,
                      aura::ui::ActionButtonStyle::ScaledRounding());
        const auto zoom = [&](DraftAction action, const char* id, const char* icon) {
            const auto& binding = DraftBindingFor(action);
            const auto tooltip = std::string(GetLocalizedString(binding.label)) + " (" + BindingText(binding) + ")";
            at(m.control);
            if (DraftIcon(id, icon, tooltip.c_str(), CanRunDraftAction(workbench, action)))
                RunDraftAction(state, workbench, action);
            advance(0);
        };
        zoom(DraftAction::ZoomOut, "zoom-out", ICON_LC_MINUS);
        const float textWidth = ImGui::CalcTextSize(zoomText).x;
        DrawDraftLabel(draw, ImGui::GetFont(), std::round(x + 4 + (zoomLabel - textWidth) * .5f),
                       mid, style.text, zoomText);
        x += zoomLabel + 8;
        zoom(DraftAction::ZoomIn, "zoom-in", ICON_LC_PLUS);
        x = left + zoomWidth + metrics::kGap8;
    }
    at(m.control);
    if (DraftButton(u8"A–Z", nullptr, workbench.singleKeys, true, L(ClipDraft_SingleKeys)))
        workbench.singleKeys = !workbench.singleKeys;
    advance(metrics::kGap8);
    at(m.control);
    if (DraftButton(L(ClipDraft_Parameters), ICON_LC_PANEL_RIGHT, workbench.inspectorOpen, true, nullptr,
                    ButtonVariant::Ghost))
        workbench.inspectorOpen = !workbench.inspectorOpen;

    mid = firstRow + (wrapFiles ? rowStep : 0);
    x = std::max(origin.x + m.inset, right - fileWidth);
    at(m.control);
    if (DraftButton(L(ClipDraft_Library), ICON_LC_FILE_MUSIC))
        workbench.libraryOpen = !workbench.libraryOpen;
    advance(metrics::kGap8);
    at(m.control);
    if (DraftButton(L(ClipDraft_ActionSave), ICON_LC_SAVE))
        SaveDraftFromWindow(state, workbench);
    advance(metrics::kGap8);
    at(m.control);
    if (DraftButton(L(ClipDraft_ActionExport), ICON_LC_DOWNLOAD, false, DraftEnd(workbench.editor.Content()) > 0,
                    nullptr, ButtonVariant::PrimaryTransfer))
        workbench.requestExport = true;
    advance(metrics::kGap8);
    at(m.control);
    if (DraftIcon("draft-more", kMoreIcon, L(ClipDraft_Menu)))
        ImGui::OpenPopup("##draft-quick-file");
    MenuTextScope menuFont;
    if (ImGui::BeginPopup("##draft-quick-file")) {
        DrawDraftFileItems(state, workbench);
        ImGui::EndPopup();
    }
    return band;
}

void DrawDraftStatus(DraftWorkbench& workbench, const DraftStyle& style, const DraftMetrics& m, ImVec2 origin,
                     float width)
{
    auto* draw = ImGui::GetWindowDrawList();
    const float line = ImGui::GetTextLineHeight();
    const float y = std::round(origin.y + (m.status - line) * .5f);
    draw->AddText(ImVec2(origin.x + m.inset, y), style.muted, kWaveIcon);
    std::string status = workbench.status;
    if (status.empty()) {
        if (const auto* clip = workbench.editor.Find(workbench.selected)) {
            char detail[160];
            std::snprintf(detail, sizeof(detail), "  %.3f s  ·  %.3f s  ·  %+.1f dB", double(clip->start) / DraftSecond,
                          double(clip->length) / DraftSecond, clip->gainDb);
            status = clip->name + detail;
        } else {
            status = L(ClipDraft_NoClip);
        }
    }
    const char* rate = "48 kHz";
    const float rateWidth = ImGui::CalcTextSize(rate).x;
    const float textX = origin.x + m.inset + ImGui::CalcTextSize(kWaveIcon).x + 8;
    const ImVec4 clip(textX, origin.y, origin.x + width - m.inset - rateWidth - 12, origin.y + m.status);
    draw->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(textX, y), style.text, status.c_str(), nullptr, 0,
                  &clip);
    draw->AddText(ImVec2(origin.x + width - m.inset - rateWidth, y), style.muted, rate);
}

void DrawWorkbench(AppState& state, DraftWorkbench& workbench, std::uint64_t previous)
{
    ChromeTextScope chrome;
    PollDraftWaveform(workbench);
    if (ImGui::GetTime() >= workbench.nextMissingCheck) {
        workbench.nextMissingCheck = ImGui::GetTime() + 3;
        CheckMissing(workbench);
    }
    const auto style = ResolveDraftStyle();
    const auto available = ImGui::GetContentRegionAvail();
    const float frameWidth = std::max(1.0f, available.x);
    const auto m = ResolveDraftMetrics(frameWidth);
    const float floorHeight = m.toolbar + 2 * (m.control + metrics::kGap12) + m.header + m.status + 1;
    const float frameHeight = std::max(floorHeight, available.y);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, style.lane);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##draft-frame", ImVec2(frameWidth, frameHeight), 0,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    auto* draw = ImGui::GetWindowDrawList();
    const ImVec2 origin = ImGui::GetWindowPos();
    const float width = ImGui::GetWindowWidth();
    const float height = ImGui::GetWindowHeight();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6, 0));
    const float toolbar = DrawDraftToolbar(state, workbench, style, m, origin, width);
    ImGui::PopStyleVar();
    const float statusTop = origin.y + height - m.status;
    draw->AddRectFilled(ImVec2(origin.x, statusTop), ImVec2(origin.x + width, origin.y + height), style.tools);
    draw->AddLine(ImVec2(origin.x, statusTop + .5f), ImVec2(origin.x + width, statusTop + .5f), style.edge);
    DrawDraftStatus(workbench, style, m, ImVec2(origin.x, statusTop), width);

    const float bodyTop = origin.y + toolbar;
    const float bodyHeight = std::max(m.header + m.row * .5f, statusTop - bodyTop);
    const bool narrow = width < 640;
    const bool library = workbench.libraryOpen && !narrow;
    const bool inspector = workbench.inspectorOpen && width >= 560;
    const auto column = [&](const char* id, float x, float columnWidth) {
        ImGui::SetCursorScreenPos(ImVec2(x, bodyTop));
        ImGui::PushStyleColor(ImGuiCol_ChildBg, style.panel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild(id, ImVec2(columnWidth, bodyHeight), 0,
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        ImGui::PopStyleColor();
    };
    float left = origin.x;
    float right = origin.x + width;
    if (library) {
        column("##draft-library", left, m.library);
        DrawDraftLibrary(state, workbench, style, m);
        ImGui::EndChild();
        left += m.library;
        draw->AddLine(ImVec2(left + .5f, bodyTop), ImVec2(left + .5f, statusTop), style.edge);
        left += 1;
    }
    if (inspector) {
        right -= m.inspector;
        column("##draft-inspector", right, m.inspector);
        DrawDraftInspector(state, workbench, style, m);
        ImGui::EndChild();
        draw->AddLine(ImVec2(right - .5f, bodyTop), ImVec2(right - .5f, statusTop), style.edge);
        right -= 1;
    }
    ImGui::SetCursorScreenPos(ImVec2(left, bodyTop));
    ImGui::BeginChild("##draft-center", ImVec2(std::max(180.0f, right - left), bodyHeight), 0,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    DrawDraftTimeline(state, workbench, style, m, bodyHeight);
    ImGui::EndChild();
    ImGui::EndChild();
    DrawDraftExport(state, workbench);

    if (workbench.focusedFrame == ImGui::GetFrameCount() && !workbench.gesture &&
        !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        if (const auto action = PressedDraftAction(workbench.singleKeys)) {
            if (*action == DraftAction::Delete && workbench.trackSelected && !workbench.selected)
                RequestDraftTrackDelete(workbench, workbench.track);
            else
                RunDraftAction(state, workbench, *action);
        }
    }
    DraftFollowEdit(state, workbench, previous);
    if ((workbench.persisted != workbench.editor.Revision() ||
         workbench.persistedView != workbench.editor.ViewRevision()) &&
        ImGui::GetTime() >= workbench.nextRecoveryAttempt && !RecoverDraft(workbench)) {
        workbench.nextRecoveryAttempt = ImGui::GetTime() + 3;
        workbench.status = L(ClipDraft_SaveFailed);
    }
}

} // namespace

void OpenRecordsInWorkbench(AppState& state, const std::vector<AudioRecord>& records)
{
    if (records.empty())
        return;
    AddRecordsToDraft(state, records, true, 0);
}

bool TrackWindowAvailable() {
    return AppEnabled || reaper_project::AppEnabled;
}

const char* TrackWindowTitle() {
    return L(ReaperProject_Workbench);
}

void OpenTrackWindow(AppState& state) {
    if (!TrackWindowAvailable()) return;
    constexpr char moduleId[] = "mod-clip-tracks";
    state.panelClipTracks.visible = true;
    if (reaper_project::AppEnabled && !AppEnabled &&
        !state.dockTabGroups.Find(moduleId)) {
        state.panelClipTracks.floating = true;
        state.panelClipTracks.floatW = std::max(state.panelClipTracks.floatW, 1120.0f);
        state.panelClipTracks.floatH = std::max(state.panelClipTracks.floatH, 545.0f);
    }
    // Opens docked like the other function windows; inside a tab group it
    // becomes the selected tab.
    if (const auto* group = state.dockTabGroups.Find(moduleId))
        state.dockTabGroups.Select(group->id, moduleId);
    MarkSettingsDirty(state);
}

static void DrawProjectWorkbench(AppState& state);

void RenderTrackWindowContent(AppState& state) {
    if (!TrackWindowAvailable()) return;
    auto& workbench = Workbench();
    PollDraftExport(state, workbench);
    const auto previous = workbench.editor.Revision();
    PollDraftDrop(state, workbench);
    DrawDraftMenuBar(state, workbench);
    if (workbench.editing) {
        DrawWorkbench(state, workbench, previous);
        return;
    }
    if (reaper_project::AppEnabled && SelectedPackage(state).path.empty()) {
        DrawProjectWorkbench(state);
        return;
    }
    if (!AppEnabled) return;
    // Selecting a package opens it for editing, so the panel never strands the
    // user in the read-only view of the very thing they picked.
    {
        const PackageKey selected = SelectedPackage(state);
        if (!selected.path.empty() && selected.path != workbench.viewerPackage &&
            OpenPackageAsDraft(state, workbench, selected.path))
            return;
    }
    ReadingTextScope reading;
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

namespace {

struct NativeClip {
    std::string id;
    double projectStart = 0;
    double projectLength = 0;
    DraftTime start = 0;
    DraftTime length = 0;
};

enum class NativeAction { Play, Send, PrepareDrag };

struct NativeWorkbench {
    DraftWorkbench view;
    PackageKey source;
    std::vector<NativeClip> clips;
    std::vector<std::string> tracks;
    bool loaded = false;
    std::future<reaper_project::EditResult> job;
    std::optional<reaper_project::EditResult> cache;
    PackageKey jobSource;
    std::uint64_t jobRevision = 0;
    std::uint64_t cacheRevision = 0;
    std::optional<NativeAction> requested;

    void SetSource(const PackageKey& key) {
        if (source == key) return;
        source = key;
        loaded = false;
        cache.reset();
        requested.reset();
        view.nativeDuration = 0;
        view.nativeTrimmable.clear();
        view.gesture.reset();
        view.status.clear();
        view.selected = 0;
        view.track = 0;
        view.trackSelected = false;
        view.playhead = 0;
        view.zoom = 1;
        view.auditionId = key.path;
        view.auditionRevision = 0;
        if (view.stopWaveform) view.stopWaveform->store(true);
        view.peaks.clear();
        view.detail.clear();
        clips.clear();
        tracks.clear();
    }

    void Load(const reaper_project::Preview& preview) {
        if (loaded) return;
        loaded = true;
        if (preview.tracks.size() > DraftTrackLimit || preview.Duration() * DraftSecond > DraftTimeLimit)
            return;
        const auto duration = SecondsToDraft(preview.Duration());
        DraftContent content;
        for (const auto& original : preview.tracks) {
            tracks.push_back(original.id);
            auto& track = content.tracks.emplace_back();
            track.name = original.name;
            const auto path = PathToUtf8(original.stem);
            for (const auto& item : original.items) {
                const auto start = SecondsToDraft(item.start);
                const auto length = std::min(SecondsToDraft(item.duration), duration - start);
                if (length <= 0) continue;
                if (clips.size() >= DraftClipLimit) return;
                clips.push_back({item.id, item.projectStart, item.length, start, length});
                auto& clip = track.clips.emplace_back();
                clip.id = clips.size();
                clip.path = path;
                clip.name = track.name;
                clip.start = clip.sourceIn = start;
                clip.length = length;
                clip.sourceLength = duration;
                if (std::abs(item.duration - item.length) < 0.000001)
                    view.nativeTrimmable[clip.id] = {start, start + length};
            }
        }
        if (view.editor.Reset(std::move(content))) {
            view.nativeDuration = duration;
            view.snap = false;
        }
    }

    reaper_project::EditRequest Request() const {
        reaper_project::EditRequest request;
        request.project = Utf8ToPath(source.path);
        if (view.nativeDuration <= 0) return request;
        const auto& content = view.editor.Content();
        for (const auto& track : content.tracks) {
            for (const auto& clip : track.clips) {
                const auto& original = clips.at(clip.id - 1);
                reaper_project::ItemEdit edit;
                edit.id = original.id;
                if (clip.start != original.start || clip.length != original.length) {
                    const auto head = clip.start - original.start;
                    const auto tail = original.start + original.length - clip.start - clip.length;
                    edit.start = original.projectStart + double(head) / DraftSecond;
                    edit.length = original.projectLength - double(head + tail) / DraftSecond;
                }
                if (clip.gainDb != 0) edit.gainScale = std::pow(10.0, clip.gainDb / 20.0);
                if (edit.start || edit.gainScale) request.edits.push_back(std::move(edit));
            }
        }
        const auto audible = DraftAudibleTracks(content);
        if (std::find(audible.begin(), audible.end(), false) != audible.end()) {
            request.auditionTracks.emplace();
            for (std::size_t index = 0; index < tracks.size(); ++index)
                if (audible[index]) request.auditionTracks->push_back(tracks[index]);
        }
        return request;
    }

    const reaper_project::EditResult* CurrentCache() const {
        return cache && cacheRevision == view.editor.Revision() ? &*cache : nullptr;
    }

    void Play(AppState& state, const std::filesystem::path& wave) {
        auto& audio = state.audioEngine;
        view.auditionRevision = view.editor.Revision();
        if (view.playhead >= view.nativeDuration) view.playhead = 0;
        auto path = std::make_shared<const std::string>(PathToUtf8(wave));
        audio.loadFileWithAuditionAsync(source.path, [path] { return path; }, true);
        if (view.playhead > 0 && view.nativeDuration > 0)
            audio.seekToPosition(static_cast<float>(double(view.playhead) / view.nativeDuration));
    }

    void Use(AppState& state, NativeAction action, const reaper_project::EditResult& result) {
        if (action == NativeAction::Play)
            Play(state, result.audition);
        if (action == NativeAction::Send)
            SendReaperProject(state, PathToUtf8(result.project));
    }

    void Poll(AppState& state) {
        if (!job.valid() || job.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        const bool current = jobSource == source && jobRevision == view.editor.Revision();
        const auto action = std::exchange(requested, std::nullopt);
        try {
            auto result = job.get();
            if (current) {
                cache = std::move(result);
                cacheRevision = jobRevision;
                if (action) Use(state, *action, *cache);
            }
        } catch (const std::exception& error) {
            if (current) ReportDraft(state, view, L(ReaperProject_RenderFailed), error.what());
        }
    }

    void Run(AppState& state, NativeAction action, int target, const reaper_project::Preview& preview) {
        auto request = Request();
        view.status.clear();
        if (action == NativeAction::Play && !ReaperPreviewReadable(source.path)) {
            ReportDraft(state, view, L(ReaperProject_PreviewUnavailable));
            return;
        }
        if (action == NativeAction::Send && request.edits.empty()) {
            SendReaperProject(state, source.path);
            return;
        }
        if (const auto* result = CurrentCache()) {
            Use(state, action, *result);
            return;
        }
        if (action == NativeAction::Play && request.edits.empty()) {
            if (!request.auditionTracks) {
                Play(state, preview.mix);
                return;
            }
            if (request.auditionTracks->size() == 1) {
                const auto& id = request.auditionTracks->front();
                for (const auto& track : preview.tracks)
                    if (track.id == id) {
                        Play(state, track.stem);
                        return;
                    }
            }
        }
        if (job.valid()) return;
        const auto configured = target >= 0 ? state.settings.dawTargets[target].exePath : std::string{};
        const auto revisions = Utf8ToPath(Platform::GetAppDataDir()) / "daw-project-edits";
        try {
            jobSource = source;
            jobRevision = view.editor.Revision();
            requested = action;
            job = std::async(std::launch::async, [configured, revisions, request = std::move(request)] {
                auto executable = Utf8ToPath(configured);
#ifdef __APPLE__
                return reaper_project::RenderEditedProject(executable, revisions, request);
#else
                if (executable.empty()) {
                    const auto root = HarkenSearch::DawBridge::AutoDetectReaperRootPath();
                    if (!root.empty()) executable = Utf8ToPath(root) / "reaper.exe";
                }
                auto resources = executable.parent_path();
                std::error_code missing;
                if (!executable.empty() &&
                    !Platform::FileSystem::IsRegularFile(resources / "reaper.ini", missing)) {
                    HarkenSearch::DawBridge::ReaperBridgeProbeOptions options;
                    options.configuredReaperExePath = PathToUtf8(executable);
                    resources = Utf8ToPath(HarkenSearch::DawBridge::ProbeReaperBridge(options).resourcePath);
                }
                return reaper_project::RenderEditedProject(executable, revisions, request, resources);
#endif
            });
        } catch (const std::exception& error) {
            requested.reset();
            ReportDraft(state, view, L(ReaperProject_RenderFailed), error.what());
        }
    }
};

}

static void DrawProjectWorkbench(AppState& state) {
    static ArrangementLoader projectLoader;
    static NativeWorkbench native;
    static std::vector<AudioRecord> projects;
    static char query[256]{};
    static std::string appliedQuery;
    static std::string appliedDatabase;
    static uint64_t appliedRevision = std::numeric_limits<uint64_t>::max();
    static bool sawScan = false;
    static PackageKey selected;
    static PackageKey stamped;
    static double nextRefresh = 0;
    static double nextCheck = 0;
    static bool libraryOpen = true;
    const double now = ImGui::GetTime();
    const float inset = std::max(0.0f, metrics::kGap12 - (ImGui::GetCursorScreenPos().x - ImGui::GetWindowPos().x));
    const float width = ImGui::GetContentRegionAvail().x - 2.0f * inset;
    // The sidebar and the transport follow the text size, so every interface scale keeps the same proportions.
    const float em = ImGui::GetFontSize();
    // A scan inserts rows without moving the data revision, and a reopened window may have missed one.
    // Ask again once the scan is over, never while it is writing.
    const bool scanning = state.isScanning.load();
    sawScan = sawScan || scanning;
    if (ImGui::IsWindowAppearing() || (sawScan && !scanning)) {
        sawScan = scanning;
        appliedRevision = std::numeric_limits<uint64_t>::max();
        nextRefresh = now;
    }
    if (now >= nextRefresh && state.database.isOpen()) {
        const auto revision = state.database.dataRevision();
        const bool switched = appliedDatabase != state.currentDbPathUtf8;
        if (switched || appliedQuery != query || appliedRevision != revision) {
            SearchFilter filter;
            filter.keyword = query;
            filter.format = reaper_project::Format;
            projects = state.database.searchFiles(filter, 256);
            appliedQuery = query;
            appliedRevision = revision;
            if (switched) {
                appliedDatabase = state.currentDbPathUtf8;
                selected = {};
                stamped = {};
            }
        }
        nextRefresh = now + 0.25;
    }
    const auto select = [&](const AudioRecord& record) {
        if (record.filePath == selected.path) return;
        if (!selected.path.empty() && (state.audioEngine.getLoadedFilePath() == selected.path ||
                                     state.audioEngine.isLoadFilePending()))
            state.audioEngine.unload();
        selected = {record.filePath, record.fileSize, record.fileMtime};
    };
    if (selected.path.empty() && !projects.empty()) select(projects.front());
    if (stamped.path != selected.path || now >= nextCheck) {
        nextCheck = now + 0.5;
        stamped = selected;
        if (!selected.path.empty()) {
            const auto path = Utf8ToPath(selected.path);
            std::error_code error;
            stamped.size = Platform::FileSystem::FileByteSize(path, error);
            std::int64_t written = 0;
            Platform::FileSystem::LastWriteNanoseconds(path, written, error);
            stamped.modified = written;
            std::int64_t markerWritten = 0;
            Platform::FileSystem::LastWriteNanoseconds(
                path.parent_path() / reaper_project::Sidecar / "preview.json", markerWritten, error);
            stamped.size ^= static_cast<uint64_t>(markerWritten);
        }
    }
    projectLoader.Poll(stamped);
    const auto* arrangement = projectLoader.Result();
    auto& audio = state.audioEngine;
    const bool current = !selected.path.empty() && audio.getLoadedFilePath() == selected.path;
    if (current && (!(native.source == stamped) || projectLoader.Failed())) audio.unload();
    native.SetSource(stamped);
    const auto* preview = arrangement && arrangement->project ? &*arrangement->project : nullptr;
    if (preview) native.Load(*preview);
    native.Poll(state);
    const int sendTarget = ReaperProjectSendTarget(state);
    const bool editable = native.view.nativeDuration > 0;
    const bool playing = current && audio.isPlaying();
    ImGui::Indent(inset);
    ImGui::BeginChild("##ProjectBody", ImVec2(width, 0.0f), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::BeginDisabled(!preview || native.job.valid());
    if (ImGui::Button(playing ? L(ReaperProject_Pause) : L(ReaperProject_Play))) {
        if (playing)
            audio.pause();
        else if (current && audio.isLoaded() && (!editable ||
                 native.view.auditionRevision == native.view.editor.Revision()))
            audio.play();
        else if (editable)
            native.Run(state, NativeAction::Play, sendTarget, *preview);
        else audio.loadFileAsync(selected.path);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(L(ReaperProject_Stop))) {
        audio.cancelPendingAutoplay();
        if (current) audio.stop();
        if (native.requested == NativeAction::Play) native.requested.reset();
        native.view.playhead = 0;
    }
    const auto duration = arrangement ? arrangement->timeline.duration : 0.0;
    const auto milliseconds = static_cast<long long>(
        1000.0 * duration * (current ? GetSmoothedPlaybackPosition(state) : 0.0f));
    char time[32]{};
    std::snprintf(time, sizeof(time), "%02lld:%02lld.%03lld",
                  milliseconds / 60000, milliseconds / 1000 % 60, milliseconds % 1000);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(time);
    if (native.job.valid()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", L(ReaperProject_Rendering));
    }
    const auto padding = ImGui::GetStyle().FramePadding.x;
#ifdef __APPLE__
    const auto installWidth = ImGui::CalcTextSize(L(Main_InstallReaperBridge), nullptr, true).x + 2 * padding;
    if (ImGui::GetItemRectMax().x + installWidth + ImGui::GetStyle().ItemSpacing.x <=
        ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x)
        ImGui::SameLine();
    if (ImGui::Button(L(Main_InstallReaperBridge))) {
        const auto result = InstallMacReaperClipDrop();
        ReportDraft(state, native.view, result == MacReaperClipDropInstall::Installed ? L(ReaperProject_Installed)
            : result == MacReaperClipDropInstall::ReaperRunning ? L(DawPrefs_CloseReaperToInstall)
            : L(DawPrefs_InstallError));
    }
#endif
    const auto actionsWidth = ImGui::CalcTextSize(L(ReaperProject_Library)).x + 2 * padding;
    const float usedWidth = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x;
    if (usedWidth + ImGui::GetStyle().ItemSpacing.x + actionsWidth <= ImGui::GetWindowContentRegionMax().x)
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - actionsWidth);
    if (ImGui::Button(L(ReaperProject_Library))) libraryOpen = !libraryOpen;
    ImGui::Separator();

    const auto palette = ResolvePalette();
    const float timelineHeight = sendTarget < 0 ? 0.0f : -ImGui::GetFrameHeightWithSpacing();
    if (libraryOpen) {
        const float sidebar = std::min(width * 0.4f, std::min(18.0f * em, std::max(8.0f * em, width * 0.27f)));
        if (ImGui::BeginChild("##ProjectLibrary", ImVec2(sidebar, timelineHeight), ImGuiChildFlags_None)) {
            ImGui::TextUnformatted(L(ReaperProject_Library));
            ImGui::SetNextItemWidth(-1.0f);
            ImGui::InputTextWithHint("##SearchProjects", L(ReaperProject_Search), query, sizeof(query));
            if (ImGui::IsItemHovered() && ImGui::CalcTextSize(L(ReaperProject_Search)).x >
                    ImGui::GetItemRectSize().x - 2 * padding)
                aura::ui::Tooltip(L(ReaperProject_Search));
            if (projects.empty())
                ImGui::TextDisabled("%s", L(ReaperProject_NoProjects));
            for (const auto& record : projects) {
                const auto name = PathToUtf8(Utf8ToPath(record.filePath).stem());
                ImGui::PushID(record.filePath.c_str());
                const float rowHeight = ImGui::GetFrameHeight();
                if (ImGui::Selectable("##ProjectRow", selected.path == record.filePath,
                                      ImGuiSelectableFlags_None, ImVec2(0.0f, rowHeight)))
                    select(record);
                const auto lower = ImGui::GetItemRectMin();
                const auto upper = ImGui::GetItemRectMax();
                // A narrow list gives the whole row to the project name; the full path stays on hover.
                const float tagWidth = upper.x - lower.x >= 14.0f * em ? ImGui::CalcTextSize(reaper_project::HostName).x : 0.0f;
                const float textY = lower.y + (upper.y - lower.y - ImGui::GetTextLineHeight()) * 0.5f;
                auto* draw = ImGui::GetWindowDrawList();
                const float nameRight = upper.x - padding - (tagWidth > 0 ? tagWidth + padding : 0.0f);
                ImGui::RenderTextEllipsis(draw, ImVec2(lower.x + padding, textY), ImVec2(nameRight, upper.y),
                                          nameRight, name.c_str(), nullptr, nullptr);
                if (tagWidth > 0)
                    draw->AddText(ImVec2(upper.x - tagWidth - padding, textY),
                                  ImGui::GetColorU32(ImGuiCol_TextDisabled), reaper_project::HostName);
                if (ImGui::IsItemHovered())
                    aura::ui::Tooltip(record.filePath.c_str());
                if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                    if (preview && editable && stamped.path == record.filePath && !native.Request().edits.empty()) {
                        if (const auto* result = native.CurrentCache())
                            StartAudioFileDrag(state, PathToUtf8(result->project));
                        else native.Run(state, NativeAction::PrepareDrag, sendTarget, *preview);
                    } else if (stamped.path == record.filePath && preview) {
                        StartAudioFileDrag(state, record.filePath);
                    }
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::SameLine();
    }
    if (ImGui::BeginChild("##ProjectTimeline", ImVec2(0, timelineHeight), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoScrollbar) && !selected.path.empty()) {
        ImGui::PushID(selected.path.c_str());
        if (arrangement && stamped.path == selected.path) {
            if (editable) {
                if (!native.view.status.empty()) DrawNotice(native.view.status.c_str(), palette);
                const auto previous = native.view.editor.Revision();
                PollDraftWaveform(native.view);
                const auto metrics = ResolveDraftMetrics(ImGui::GetContentRegionAvail().x);
                DrawDraftTimeline(state, native.view, ResolveDraftStyle(), metrics, ImGui::GetContentRegionAvail().y);
                if (previous != native.view.editor.Revision()) {
                    if (current) audio.unload();
                    native.view.status.clear();
                    if (!ReaperPreviewReadable(selected.path))
                        ReportDraft(state, native.view, L(ReaperProject_PreviewUnavailable));
                }
            } else DrawLanes(state, selected, *arrangement, palette);
        } else {
            DrawNotice(projectLoader.Failed() ? L(ReaperProject_PreviewUnavailable) : L(ClipTracks_Reading),
                       palette);
        }
        ImGui::PopID();
    }
    ImGui::EndChild();
    if (sendTarget >= 0 &&
        DrawSendToDAWWidget(state, sendTarget, preview && selected.path == stamped.path && !native.job.valid())) {
        if (editable) native.Run(state, NativeAction::Send, sendTarget, *preview);
        else SendReaperProject(state, selected.path);
    }
    ImGui::EndChild();
    ImGui::Unindent(inset);
}

void DrawDraftContextItems(AppState& state, const std::vector<AudioRecord>& records)
{
    if (!AppEnabled || records.empty())
        return;
    auto& workbench = Workbench();
    // Several sounds also take a folder track.
    const bool allowed = records.size() < DraftTrackLimit;
    if (ImGui::MenuItem(L(ClipDraft_NewFromSelection), nullptr, false, allowed))
        AddRecordsToDraft(state, records, true, 0);
    if (ImGui::MenuItem(L(ClipDraft_AddSelected), nullptr, false,
                        allowed && workbench.editor.Revision() > 0)) {
        workbench.editing = true;
        AddRecordsToDraft(state, records, false, workbench.playhead);
    }
}

bool DraftOwnsShortcuts()
{
    if (!ImGui::GetCurrentContext())
        return false;
    auto& workbench = Workbench();
    if (!workbench.editing || workbench.focusedFrame < ImGui::GetFrameCount() - 1 ||
        ImGui::GetIO().WantTextInput || ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId))
        return false;
    return PressedDraftAction(workbench.singleKeys).has_value() ||
           (workbench.gesture && ImGui::IsKeyDown(ImGuiKey_Escape));
}

} // namespace harken::clippackage
