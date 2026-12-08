#include "TrackView.h"

#include "ClipPackageFormat.h"
#include "Draft.h"
#include "PackageWriter.h"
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
#include "WaveformExtractor.h"
#include "WindowsMain.h"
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
#include <cstring>
#include <future>
#include <iterator>
#include <limits>
#include <locale>
#include <memory>
#include <optional>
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

struct DraftWorkbench {
    Draft editor;
    ClipId selected = 0;
    std::size_t track = 0;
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
    std::set<std::string> librarySelection;
    std::string trackName;
    std::string exportName;
    double nextMissingCheck = 0;
    double nextRecoveryAttempt = 0;
    std::uint64_t persisted = 0;
    std::uint64_t persistedView = 0;
    std::uint64_t outputRevision = 0;
    std::uint64_t auditionRevision = 0;
    std::uint64_t exportingRevision = 0;
    std::string status;
    std::string auditionId;
    std::string writtenPath;
    std::string exportingPath;
    std::set<std::string> missing;
    std::unordered_map<std::string, std::vector<float>> peaks;
    std::future<std::vector<float>> waveformJob;
    std::string waveformPath;
    std::shared_ptr<std::atomic<bool>> stopWaveform;
    std::future<PackOutcome> exportJob;
    std::shared_ptr<std::atomic<bool>> cancel;
    ~DraftWorkbench() {
        if (cancel) cancel->store(true);
        if (stopWaveform) stopWaveform->store(true);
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
            if (!std::filesystem::is_regular_file(Utf8ToPath(clip.path), error))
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
    std::filesystem::create_directories(recovery.parent_path(), error);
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
    if (state.audioEngine.getLoadedFilePath() == workbench.auditionId)
        state.audioEngine.stop();
    workbench.editor.Reset(std::move(content));
    workbench.selected = 0;
    workbench.track = 0;
    workbench.gesture.reset();
    workbench.playhead = 0;
    workbench.editing = true;
    if (workbench.stopWaveform)
        workbench.stopWaveform->store(true);
    workbench.peaks.clear();
    CheckMissing(workbench);
    OpenTrackWindow(state);
    return true;
}

DraftTime SecondsToDraft(double seconds)
{
    if (!std::isfinite(seconds) || seconds <= 0)
        return 0;
    return std::llround(std::min(seconds, double(DraftTimeLimit) / DraftSecond) * DraftSecond);
}

// Several sounds added at once become one folder of tracks.
bool AddRecordsToDraft(AppState& state, const std::vector<AudioRecord>& records, bool makeNew,
                       DraftTime start, std::optional<std::size_t> singleTrack = std::nullopt)
{
    auto& workbench = Workbench();
    if (records.empty() || records.size() + 1 > DraftTrackLimit)
        return false;
    std::vector<DraftSource> sources;
    for (const auto& record : records) {
        const auto path = Utf8ToPath(record.filePath);
        std::error_code error;
        if (record.filePath.empty() || IsPackagePath(std::string_view(record.filePath)) ||
            !std::filesystem::is_regular_file(path, error)) {
            ReportDraft(state, workbench, L(ClipDraft_InvalidSource), record.fileName);
            return false;
        }
        // The package writer decodes the source itself, so a file that only plays
        // through the Media Foundation fallback would fail later at export time.
        // Probe with the same decoder and refuse the drop instead.
        const auto length = ProbeDraftSource(path);
        if (!length) {
            ReportDraft(state, workbench, L(ClipDraft_InvalidSource), record.fileName);
            return false;
        }
        sources.push_back({record.filePath, path.stem().u8string(), length});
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
    if (!RecoverDraft(workbench))
        ReportDraft(state, workbench, L(ClipDraft_SaveFailed));
    OpenTrackWindow(state);
    return true;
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
    switch (gesture.action) {
    case DraftGesture::Move:
        prospective.start = snapped(original.start + delta);
        gesture.destination = lane;
        break;
    case DraftGesture::Left: {
        const auto shift = std::clamp(snapped(original.start + delta) - original.start,
                                      -original.sourceIn, original.length - 1);
        prospective.start = original.start + shift;
        prospective.sourceIn += shift;
        prospective.length -= shift;
        break;
    }
    case DraftGesture::Right:
        prospective.length = std::clamp(snapped(original.start + original.length + delta) - original.start,
                                        DraftTime{1}, original.sourceLength - original.sourceIn);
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

void PollDraftWaveform(DraftWorkbench& workbench)
{
    if (!workbench.waveformJob.valid() ||
        workbench.waveformJob.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    auto peaks = workbench.waveformJob.get();
    if (!workbench.stopWaveform->load())
        workbench.peaks.insert_or_assign(workbench.waveformPath, std::move(peaks));
    workbench.stopWaveform.reset();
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
    const auto peaks = workbench.peaks.find(clip.path);
    if (peaks == workbench.peaks.end() && !workbench.waveformJob.valid() && !workbench.missing.count(clip.path)) {
        if (workbench.peaks.size() >= DraftClipLimit)
            workbench.peaks.erase(workbench.peaks.begin());
        workbench.waveformPath = clip.path;
        workbench.stopWaveform = std::make_shared<std::atomic<bool>>(false);
        workbench.waveformJob = std::async(std::launch::async,
            [path = clip.path, cancel = workbench.stopWaveform] {
                try {
                    WaveformExtractResult result;
                    if (WaveformExtractor::ExtractMini(path, 768, result, false, cancel.get()))
                        return std::move(result.peaks);
                } catch (...) {}
                return std::vector<float>{};
            });
    }
    const auto middle = (box.headerBottom + box.max.y) * .5f;
    const auto clipWidth = box.max.x - box.min.x;
    draw->AddLine(ImVec2(box.min.x, middle), ImVec2(box.max.x, middle), style.grid);
    if (peaks != workbench.peaks.end() && !peaks->second.empty()) {
        // The waveform shows the level the audition and the export play:
        // clip gain times the fade curves.
        const auto& values = peaks->second;
        const auto columns = static_cast<int>(std::clamp(clipWidth, 1.0f, 1400.0f));
        const auto halfHeight = (box.max.y - box.headerBottom) * .46f;
        auto wave = ImGui::ColorConvertU32ToFloat4(style.wave);
        wave.w = alpha;
        const auto waveColor = ImGui::GetColorU32(wave);
        for (int column = 0; column < columns; ++column) {
            const auto relative = clip.length * column / columns;
            const auto index = std::min(values.size() - 1, static_cast<std::size_t>(
                double(clip.sourceIn + relative) / clip.sourceLength * values.size()));
            const auto level = std::min(1.0, std::abs(values[index]) * DraftGainAt(clip, relative));
            const auto half = std::max(.5f, static_cast<float>(level) * halfHeight);
            const auto x = box.min.x + clipWidth * column / columns + .5f;
            draw->AddLine(ImVec2(x, middle - half), ImVec2(x, middle + half), waveColor);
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


void DrawDraftTrackMenu(AppState& state, DraftWorkbench& workbench);
void DrawDraftClipMenu(AppState& state, DraftWorkbench& workbench);
void DrawDraftFadeMenu(DraftWorkbench& workbench);
void DrawDraftTrackDelete(DraftWorkbench& workbench);

void OpenTrackMenu(DraftWorkbench& workbench, std::size_t track)
{
    workbench.menuTrack = workbench.track = track;
    workbench.trackName = workbench.editor.Content().tracks[track].name;
    if (workbench.editor.TrackOf(workbench.selected) != track)
        workbench.selected = 0;
    ImGui::OpenPopup("##draft-track-actions");
}

void DrawDraftTimeline(AppState& state, DraftWorkbench& workbench, const DraftStyle& style,
                       const DraftMetrics& m, float bodyHeight)
{
    const auto& content = workbench.editor.Content();
    const auto& tracks = content.tracks;
    const auto rows = DraftVisibleTracks(content);
    const auto audible = DraftAudibleTracks(content);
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
    const auto end = DraftEnd(content);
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
    ClipId hoveredClip = 0;
    if (onSurface && inLane)
        for (const auto& clip : tracks[lane].clips)
            if (ImRect(GetClipBox(clip, timeLeft, scale, rowTop(visibleRow), row).min,
                       GetClipBox(clip, timeLeft, scale, rowTop(visibleRow), row).max).Contains(mouse))
                hoveredClip = clip.id;
    if (onSurface && (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right))) {
        const bool rightClick = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        bool hit = false;
        if (inLane) {
            workbench.track = lane;
            for (const auto& clip : tracks[lane].clips) {
                const auto box = GetClipBox(clip, timeLeft, scale, rowTop(visibleRow), row);
                if (!ImRect(box.min, box.max).Contains(mouse))
                    continue;
                hit = true;
                workbench.selected = clip.id;
                const float fromLeft = mouse.x - box.min.x;
                const float fromRight = box.max.x - mouse.x;
                const bool nearFade = std::abs(mouse.y - box.headerBottom) <= 6;
                const bool fadeIn = nearFade && std::abs(fromLeft - clip.fadeIn * scale) <= 7;
                const bool fadeOut = nearFade && std::abs(fromRight - clip.fadeOut * scale) <= 7;
                if (rightClick && (fadeIn || fadeOut)) {
                    workbench.menuClip = clip.id;
                    workbench.menuFadeOut = !(fadeIn && (!fadeOut || fromLeft < fromRight));
                    ImGui::OpenPopup("##draft-fade-shape");
                    break;
                }
                if (rightClick || (box.ShowTools() && box.menu().Contains(mouse))) {
                    workbench.menuClip = clip.id;
                    ImGui::OpenPopup("##draft-clip-actions");
                    break;
                }
                auto action = DraftGesture::Move;
                if (box.ShowTools() && box.gain().Contains(mouse))
                    action = DraftGesture::Gain;
                else if (fadeIn || fadeOut)
                    action = fadeIn && (!fadeOut || fromLeft < fromRight) ? DraftGesture::FadeIn : DraftGesture::FadeOut;
                else if (fromLeft < box.trim)
                    action = DraftGesture::Left;
                else if (fromRight < box.trim)
                    action = DraftGesture::Right;
                if (action != DraftGesture::Move || mouse.y <= box.headerBottom)
                    workbench.gesture = DraftDrag{clip, clip, lane, lane, action, mouse.x, mouse.y, true};
                break;
            }
        }
        if (!hit && !rightClick) {
            if (inLane)
                workbench.selected = 0;
            workbench.playhead = std::min(rawTime, end);
            if (audition && end > 0)
                audio.seekToPosition(static_cast<float>(double(workbench.playhead) / end));
        }
    }
    if (hoveredClip && !workbench.gesture && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        // Double-clicking the gain knob returns the clip to unity gain.
        const auto* clip = workbench.editor.Find(hoveredClip);
        const auto box = GetClipBox(*clip, timeLeft, scale, rowTop(visibleRow), row);
        if (clip->gainDb != 0 && box.ShowTools() && box.gain().Contains(mouse)) {
            auto edit = *clip;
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

    std::vector<AudioRecord> dropped;
    std::optional<std::size_t> dropTrack;
    int dropCount = 0;
    if (ImGui::BeginDragDropTarget()) {
        if (const auto* data = ImGui::AcceptDragDropPayload("AUDIO_FILES", ImGuiDragDropFlags_AcceptBeforeDelivery)) {
            if (data->DataSize > 0 && data->DataSize % sizeof(std::int64_t) == 0) {
                const auto* ids = static_cast<const std::int64_t*>(data->Data);
                const auto count = data->DataSize / sizeof(std::int64_t);
                if (mouse.x >= clipLeft && count < DraftTrackLimit) {
                    dropCount = static_cast<int>(count);
                    if (data->IsDelivery()) {
                        const std::set<std::int64_t> wanted(ids, ids + count);
                        for (const auto& record : state.searchResults)
                            if (wanted.count(record.id))
                                dropped.push_back(record);
                        if (count == 1 && inLane)
                            dropTrack = lane;
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }

    auto* draw = ImGui::GetWindowDrawList();
    draw->PushClipRect(ImVec2(clipLeft, frozenY + ruler), ImVec2(viewRight, start.y + height + 1), true);
    for (std::size_t visible = 0; visible <= rows.size(); ++visible) {
        const auto top = rowTop(visible);
        const bool real = visible < rows.size();
        const auto fill = !real ? style.lane : rows[visible] == workbench.track ? style.selected :
                          DraftIsFolder(content, rows[visible]) ? style.folderLane : style.lane;
        draw->AddRectFilled(ImVec2(clipLeft, top), ImVec2(viewRight, std::min(start.y + height, top + row)), fill);
        draw->AddLine(ImVec2(clipLeft, top), ImVec2(viewRight, top), style.edge);
    }
    DraftTime tick = 500000;
    while (tick * scale < 84)
        tick *= 2;
    while (tick > 62500 && tick * scale > 250)
        tick /= 2;
    for (DraftTime time = 0; time <= span; time += tick / 5) {
        const auto x = std::floor(toX(time)) + .5f;
        if (x >= clipLeft)
            draw->AddLine(ImVec2(x, frozenY + ruler), ImVec2(x, start.y + height), style.grid);
    }
    for (std::size_t visible = 0; visible < rows.size(); ++visible) {
        const auto index = rows[visible];
        for (const auto& clip : tracks[index].clips)
            if (!workbench.gesture || workbench.gesture->original.id != clip.id)
                DrawDraftClip(workbench, style, draw, clip, &tracks[index],
                              GetClipBox(clip, timeLeft, scale, rowTop(visible), row), true, audible[index],
                              clip.id == hoveredClip);
    }
    if (workbench.gesture) {
        const auto& edit = *workbench.gesture;
        const auto visible = edit.destination < tracks.size() && rowOf[edit.destination] >= 0 ?
            static_cast<std::size_t>(rowOf[edit.destination]) : rows.size();
        DrawDraftClip(workbench, style, draw, edit.preview,
                      edit.destination < tracks.size() ? &tracks[edit.destination] : nullptr,
                      GetClipBox(edit.preview, timeLeft, scale, rowTop(visible), row), edit.valid,
                      edit.destination >= tracks.size() || audible[edit.destination], true);
    }
    if (dropCount) {
        const float position = toX(SnapDraftTime(workbench, rawTime, snapDistance));
        draw->AddLine(ImVec2(position, frozenY + ruler), ImVec2(position, start.y + height), style.playhead, 2);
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
        const float nameX = lead + 22;
        ImGui::SetCursorScreenPos(ImVec2(nameX, y));
        ImGui::InvisibleButton("##track-title", ImVec2(std::max(1.0f, clipLeft - nameX - more - 10), m.control + 8));
        if (ImGui::IsItemClicked()) {
            workbench.track = index;
            workbench.selected = 0;
        }
        const ImVec4 nameClip(nameX, y, clipLeft - more - 12, y + row);
        DrawDraftLabel(draw, GetUIFontEmphasis(), nameX, titleCenter, style.text, track.name.c_str(), &nameClip);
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
        ImGui::PopID();
        if (menu || context)
            OpenTrackMenu(workbench, index);
    }
    draw->PopClipRect();
    draw->AddLine(ImVec2(clipLeft, frozenY), ImVec2(clipLeft, start.y + height), style.edge);
    const ImRect trackHeader(viewport, ImVec2(clipLeft, railTop));
    const bool add = DrawDraftColumnTitle(style, m, trackHeader, L(ClipTracks_ColumnTrack), "new-track",
                                          ICON_LC_PLUS, L(ClipDraft_NewTrack), tracks.size() < DraftTrackLimit);
    // End exactly at the canvas bottom: the item spacing below it would
    // otherwise add a scroll range the timeline does not have.
    ImGui::SetCursorScreenPos(ImVec2(afterCanvas.x, start.y + height));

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
    if (add && workbench.editor.AddTrack(L(ClipTracks_ColumnTrack))) {
        workbench.track = tracks.size() - 1;
        workbench.selected = 0;
    }
    DrawDraftTrackMenu(state, workbench);
    DrawDraftTrackDelete(workbench);
    DrawDraftClipMenu(state, workbench);
    DrawDraftFadeMenu(workbench);
    ImGui::EndChild();
    if (!dropped.empty() && dropped.size() == static_cast<std::size_t>(dropCount))
        AddRecordsToDraft(state, dropped, false, SnapDraftTime(workbench, rawTime, snapDistance), dropTrack);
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
    if (ImGui::MenuItem(L(ClipDraft_Resume), nullptr, false, !workbench.editing && workbench.editor.Revision() > 0)) {
        workbench.editing = true;
        CheckMissing(workbench);
    }
    if (ImGui::MenuItem(L(ClipDraft_Save), nullptr, false, workbench.editing))
        SaveDraftFromWindow(state, workbench);
    if (ImGui::MenuItem(L(ClipDraft_ActionExport), nullptr, false,
                        workbench.editing && DraftEnd(workbench.editor.Content()) > 0))
        workbench.requestExport = true;
    if (ImGui::MenuItem(L(ClipDraft_ViewPackage), nullptr, !workbench.editing, workbench.editing)) {
        if (state.audioEngine.getLoadedFilePath() == workbench.auditionId)
            state.audioEngine.stop();
        workbench.editing = false;
        workbench.gesture.reset();
    }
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
    workbench.exportingPath = path;
    workbench.cancel = std::make_shared<std::atomic<bool>>(false);
    workbench.status = L(ClipDraft_Exporting);
    workbench.exportJob = std::async(std::launch::async,
        [destination = Utf8ToPath(path), content = std::move(content), cancel = workbench.cancel,
         rate = workbench.useSourceRate ? 0u : 48000u] {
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
        ReportDraft(state, workbench, L(ClipPack_Failed), result.detail);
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

void ExportRow(const char* label, const char* value, float labelWidth, ImU32 muted)
{
    ImGui::PushStyleColor(ImGuiCol_Text, muted);
    ImGui::TextUnformatted(label);
    ImGui::PopStyleColor();
    ImGui::SameLine(labelWidth);
    ImGui::TextWrapped("%s", value);
}

void DrawDraftExport(AppState& state, DraftWorkbench& workbench, const DraftStyle& style)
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
    if (!aura::ui::BeginAlertDialog(title, title))
        return;
    const auto& content = workbench.editor.Content();
    int clips = 0, folders = 0, curved = 0, filled = 0;
    for (std::size_t index = 0; index < content.tracks.size(); ++index) {
        const auto& track = content.tracks[index];
        clips += static_cast<int>(track.clips.size());
        filled += track.clips.empty() ? 0 : 1;
        folders += DraftIsFolder(content, index) ? 1 : 0;
        for (const auto& clip : track.clips)
            curved += (clip.fadeIn && clip.fadeInShape != FadeShape::Linear) ||
                      (clip.fadeOut && clip.fadeOutShape != FadeShape::Linear);
    }
    const float labelWidth = std::max({ImGui::CalcTextSize(L(ClipDraft_PackageName)).x,
                                       ImGui::CalcTextSize(L(ClipDraft_ExportTarget)).x,
                                       ImGui::CalcTextSize(L(ClipDraft_Treatment)).x,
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
#ifdef _WIN32
        if (ImGui::Selectable(L(ClipDraft_TargetReaper), workbench.reaperTarget))
            workbench.reaperTarget = true;
#endif
        if (ImGui::Selectable(L(ClipDraft_TargetNuendo), !workbench.reaperTarget))
            workbench.reaperTarget = false;
        ImGui::EndCombo();
    }
#ifndef _WIN32
    workbench.reaperTarget = false;
#endif
    if (!workbench.reaperTarget) {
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
    }
    ImGui::Separator();
    char scope[96];
    std::snprintf(scope, sizeof(scope), L(ClipDraft_ScopeFmt), workbench.reaperTarget ?
                  static_cast<int>(content.tracks.size()) : filled, clips);
    ExportRow(L(ClipDraft_Scope), scope, labelWidth, style.muted);
    ExportRow(L(ClipDraft_Media), workbench.reaperTarget ? L(ClipDraft_ReaperMedia) : L(ClipDraft_NuendoMedia),
              labelWidth, style.muted);
    ExportRow(L(ClipDraft_Treatment), workbench.reaperTarget ? L(ClipDraft_ReaperTreatment) :
              L(ClipDraft_NuendoTreatment), labelWidth, style.muted);
    if (folders)
        ExportRow(L(ClipDraft_Folders), workbench.reaperTarget ? L(ClipDraft_ReaperFolders) :
                  L(ClipDraft_NuendoFolders), labelWidth, style.muted);
    if (curved)
        ExportRow(L(ClipDraft_Curves), workbench.reaperTarget ? L(ClipDraft_ReaperCurves) :
                  L(ClipDraft_NuendoCurves), labelWidth, style.muted);
    ExportRow("M / S", L(ClipDraft_AuditionOnly), labelWidth, style.muted);
    ImGui::Separator();
    const bool hasAudio = DraftEnd(content) > 0 && workbench.missing.empty() && !problem;
    if (!workbench.missing.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetColorU32(ImGuiCol_PlotHistogramHovered));
        ImGui::TextWrapped("%s: %s", L(ClipDraft_Missing),
                           FileNameOf(*workbench.missing.begin()));
        ImGui::PopStyleColor();
    }
    if (workbench.reaperTarget) {
#ifdef _WIN32
        DraftButton(L(ClipDraft_DragReaper), ICON_LC_UPLOAD, false, hasAudio, L(ClipDraft_ReaperDropHint),
                    aura::ui::ButtonVariant::PrimaryTransfer);
        if (hasAudio && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            auto transfer = NewWaveDirectory();
            if (transfer) {
                transfer->file = transfer->directory / "arrangement.harkenreaper";
                auto exported = content;
                exported.title = workbench.exportName;
                if (SaveDraft(transfer->file, exported))
                    StartClipPackageDrag(transfer->file.u8string(), true);
                else
                    ReportDraft(state, workbench, L(ClipDraft_SaveFailed));
            }
        }
        ImGui::PushStyleColor(ImGuiCol_Text, style.muted);
        ImGui::TextWrapped("%s", L(ClipDraft_ReaperDropHint));
        ImGui::PopStyleColor();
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
        if (workbench.outputRevision == workbench.editor.Revision() && !workbench.writtenPath.empty() &&
            !workbench.exportJob.valid()) {
            std::error_code error;
            const bool exists = std::filesystem::is_regular_file(Utf8ToPath(workbench.writtenPath), error);
            ImGui::TextUnformatted(FileNameOf(workbench.writtenPath));
            DraftButton(L(ClipDraft_DragNuendo), ICON_LC_UPLOAD, false, exists);
            if (exists && ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                StartClipPackageDrag(workbench.writtenPath);
            ImGui::SameLine();
            if (DraftButton(L(ClipDraft_Reveal), ICON_LC_FOLDER_OPEN, false, exists))
                Platform::OpenInFileManager(workbench.writtenPath);
        }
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
                    workbench.peaks.erase(current.path);
            }
        }
        ImGui::PopID();
    }
    ImGui::PopItemWidth();
    ImGui::EndGroup();
    ImGui::PopStyleVar();
}

enum class DraftAction { Rewind, Play, Stop, Undo, Redo, Split, TrimLeft, TrimRight, FadeIn, FadeOut,
                         Cut, Copy, Paste, Delete, Left, Right, ZoomOut, ZoomIn };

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
    {DraftAction::ZoomIn, LStr::ClipDraft_ZoomIn, 0, ImGuiKey_T, nullptr, "T"}
};
#undef DRAFT_MOD

const DraftBinding& DraftBindingFor(DraftAction action)
{
    return kDraftBindings[static_cast<std::size_t>(action)];
}

std::string BindingText(const DraftBinding& binding)
{
    std::string text = binding.display ? binding.display : "";
    if (binding.singleDisplay) {
        if (!text.empty())
            text += " / ";
        text += u8"A–Z ";
        text += binding.singleDisplay;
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
        if (ImGui::MenuItem(L(ClipDraft_DeleteTrack))) {
            if (DraftBranchEnd(content, index) == index + 1 && tracks[index].clips.empty())
                workbench.editor.RemoveTrack(index);
            else
                workbench.requestTrackDelete = true;
        }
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
        workbench.editor.RemoveTrack(index);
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
            workbench.editor.AddTrack(L(ClipTracks_ColumnTrack))) {
            workbench.track = workbench.editor.Content().tracks.size() - 1;
            workbench.selected = 0;
        }
        if (ImGui::MenuItem(L(ClipDraft_AddChild), u8"—", false, room && current) &&
            workbench.editor.AddChildTrack(workbench.track, L(ClipTracks_ColumnTrack)))
            workbench.track = DraftBranchEnd(workbench.editor.Content(), workbench.track) - 1;
        if (ImGui::MenuItem(L(ClipDraft_WrapTrack), u8"—", false, room && current))
            workbench.editor.WrapTrack(workbench.track, L(ClipDraft_Group));
        if (ImGui::MenuItem(L(ClipDraft_DeleteTrack), u8"—", false, current)) {
            workbench.menuTrack = workbench.track;
            if (DraftBranchEnd(workbench.editor.Content(), workbench.track) == workbench.track + 1 &&
                tracks[workbench.track].clips.empty())
                workbench.editor.RemoveTrack(workbench.track);
            else
                workbench.requestTrackDelete = true;
        }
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

void DrawCheckMark(ImDrawList* draw, ImVec2 min, float size, bool checked, const DraftStyle& style)
{
    const ImVec2 max(min.x + size, min.y + size);
    if (checked) {
        draw->AddRectFilled(min, max, ImGui::GetColorU32(style.accent), 3);
        const auto ink = ImGui::GetColorU32(TransportContrast::ForSurface(
            ImGui::GetStyleColorVec4(ImGuiCol_Text), style.accent, 4.5f));
        const ImVec2 points[] = {ImVec2(min.x + size * .24f, min.y + size * .52f),
                                 ImVec2(min.x + size * .43f, min.y + size * .7f),
                                 ImVec2(min.x + size * .77f, min.y + size * .31f)};
        draw->AddPolyline(points, 3, ink, ImDrawFlags_None, 1.7f);
    } else {
        draw->AddRect(min, max, style.muted, 3, ImDrawFlags_None, 1.2f);
    }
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
    const auto lower = [](std::string value) {
        for (auto& letter : value)
            letter = static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
        return value;
    };
    const auto query = lower(workbench.libraryQuery);
    std::vector<const AudioRecord*> visible;
    std::vector<const AudioRecord*> selected;
    for (const auto& record : state.searchResults) {
        if (record.filePath.empty() || IsPackagePath(std::string_view(record.filePath)))
            continue;
        if (workbench.librarySelection.count(record.filePath))
            selected.push_back(&record);
        if (query.empty() || lower(record.fileName).find(query) != std::string::npos)
            visible.push_back(&record);
    }
    const float footer = m.control + 2 * metrics::kGap8;
    const float listTop = ImGui::GetCursorScreenPos().y + metrics::kGap4;
    const float rowHeight = std::round(m.control + metrics::kGap8);
    const float listHeight = std::clamp(rowHeight * static_cast<float>(visible.size()),
                                        1.0f, std::max(1.0f, bottom - footer - listTop));
    ImGui::SetCursorScreenPos(ImVec2(origin.x, listTop));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
    ImGui::BeginChild("##draft-asset-list", ImVec2(width, listHeight));
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(visible.size()), rowHeight);
    while (clipper.Step()) {
        for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
            const auto& record = *visible[index];
            const bool checked = workbench.librarySelection.count(record.filePath) != 0;
            ImGui::PushID(record.filePath.c_str());
            const auto pos = ImGui::GetCursorScreenPos();
            const float rowWidth = ImGui::GetContentRegionAvail().x;
            ImGui::PushStyleColor(ImGuiCol_Header, style.selected);
            ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0, .5f));
            if (ImGui::Selectable("##asset", checked, 0, ImVec2(rowWidth, rowHeight))) {
                if (checked)
                    workbench.librarySelection.erase(record.filePath);
                else if (workbench.librarySelection.size() + 1 < DraftTrackLimit)
                    workbench.librarySelection.insert(record.filePath);
            }
            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
            if (ImGui::BeginDragDropSource()) {
                std::vector<std::int64_t> ids;
                if (checked) {
                    for (const auto* item : selected)
                        ids.push_back(item->id);
                }
                if (ids.empty())
                    ids.push_back(record.id);
                ImGui::SetDragDropPayload("AUDIO_FILES", ids.data(), ids.size() * sizeof(ids.front()), ImGuiCond_Once);
                if (ids.size() == 1)
                    ImGui::TextUnformatted(record.fileName.c_str());
                else
                    ImGui::Text(L(ClipDraft_CountFmt), static_cast<int>(ids.size()));
                ImGui::EndDragDropSource();
            }
            if (ImGui::IsItemHovered())
                aura::ui::Tooltip(record.fileName.c_str());
            auto* rows = ImGui::GetWindowDrawList();
            const float box = std::round(line * .9f);
            const float center = pos.y + rowHeight * .5f;
            DrawCheckMark(rows, ImVec2(pos.x + m.inset, std::round(center - box * .5f)), box, checked, style);
            const float textY = std::round(center - line * .5f);
            rows->AddText(ImVec2(pos.x + m.inset + box + 8, textY), style.muted, ICON_LC_FILE_AUDIO);
            char time[48];
            std::snprintf(time, sizeof(time), "%.3f s", double(record.durationSeconds));
            ImGui::PushFont(GetUIFontMono());
            const auto timeWidth = ImGui::CalcTextSize(time).x;
            const auto timeX = pos.x + rowWidth - m.inset - timeWidth;
            rows->AddText(ImVec2(timeX, textY), style.muted, time);
            ImGui::PopFont();
            const float nameX = pos.x + m.inset + box + 30;
            const ImVec4 nameClip(nameX, pos.y, std::max(nameX, timeX - 8), pos.y + rowHeight);
            rows->AddText(ImGui::GetFont(), ImGui::GetFontSize(), ImVec2(nameX, textY), style.text,
                          record.fileName.c_str(), nullptr, 0, &nameClip);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
    const float actionY = std::round(listTop + listHeight + metrics::kGap8);
    ImGui::SetCursorScreenPos(ImVec2(origin.x + m.inset, actionY));
    if (DraftButton(L(ClipDraft_AddToPackage), ICON_LC_PLUS, false, !selected.empty())) {
        std::vector<AudioRecord> records;
        for (const auto* source : selected)
            records.push_back(*source);
        AddRecordsToDraft(state, records, false, workbench.playhead);
    }
    const float buttonRight = ImGui::GetItemRectMax().x;
    const float center = (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * .5f;
    char count[64];
    std::snprintf(count, sizeof(count), L(ClipDraft_CountFmt), static_cast<int>(selected.size()));
    const float after = std::min(buttonRight + metrics::kGap8,
                                 origin.x + width - metrics::kGap4 - ImGui::CalcTextSize(count).x);
    if (after >= buttonRight + metrics::kGap4)
        DrawDraftLabel(draw, ImGui::GetFont(), after, center, style.muted, count);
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
    if (DraftButton(L(ClipDraft_Library), ICON_LC_FOLDER_OPEN))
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
    DrawDraftExport(state, workbench, style);

    if (workbench.focusedFrame == ImGui::GetFrameCount() && !workbench.gesture &&
        !ImGui::GetIO().WantTextInput && !ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId)) {
        if (const auto action = PressedDraftAction(workbench.singleKeys))
            RunDraftAction(state, workbench, *action);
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
    auto& workbench = Workbench();
    PollDraftExport(state, workbench);
    const auto previous = workbench.editor.Revision();
    DrawDraftMenuBar(state, workbench);
    if (workbench.editing) {
        DrawWorkbench(state, workbench, previous);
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

void DrawDraftContextItems(AppState& state, const std::vector<AudioRecord>& records)
{
    if (records.empty())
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
