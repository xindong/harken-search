#include "Panel.h"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace harken::loopback {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr char kName[] = "Harken Loopback";
constexpr float kDragBand = 0.15f; // of the height, the same as in the main waveform
constexpr size_t kTiles = 24;

enum Item { kSave = 1, kPreview, kImport, kPlaylistMenu, kRetry, kPlaylist = 100 };

template <class T>
bool Done(const std::future<T>& job) { return job.wait_for(0s) == std::future_status::ready; }

// Harken copies text into our buffer.
template <class Call>
std::string Read(Call&& call) {
    char text[4096]{};
    call(text, static_cast<uint32_t>(sizeof(text)));
    return text;
}

bool Contains(const HkRect& area, float x, float y) {
    return x >= area.x && y >= area.y && x < area.x + area.w && y < area.y + area.h;
}

std::string NewName() {
    SYSTEMTIME time{};
    GetLocalTime(&time);
    static unsigned serial = 0;
    char name[96];
    std::snprintf(name, sizeof(name), "%s %04u-%02u-%02u %02u%02u%02u-%03u-%u", kName,
                  time.wYear, time.wMonth, time.wDay, time.wHour, time.wMinute, time.wSecond, time.wMilliseconds, ++serial);
    return name;
}

ExportResult Write(const Clip& clip, const fs::path& file, bool createParent, const std::atomic_bool* cancelled) {
    try {
        if (createParent) {
            std::error_code error;
            fs::create_directories(file.parent_path(), error);
            if (error) return {{}, "destination"};
        }
        return ExportWave(clip, file, kMaxWavFrames, cancelled);
    } catch (...) {
        return {{}, "export"};
    }
}

const char* ErrorKey(CaptureError error) {
    switch (error) {
    case CaptureError::None: return nullptr;
    case CaptureError::Endpoint: return "source-missing";
    case CaptureError::Format: return "format-unsupported";
    case CaptureError::Disconnected: return "disconnected";
    case CaptureError::Write: return "disk";
    default: return "start-failed";
    }
}

}

Harken::Harken(const HkHostApi& api) : host(api.host), log(api.log) {
    const auto find = [&](auto*& ability, const char* name) {
        ability = static_cast<std::remove_reference_t<decltype(ability)>>(api.get_capability(api.host, name));
    };
    find(look, "harken.look/1");
    find(canvas, "harken.canvas/1");
    find(input, "harken.input/1");
    find(menu, "harken.menu/1");
    find(drag, "harken.drag/1");
    find(spectrogram, "harken.spectrogram/1");
    find(settings, "harken.settings/1");
    find(files, "harken.files/1");
    find(library, "harken.library/1");
    find(player, "harken.player/1");
}

bool Harken::Complete() const {
    return look && canvas && input && menu && drag && spectrogram && settings && files && library && player;
}

Panel::Panel(const Harken& harken) : harken_(harken) { SettingChanged("display", Setting("display")); }

Panel::~Panel() {
    cancelExport_ = true;
    DropPrepared();
    ClearTiles();
    std::error_code error; // one that is still in the main waveform cannot go yet
    for (const auto& file : previews_) fs::remove(file, error);
}

void Panel::Log(const char* format, ...) const {
    char text[512];
    va_list arguments;
    va_start(arguments, format);
    std::vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    harken_.log(harken_.host, HK_LOG_INFO, text);
}

// ---- settings ----------------------------------------------------------------

std::string Panel::Setting(const char* key) const {
    return Read([&](char* out, uint32_t cap) { harken_.settings->get(harken_.host, key, out, cap); });
}

void Panel::SettingChanged(std::string_view key, const std::string& value) {
    if (key == "display") display_ = value == "1" ? 1 : value == "2" ? 2 : 0;
}

bool Panel::Source(uint32_t index, Endpoint& choice) {
    if (index == 0) {
        sources_ = Capture::Endpoints();
        sources_.insert(sources_.begin(), {"", Text("source-default")});
        const auto chosen = Setting("source");
        if (std::none_of(sources_.begin(), sources_.end(), [&](const Endpoint& source) { return source.id == chosen; }))
            sources_.push_back({chosen, Text("source-gone")});
    }
    if (index >= sources_.size()) return false;
    choice = sources_[index];
    return true;
}

