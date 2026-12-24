#pragma once

#include "Analysis.h"
#include "Capture.h"
#include "Export.h"

#include <harken_plugin.h>

#include <deque>
#include <future>
#include <string_view>

namespace harken::loopback {

// Everything this plugin asks Harken for.
struct Harken {
    explicit Harken(const HkHostApi& api);
    bool Complete() const;

    const HkHost* host;
    void (*log)(const HkHost*, int32_t, const char*);
    const HkLook* look;
    const HkCanvas* canvas;
    const HkInput* input;
    const HkMenu* menu;
    const HkDrag* drag;
    const HkSpectrogram* spectrogram;
    const HkSettings* settings;
    const HkFiles* files;
    const HkLibrary* library;
    const HkPlayer* player;
};

class Panel {
public:
    explicit Panel(const Harken& harken);
    ~Panel();

    void Draw(const HkPanelFrame& frame);
    void Tick();
    int32_t Stop();
    void Closed() { capture_.Stop(); }
    void Dropped(int32_t target, int64_t playlist);

    void SettingChanged(std::string_view key, const std::string& value);
    bool Source(uint32_t index, Endpoint& choice); // what can be recorded, the system default first
    std::string Info(std::string_view key) const;

private:
    enum class Route { Save, Library, Preview, Audition };
    enum class Answer { Waiting, Stay, GoOn };

    struct Transfer {
        Route route = Route::Save;
        std::string library;
        int64_t playlist = 0;
        Range range;
        std::vector<std::filesystem::path> files;
    };

    // The selection as a WAV, written ahead so that a drag can leave Harken without waiting.
    struct PreparedDrag {
        std::atomic_bool cancelled{false};
        ExportResult result;
        bool delivered = false;

        ~PreparedDrag() {
            if (delivered) return;
            std::error_code error;
            for (const auto& file : result.files) std::filesystem::remove(file, error);
        }
    };

    struct CachedTile {
        AnalysisTile data;
        uint64_t image = 0;
        bool spectrum = false;
    };

    void DrawTimeline(const Timeline& timeline, const HkRect& area, const HkRect& controls);
    std::vector<Range> DrawAnalysis(const Timeline& timeline, Range view, bool rolling, bool spectrum, Frame peakStep,
                                    const HkRect& area, float waveTop);
    float DrawNotice(const char* text, const HkRect& room);
    void DrawControls(const HkRect& area, float gap, bool recorded);
    void DrawMenu();
    void OpenMenu();

    void Record();
    void Discard();
    Answer Settle();
    bool Unsaved() const;
    void Saved(Range range) { if (!range.begin) saved_ = std::max(saved_, range.end); }

    void Select(Range frames, const Timeline& timeline);
    void PickUp(Range frames, const Timeline& timeline);
    void Save(const Clip& clip);
    void Audition(const Clip& clip, Route route);
    void AddToLibrary(const Clip& clip, int64_t playlist);
    bool AddFiles(const Transfer& transfer);
    void Queue(const Clip& clip, Route route, const std::filesystem::path& file, std::string library = {},
               int64_t playlist = 0, std::filesystem::path fallback = {});
    void FinishTransfer();
    void ForgetPreviews();

    void PrepareDrag();
    void TryDrag();
    void DropPrepared();
    void ClearTiles();

    const char* Text(const char* key) const { return harken_.look->text(harken_.host, key); }
    uint32_t Color(int32_t role, float opacity = 1.0f) const { return harken_.look->color(harken_.host, role, opacity); }
    std::string Setting(const char* key) const;
    std::filesystem::path DataFolder();
    std::filesystem::path ExportFolder() const;
    HkDragCard Card() const;
    void Log(const char* format, ...) const;

    const Harken harken_;
    Capture capture_;
    std::vector<Endpoint> sources_;
    int display_ = 0; // 0 both, 1 spectrogram, 2 waveform
    const char* message_ = nullptr; // a key in locale/
    CaptureError reported_ = CaptureError::None;

    std::optional<Clip> selected_;
    std::optional<Clip> pinned_; // what was there when selecting began; recording goes on meanwhile
    Range preview_, pinView_;
    Frame anchor_ = 0;
    bool pinRolling_ = false;
    Range zoom_;
    bool wasRolling_ = false;

    std::vector<float> peaks_; // of what is picked up, for the card that follows the pointer
    HkRect source_{};
    bool dragging_ = false;
    float dragX_ = 0, dragY_ = 0;
    bool prepare_ = false;
    std::shared_ptr<PreparedDrag> prepared_;
    std::optional<Clip> audition_; // held with the right button
    bool auditionMoving_ = false;

    std::vector<HkMenuItem> items_; // as of when the menu opened
    std::deque<std::string> labels_;
    std::vector<int64_t> playlists_;
    std::vector<Peak> wave_; // of every pixel in this frame
    std::vector<HkRect> bars_;

    std::deque<CachedTile> tiles_;
    bool replaceAnalysis_ = false;
    bool pendingSpectrum_ = false;

    bool recording_ = false;
    Frame saved_ = 0; // how much has been exported, counted from the beginning
    bool again_ = false; // Record was pressed while something is unsaved
    bool cleaned_ = false;
    Transfer transfer_;
    std::optional<Transfer> retry_;
    std::vector<std::filesystem::path> previews_;
    std::chrono::steady_clock::time_point exportStart_{};
    std::atomic_bool cancelExport_{false};

    // Last, so that they end first.
    std::future<AnalysisTile> analysisJob_;
    std::future<void> dragJob_;
    std::future<ExportResult> job_;
};

}