std::string Panel::Info(std::string_view key) const {
    if (key == "output") return Read([&](char* out, uint32_t cap) { harken_.player->output_name(harken_.host, out, cap); });
    if (key == "format") return "WAV / 48 kHz / 24-bit / 2 ch";
    if (key == "amplitude") {
        char text[32];
        std::snprintf(text, sizeof(text), "%.2f \xC3\x97", harken_.player->waveform_scale(harken_.host));
        return text;
    }
    return {};
}

// ---- files -------------------------------------------------------------------

fs::path Panel::DataFolder() {
    const auto folder = fs::u8path(Read([&](char* out, uint32_t cap) { harken_.files->data_folder(harken_.host, out, cap); }));
    if (!cleaned_ && !folder.empty()) {
        // Recordings and previews in here are temporary. A crash leaves them behind.
        cleaned_ = true;
        std::error_code error;
        const auto yesterday = fs::file_time_type::clock::now() - 24h;
        for (fs::directory_iterator file(folder, error), end; !error && file != end; file.increment(error)) {
            std::error_code ignored;
            if (file->is_regular_file(ignored) && file->last_write_time(ignored) < yesterday) fs::remove(file->path(), ignored);
        }
    }
    return folder;
}

fs::path Panel::ExportFolder() const {
    return fs::u8path(Read([&](char* out, uint32_t cap) { harken_.files->export_folder(harken_.host, out, cap); }));
}

// ---- recording ---------------------------------------------------------------

bool Panel::Unsaved() const {
    const auto timeline = capture_.Audio().View();
    return !saved_ && !timeline.capacity && timeline.bounds.Size();
}

void Panel::Record() {
    if (job_.valid() || capture_.Busy()) return;
    const auto mode = Setting("mode");
    const unsigned seconds = mode == "0" ? 0 : mode == "120" ? 120 : 60;
    fs::path scratch;
    if (!seconds) {
        scratch = DataFolder();
        if (scratch.empty()) {
            message_ = "disk";
            return;
        }
        scratch /= NewName() + ".pcm";
    }
    message_ = nullptr;
    reported_ = CaptureError::None;
    DropPrepared();
    selected_.reset();
    pinned_.reset();
    preview_ = {};
    zoom_ = {};
    wasRolling_ = false;
    ClearTiles();
    saved_ = false;
    Log("Recording, %u seconds", seconds);
    recording_ = capture_.Start({Setting("source"), seconds, scratch});
}

void Panel::Discard() {
    DropPrepared();
    ClearTiles();
    selected_.reset();
    pinned_.reset();
    capture_.Audio().Clear();
}

// What was recorded without a time limit and is not saved yet is for the user to decide about.
Panel::Answer Panel::Settle() {
    if (capture_.Busy()) return Answer::Waiting;
    if (job_.valid()) {
        if (std::chrono::steady_clock::now() - exportStart_ < 500ms) return Answer::Waiting;
        const char* const buttons[]{Text("cancel-export")};
        if (!harken_.menu->confirm(harken_.host, "exporting", Text("exporting"), nullptr, buttons, 1)) return Answer::Waiting;
        cancelExport_ = true;
        return Answer::Stay;
    }
    if (!Unsaved()) return Answer::GoOn;
    const char* const buttons[]{Text("cancel"), Text("discard"), Text("save")};
    switch (harken_.menu->confirm(harken_.host, "unsaved", Text("unsaved"), message_ ? Text(message_) : nullptr, buttons, 3)) {
    case 1: return Answer::Stay;
    case 2: Discard(); return Answer::GoOn;
    case 3:
        if (const auto clip = capture_.Audio().FreezeCurrent()) Save(*clip);
        break;
    }
    return Answer::Waiting;
}

int32_t Panel::Stop() {
    again_ = false;
    capture_.Stop();
    const auto answer = Settle();
    return answer == Answer::GoOn ? HK_STOPPED : answer == Answer::Stay ? HK_STOP_CANCELLED : HK_STOP_WAIT;
}

// ---- exporting ---------------------------------------------------------------

void Panel::Queue(const Clip& clip, Route route, const fs::path& file, std::string library, int64_t playlist, fs::path fallback) {
    if (job_.valid()) return;
    const auto current = capture_.Audio().View();
    const bool whole = !current.capacity && current.bounds.begin == clip.Bounds().begin && current.bounds.end == clip.Bounds().end;
    transfer_ = {route, std::move(library), playlist, whole, {}};
    message_ = nullptr;
    cancelExport_ = false;
    exportStart_ = std::chrono::steady_clock::now();
    try {
        job_ = std::async(std::launch::async, [clip, file, route, fallback = std::move(fallback), cancel = &cancelExport_] {
            auto result = Write(clip, file, route != Route::Save, cancel);
            if (result.files.empty() && !fallback.empty() && fallback != file &&
                (result.error == "destination" || result.error == "write" || result.error == "publish"))
                result = Write(clip, fallback, true, cancel);
            return result;
        });
    } catch (...) {
        message_ = "save-failed";
    }
}

void Panel::Save(const Clip& clip) {
    if (job_.valid()) return;
    const auto name = NewName() + ".wav";
    const auto path = Read([&](char* out, uint32_t cap) { harken_.files->ask_save(harken_.host, name.c_str(), out, cap); });
    if (!path.empty()) Queue(clip, Route::Save, fs::u8path(path));
}

void Panel::Audition(const Clip& clip, Route route) {
    const auto folder = DataFolder();
    if (folder.empty()) message_ = "save-failed";
    else Queue(clip, route, folder / (NewName() + ".wav"));
}

void Panel::AddToLibrary(int64_t playlist) {
    auto library = Read([&](char* out, uint32_t cap) { harken_.library->current(harken_.host, out, cap); });
    if (!selected_ || library.empty()) return;
    dragging_ = false;
    DropPrepared();
    const auto name = NewName() + ".wav";
    Queue(*selected_, Route::Library, fs::u8path(Setting("folder")) / name, std::move(library), playlist, ExportFolder() / name);
}

bool Panel::AddFiles(const Transfer& transfer) {
    std::vector<std::string> names;
    std::vector<const char*> paths;
    for (const auto& file : transfer.files) names.push_back(file.u8string());
    for (const auto& name : names) paths.push_back(name.c_str());
    const auto count = static_cast<uint32_t>(paths.size());
    return harken_.library->add_files(harken_.host, transfer.library.c_str(), paths.data(), count, transfer.playlist) ==
           static_cast<int32_t>(count);
}

void Panel::FinishTransfer() {
    if (!job_.valid() || !Done(job_)) return;
    auto result = job_.get();
    if (result.error == "cancelled") return;
    if (result.files.empty()) {
        message_ = result.error == "exists" ? "file-exists" : "save-failed";
        Log("Export failed: %s", result.error.c_str());
        return;
    }
    transfer_.files = std::move(result.files);
    switch (transfer_.route) {
    case Route::Save:
        saved_ = saved_ || transfer_.whole;
        break;
    case Route::Library:
        saved_ = saved_ || transfer_.whole;
        if (AddFiles(transfer_)) break;
        retry_ = transfer_;
        message_ = "import-failed";
        break;
    case Route::Preview:
    case Route::Audition:
        previews_.insert(previews_.end(), transfer_.files.begin(), transfer_.files.end());
        harken_.player->load(harken_.host, transfer_.files.front().u8string().c_str(), transfer_.route == Route::Preview);
        break;
    }
}

// A preview goes once the main waveform shows something else.
void Panel::ForgetPreviews() {
    if (previews_.size() < 2) return;
    const auto loaded = fs::u8path(Read([&](char* out, uint32_t cap) { harken_.player->loaded(harken_.host, out, cap); }));
    const auto last = previews_.end() - 1;
    previews_.erase(std::remove_if(previews_.begin(), last, [&](const fs::path& file) {
        std::error_code error;
        return file != loaded && fs::remove(file, error);
    }), last);
}

// ---- dragging ----------------------------------------------------------------

void Panel::DropPrepared() {
    prepare_ = false;
    if (prepared_) prepared_->cancelled = true;
    prepared_.reset();
}

void Panel::PrepareDrag() {
    if (dragJob_.valid()) {
        if (!Done(dragJob_)) return;
        dragJob_.get();
    }
    if (!prepare_ || !selected_ || prepared_) return;
    prepare_ = false;
    auto pending = std::make_shared<PreparedDrag>();
    const auto file = ExportFolder() / (NewName() + ".wav");
    try {
        dragJob_ = std::async(std::launch::async, [pending, clip = *selected_, file] {
            pending->result = Write(clip, file, true, &pending->cancelled);
        });
        prepared_ = std::move(pending);
    } catch (...) {
        message_ = "save-failed";
    }
}

HkDragCard Panel::Card() const {
    return {sizeof(HkDragCard), kName, source_, peaks_.data(), static_cast<uint32_t>(peaks_.size())};
}

void Panel::TryDrag() {
    if (!dragging_) return;
    HkPointer pointer{sizeof(HkPointer)};
    harken_.input->pointer(harken_.host, &pointer);
    if (!(pointer.down & HK_MOUSE_LEFT)) {
        dragging_ = false;
        return;
    }
    if ((!band_ && !pointer.outside_harken) || !harken_.input->is_drag(harken_.host, pointer.x - dragX_, pointer.y - dragY_) ||
        !prepared_ || dragJob_.valid()) return;
    dragging_ = false;
    const auto prepared = prepared_;
    if (prepared->result.files.empty()) {
        message_ = "save-failed";
        Log("Drag failed: %s", prepared->result.error.c_str());
        DropPrepared();
        return;
    }
    std::vector<std::string> names;
    std::vector<const char*> paths;
    for (const auto& file : prepared->result.files) names.push_back(file.u8string());
    for (const auto& name : names) paths.push_back(name.c_str());
    const auto card = Card();
    if (!harken_.drag->files(harken_.host, paths.data(), static_cast<uint32_t>(paths.size()), &card)) return;
    prepared->delivered = true;
    const auto current = capture_.Audio().View();
    saved_ = saved_ || (selected_ && !current.capacity && current.bounds.begin == selected_->Bounds().begin &&
                        current.bounds.end == selected_->Bounds().end);
}

void Panel::Dropped(int32_t target, int64_t playlist) {
    if (target == HK_DROP_PLAYER) {
        if (audition_) Audition(*audition_, Route::Audition);
    } else {
        AddToLibrary(target == HK_DROP_PLAYLIST ? playlist : 0);
    }
}

// ---- once per frame ----------------------------------------------------------

void Panel::Tick() {
    const auto error = capture_.Error();
    if (error != CaptureError::None && error != reported_) {
        reported_ = error;
        Log("Recording stopped: error=%d, HRESULT=0x%08lX", static_cast<int>(error), static_cast<unsigned long>(capture_.StatusCode()));
    }
    if (std::exchange(recording_, capture_.Busy()) && !recording_) {
        const auto timeline = capture_.Audio().View();
        Log("Recorded %llu frames at %u Hz", static_cast<unsigned long long>(timeline.bounds.Size()), timeline.rate);
    }
    if (dragging_ || pinned_ || audition_) {
        HkPointer pointer{sizeof(HkPointer)};
        harken_.input->pointer(harken_.host, &pointer);
        if (harken_.input->escape_pressed(harken_.host)) {
            dragging_ = false;
            pinned_.reset();
            audition_.reset();
        }
        if (!(pointer.down & HK_MOUSE_RIGHT)) audition_.reset();
    }
    PrepareDrag();
    TryDrag();
    FinishTransfer();
    ForgetPreviews();
    if (!again_) return;
    const auto answer = Settle();
    if (answer == Answer::Waiting) return;
    again_ = false;
    if (answer == Answer::GoOn) Record();
}

// ---- drawing -----------------------------------------------------------------

void Panel::Draw(const HkPanelFrame& frame) {
    auto area = frame.area;
    if (const char* key = message_ ? message_ : ErrorKey(capture_.Error())) {
        const char* text = Text(key);
        const float margin = 12 * frame.scale, width = std::max(1.0f, area.w - 2 * margin);
        float height = 0;
        harken_.canvas->text_size(harken_.host, text, width, nullptr, &height);
        harken_.canvas->text(harken_.host, area.x + margin, area.y + margin / 2, width, Color(HK_COLOR_TEXT), text);
        height += margin;
        area.y += height;
        area.h -= height;
    }
    if (area.w < 1 || area.h < 1) return;
    const float side = harken_.look->line_height(harken_.host), gap = 8 * frame.scale;
    const float width = 2 * side + gap;
    const HkRect controls{area.x + std::max(0.0f, area.w - width), area.y, width, side};
    DrawTimeline(capture_.Audio().View(), area, controls);
    DrawControls(controls, gap);
    DrawMenu();
}

void Panel::DrawControls(const HkRect& area, float gap) {
    const auto* host = harken_.host;
    const auto& canvas = *harken_.canvas;
    const float side = area.h;
    const bool busy = capture_.Busy();
    const auto pressed = canvas.area(host, "record", {area.x, area.y, side, side});
    canvas.tooltip(host, busy ? Text("stop") : Text("record"));
    if (pressed & HK_AREA_CLICKED) {
        if (busy) capture_.Stop();
        else if (Unsaved()) again_ = true;
        else Record();
    }
    float x = area.x + side * 0.5f;
    const float y = area.y + side * 0.5f;
    if (busy) {
        const HkRect square{x - side * 0.21f, y - side * 0.21f, side * 0.42f, side * 0.42f};
        canvas.fill_rects(host, &square, 1, Color(HK_COLOR_RECORD), 2);
    } else {
        canvas.circle(host, x, y, side * 0.22f, Color(HK_COLOR_RECORD), 0);
    }

    if (canvas.area(host, "settings", {area.x + side + gap, area.y, side, side}) & HK_AREA_CLICKED)
        harken_.settings->open_page(host);
    canvas.tooltip(host, Text("settings"));
    x += side + gap;
    const auto ink = Color(HK_COLOR_TEXT);
    canvas.circle(host, x, y, side * 0.085f, ink, 1.2f);
    canvas.circle(host, x, y, side * 0.21f, ink, 1.2f);
    for (int tooth = 0; tooth < 8; ++tooth) {
        const float angle = tooth * 0.785398163f, dx = std::cos(angle) * side, dy = std::sin(angle) * side;
        canvas.line(host, x + dx * 0.21f, y + dy * 0.21f, x + dx * 0.29f, y + dy * 0.29f, ink, 1.6f);
    }
}

void Panel::OpenMenu() {
    const auto* host = harken_.host;
    items_.clear();
    labels_.clear();
    playlists_.clear();
    const bool ready = !job_.valid(), selected = ready && selected_;
    const bool library = !Read([&](char* out, uint32_t cap) { harken_.library->current(host, out, cap); }).empty();
    const auto item = [&](int32_t id, const char* label, bool enabled, int32_t parent = 0) {
        items_.push_back({id, parent, labels_.emplace_back(label).c_str(), enabled ? 0u : uint32_t{HK_ITEM_DISABLED}});
    };
    item(kSave, Text("save"), ready && capture_.Audio().View().bounds.Size());
    item(kPreview, Text("preview"), selected);
    item(kImport, Text("import"), selected && library);
    int64_t id = 0;
    for (char name[512]; selected && library && harken_.library->playlist_at(host, static_cast<uint32_t>(playlists_.size()), &id, name, sizeof(name));) {
        item(kPlaylist + static_cast<int32_t>(playlists_.size()), name, true, kPlaylistMenu);
        playlists_.push_back(id);
    }
    item(kPlaylistMenu, Text("playlist"), !playlists_.empty());
    if (retry_) item(kRetry, Text("retry"), ready);
    harken_.menu->open(host, "selection");
}

void Panel::DrawMenu() {
    if (items_.empty()) return;
    const auto chosen = harken_.menu->menu(harken_.host, "selection", items_.data(), static_cast<uint32_t>(items_.size()));
    if (!chosen) return;
    if (chosen >= kPlaylist) {
        AddToLibrary(playlists_[chosen - kPlaylist]);
    } else if (chosen == kSave) {
        if (const auto clip = selected_ ? selected_ : capture_.Audio().FreezeCurrent()) Save(*clip);
    } else if (chosen == kPreview && selected_) {
        Audition(*selected_, Route::Preview);
    } else if (chosen == kImport) {
        AddToLibrary(0);
    } else if (chosen == kRetry && retry_) {
        const bool added = AddFiles(*retry_);
        if (added) retry_.reset();
        message_ = added ? nullptr : "import-failed";
    }
}

void Panel::Select(Range frames, const Timeline& timeline) {
    selected_ = pinned_->Slice(frames);
    prepare_ = selected_.has_value();
    peaks_.clear();
    if (selected_) {
        for (const auto& column : timeline.columns)
            if (column.frames.end > frames.begin && column.frames.begin < frames.end)
                peaks_.push_back(std::max(-column.low, column.high));
        Log("Selected %llu frames from %llu", static_cast<unsigned long long>(frames.Size()), static_cast<unsigned long long>(frames.begin));
    }
    pinned_.reset();
    preview_ = {};
}

void Panel::DrawTimeline(const Timeline& timeline, const HkRect& area, const HkRect& controls) {
    const auto* host = harken_.host;
    const auto& canvas = *harken_.canvas;
    const auto touched = canvas.area(host, "timeline", area);
    if (dragging_ && !band_) harken_.drag->inside(host, HK_DROP_LIBRARY | HK_DROP_PLAYLIST, HK_MOUSE_LEFT, nullptr);
    HkPointer pointer{sizeof(HkPointer)};
    harken_.input->pointer(host, &pointer);
    const bool hovered = (touched & HK_AREA_HOVERED) && !Contains(controls, pointer.x, pointer.y);
    const float right = area.x + area.w, bottom = area.y + area.h;

    // While recording in a loop the timeline stands still and the write head moves along it.
    const bool rolling = timeline.recording && timeline.capacity;
    const bool selectable = timeline.bounds.Size() != 0;
    const double fraction = std::clamp(static_cast<double>(pointer.x - area.x) / area.w, 0.0, 1.0);
    if (wasRolling_ && !rolling) zoom_ = {};
    wasRolling_ = rolling;
    const Frame extent = rolling ? timeline.capacity : timeline.bounds.Size();
    auto view = zoom_.Size() ? zoom_ : Range{0, extent};
    if (hovered && extent && !pinned_ && !dragging_ && !audition_) {
        harken_.input->use_wheel(host);
        if (pointer.wheel) {
            if (pointer.keys & HK_KEY_SHIFT) {
                const auto length = view.Size();
                view.begin = static_cast<Frame>(std::clamp(view.begin - pointer.wheel * static_cast<double>(length) * 0.25,
                                                           0.0, static_cast<double>(extent - length)));
                view.end = view.begin + length;
            } else {
                view = ZoomLoopbackRange(view, extent, timeline.rate / 4, fraction, pointer.wheel);
            }
            zoom_ = view.Size() >= extent ? Range{} : view;
        }
    }
    const Frame first = (rolling ? 0 : timeline.bounds.begin) + view.begin;
    const Frame count = std::max<Frame>(1, view.Size());
    const auto toX = [&](Frame frame) { return area.x + area.w * static_cast<float>((static_cast<double>(frame) - first) / count); };
    const auto onScreen = [&](Range range) -> Range {
        if (!range.Size() || !rolling) return range.Size() ? range : Range{};
        const auto cycle = range.begin - range.begin % timeline.capacity;
        return {range.begin - cycle, std::min(timeline.capacity, range.end - cycle)};
    };
    const auto at = first + static_cast<Frame>(fraction * count);
    const bool inSelection = selected_ && onScreen(selected_->Bounds()).Contains(at);
    const auto pickUp = [&] {
        const auto shown = onScreen(selected_->Bounds());
        const float left = std::max(area.x, toX(shown.begin));
        source_ = {left, area.y, std::max(0.0f, std::min(right, toX(shown.end)) - left), area.h};
    };

    if (hovered && (pointer.pressed & HK_MOUSE_LEFT) && !job_.valid() && !audition_ && selectable) {
        if (inSelection) {
            dragging_ = true;
            band_ = pointer.y < area.y + area.h * kDragBand;
            dragX_ = pointer.x;
            dragY_ = pointer.y;
            pickUp();
            if (!prepared_) prepare_ = true;
        } else {
            DropPrepared();
            pinned_ = capture_.Audio().FreezeCurrent();
            anchor_ = at;
            pinRolling_ = rolling;
            preview_ = {};
        }
    }
    if (pinned_) {
        const auto bounds = pinned_->Bounds();
        preview_ = pinRolling_ ? MapRollingSelection(anchor_, at, bounds, timeline.capacity)
                               : Range{std::max(std::min(anchor_, at), bounds.begin), std::min(std::max(anchor_, at), bounds.end)};
        if (!(pointer.down & HK_MOUSE_LEFT)) Select(preview_, timeline);
    }
    if (hovered && (pointer.pressed & HK_MOUSE_RIGHT) && !pinned_ && !dragging_) {
        auditionMoving_ = false;
        if (inSelection && !job_.valid()) {
            audition_ = selected_;
            dragX_ = pointer.x;
            dragY_ = pointer.y;
            pickUp();
        } else {
            OpenMenu();
        }
    }
    if (audition_) {
        auditionMoving_ = auditionMoving_ || harken_.input->is_drag(host, pointer.x - dragX_, pointer.y - dragY_);
        const auto card = Card();
        if (!(pointer.down & HK_MOUSE_RIGHT)) {
            if (!auditionMoving_ && hovered) OpenMenu();
        } else if (auditionMoving_) {
            harken_.drag->inside(host, HK_DROP_PLAYER, HK_MOUSE_RIGHT, &card);
        }
    }

    const bool spectrum = display_ != 2, wave = display_ != 1;
    const bool detail = wave && zoom_.Size() && count < static_cast<Frame>(timeline.rate) * 10;
    const float dividing = !spectrum ? area.y : !wave ? bottom : area.y + area.h * harken_.spectrogram->share(host);
    const float middle = (dividing + bottom) * 0.5f, amplitude = (bottom - dividing) * 0.48f;
    const float scale = harken_.player->waveform_scale(host);
    const auto ink = Color(HK_COLOR_WAVEFORM);
    canvas.clip_push(host, area);
    if (wave) canvas.line(host, area.x, middle, right, middle, Color(HK_COLOR_TEXT_MUTED, 0.45f), 1);
    bars_.clear();
    DrawAnalysis(timeline, {first, first + count}, rolling, spectrum, detail, area, dividing, scale);
    if (wave && !detail) for (const auto& column : timeline.columns) {
        Frame begin = std::max(column.frames.begin, timeline.bounds.begin);
        while (begin < column.frames.end) {
            const auto cycle = rolling ? begin - begin % timeline.capacity : 0;
            const auto finish = rolling ? std::min(column.frames.end, cycle + timeline.capacity) : column.frames.end;
            const auto left = std::max(area.x, toX(begin - cycle)), end = std::min(right, toX(finish - cycle));
            const float top = middle - std::clamp(column.high * scale, -1.0f, 1.0f) * amplitude;
            const float low = middle - std::clamp(column.low * scale, -1.0f, 1.0f) * amplitude;
            if (end > left && low - top >= 0.5f) bars_.push_back({left, top, end - left, low - top});
            begin = finish;
        }
    }
    canvas.fill_rects(host, bars_.data(), static_cast<uint32_t>(bars_.size()), ink, 0);
    const auto marked = onScreen(pinned_ ? preview_ : selected_ ? selected_->Bounds() : Range{});
    if (marked.Size()) {
        const float left = toX(marked.begin), end = toX(marked.end);
        const HkRect fill{left, area.y, end - left, area.h};
        canvas.fill_rects(host, &fill, 1, Color(HK_COLOR_SELECTION, 0.7f), 0);
        canvas.line(host, left, area.y, left, bottom, ink, 1);
        canvas.line(host, end, area.y, end, bottom, ink, 1);
    }
    if (timeline.recording) {
        const float head = toX(rolling ? timeline.bounds.end % timeline.capacity : timeline.bounds.end) - 1.0f;
        canvas.line(host, head, area.y, head, bottom, Color(HK_COLOR_RECORD), 1.5f);
    }
    canvas.clip_pop(host);
}

void Panel::ClearTiles() {
    for (const auto& tile : tiles_) harken_.canvas->image_free(harken_.host, tile.image);
    tiles_.clear();
    replaceAnalysis_ = analysisJob_.valid();
}

// Spectrogram and zoomed waveform come in tiles, one at a time from the background.
void Panel::DrawAnalysis(const Timeline& timeline, Range view, bool rolling, bool spectrum, bool detail,
                         const HkRect& area, float waveTop, float amplitudeScale) {
    const auto* host = harken_.host;
    const auto& canvas = *harken_.canvas;
    const auto step = std::max<Frame>(spectrum ? 16 : 1, LoopbackAnalysisStep(view.Size(), area.w));
    const auto stride = step * kAnalysisTileColumns;
    const auto find = [&](Frame start, Frame size) {
        return std::find_if(tiles_.begin(), tiles_.end(), [&](const CachedTile& tile) {
            return tile.data.start == start && tile.data.step == size && tile.spectrum == spectrum && tile.detail == detail;
        });
    };
    if (analysisJob_.valid() && Done(analysisJob_)) {
        auto result = analysisJob_.get();
        if (!replaceAnalysis_ && result.rendered.Size() && result.step == step && pendingSpectrum_ == spectrum && pendingDetail_ == detail) {
            auto found = find(result.start, result.step);
            if (found == tiles_.end()) {
                if (tiles_.size() >= kTiles) {
                    canvas.image_free(host, tiles_.front().image);
                    tiles_.pop_front();
                }
                tiles_.emplace_back();
                found = std::prev(tiles_.end());
            }
            if (spectrum) {
                found->image = canvas.image_update(host, found->image, kAnalysisTileColumns, static_cast<uint32_t>(result.height), result.pixels.data());
                std::vector<uint8_t>().swap(result.pixels);
            }
            found->data = std::move(result);
            found->spectrum = spectrum;
            found->detail = detail;
        }
        replaceAnalysis_ = false;
    }
    if ((!spectrum && !detail) || !view.Size() || !timeline.bounds.Size()) return;

    const float bottom = area.y + area.h, mid = (waveTop + bottom) * 0.5f, amplitude = (bottom - waveTop) * 0.48f;
    const auto screen = [&](Frame frame, Frame cycle) {
        return area.x + area.w * static_cast<float>((static_cast<double>(frame - cycle) - view.begin) / view.Size());
    };
    for (Frame begin = timeline.bounds.begin; begin < timeline.bounds.end;) {
        const Frame cycle = rolling ? begin - begin % timeline.capacity : 0;
        const Frame end = rolling ? std::min(timeline.bounds.end, cycle + timeline.capacity) : timeline.bounds.end;
        const auto visible = IntersectFrames({cycle + view.begin, cycle + view.end}, {begin, end});
        for (Frame start = visible.begin - visible.begin % stride; visible.Size() && start < visible.end; start += stride) {
            const auto needed = IntersectFrames({start, start + stride}, timeline.bounds);
            const auto found = find(start, step);
            if (found != tiles_.end()) {
                const auto shown = IntersectFrames(visible, found->data.rendered);
                if (shown.Size() && found->image) {
                    const float left = screen(shown.begin, cycle);
                    const float from = static_cast<float>(shown.begin - start) / stride, to = static_cast<float>(shown.end - start) / stride;
                    canvas.image_draw(host, found->image, {left, area.y, screen(shown.end, cycle) - left, waveTop - area.y}, {from, 0, to - from, 1});
                }
                for (const auto& peak : found->data.peaks) {
                    const auto clipped = IntersectFrames(shown, peak.frames);
                    if (!clipped.Size()) continue;
                    const float top = mid - std::clamp(peak.high * amplitudeScale, -1.0f, 1.0f) * amplitude;
                    const float low = mid - std::clamp(peak.low * amplitudeScale, -1.0f, 1.0f) * amplitude;
                    const float left = screen(clipped.begin, cycle);
                    if (low - top >= 0.5f) bars_.push_back({left, top, screen(clipped.end, cycle) - left, low - top});
                }
            }
            const auto threshold = timeline.recording ? std::max<Frame>(1, timeline.rate / 8) : 1;
            const bool missing = found == tiles_.end() || needed.end >= found->data.rendered.end + threshold ||
                                 needed.begin < found->data.rendered.begin;
            if (analysisJob_.valid() || !missing) continue;
            constexpr Frame padding = 8192;
            auto clip = capture_.Audio().Freeze(IntersectFrames(
                {needed.begin > padding ? needed.begin - padding : 0, needed.end + padding}, timeline.bounds));
            if (!clip) continue;
            pendingSpectrum_ = spectrum;
            pendingDetail_ = detail;
            try {
                analysisJob_ = std::async(std::launch::async,
                    [spectrogram = harken_.spectrogram, clip = std::move(*clip), start, step, needed, spectrum, detail] {
                        try { return RenderLoopbackTile(*spectrogram, clip, start, step, needed, spectrum, detail); }
                        catch (...) { return AnalysisTile{}; }
                    });
            } catch (...) {}
        }
        begin = end;
    }
}

}
