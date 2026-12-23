#include "Panel.h"

#include <windows.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace harken::loopback {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr char kName[] = "Harken Loopback";
constexpr size_t kTiles = 48;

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

ExportResult Write(const Clip& clip, const fs::path& file, bool createParent, const std::atomic_bool* cancelled, bool whole = false) {
    try {
        if (createParent) {
            std::error_code error;
            fs::create_directories(file.parent_path(), error);
            if (error) return {{}, "destination"};
        }
        return ExportWave(clip, file, kMaxWavFrames, cancelled, whole);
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
    return !timeline.capacity && timeline.bounds.end > saved_;
}

void Panel::Record() {
    if (job_.valid() || capture_.Busy()) return;
    const auto seconds = static_cast<unsigned>(std::strtoul(Setting("mode").c_str(), nullptr, 10)); // 0 without a limit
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
    saved_ = 0;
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
    transfer_ = {route, std::move(library), playlist, clip.Bounds(), {}};
    message_ = nullptr;
    cancelExport_ = false;
    exportStart_ = std::chrono::steady_clock::now();
    try {
        job_ = std::async(std::launch::async, [clip, file, route, fallback = std::move(fallback), cancel = &cancelExport_] {
            auto result = Write(clip, file, route != Route::Save, cancel, route == Route::Preview || route == Route::Audition);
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

void Panel::AddToLibrary(const Clip& clip, int64_t playlist) {
    auto library = Read([&](char* out, uint32_t cap) { harken_.library->current(harken_.host, out, cap); });
    if (library.empty()) return;
    dragging_ = false;
    DropPrepared();
    const auto name = NewName() + ".wav";
    Queue(clip, Route::Library, fs::u8path(Setting("folder")) / name, std::move(library), playlist, ExportFolder() / name);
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
        Saved(transfer_.range);
        break;
    case Route::Library:
        Saved(transfer_.range);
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
    if (!harken_.input->is_drag(harken_.host, pointer.x - dragX_, pointer.y - dragY_) || !prepared_ || dragJob_.valid()) return;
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
    if (!harken_.drag->files(harken_.host, paths.data(), static_cast<uint32_t>(paths.size()),
                             HK_DROP_LIBRARY | HK_DROP_PLAYLIST, &card)) return;
    prepared->delivered = true;
    if (selected_) Saved(selected_->Bounds());
}

void Panel::Dropped(int32_t target, int64_t playlist) {
    const auto& clip = audition_ ? audition_ : selected_; // the right button may carry everything
    if (!clip) return;
    if (target == HK_DROP_PLAYER) Audition(*clip, Route::Audition);
    else AddToLibrary(*clip, target == HK_DROP_PLAYLIST ? playlist : 0);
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
    const auto area = frame.area;
    if (area.w < 1 || area.h < 1) return;
    const auto* host = harken_.host;
    const float full = std::min(harken_.look->line_height(host), area.h), gap = 8 * frame.scale;
    const char* key = message_ ? message_ : ErrorKey(capture_.Error());
    const char* text = key ? Text(key) : nullptr;
    float notice = 0;
    if (text) harken_.canvas->text_size(host, text, area.w, nullptr, &notice);
    // The buttons lie over the top of the timeline. In a panel too low for that they would end up on its
    // middle line or outside, so they stand beside it instead, a little smaller if the notice needs the room.
    const bool beside = area.h - (text ? notice + 6 * frame.scale : 0) < 2 * full && area.w >= 6 * full + 3 * gap;
    auto rest = area;
    if (text) {
        const float space = (beside ? 4 : 6) * frame.scale, least = beside ? 0.75f * full : full;
        const float used = DrawNotice(text, {area.x, area.y, area.w, area.h - least - space});
        if (used > 0) {
            rest.y += used + space;
            rest.h -= used + space;
        }
    }
    const float side = std::min(full, rest.h), width = 3 * side + 2 * gap;
    const HkRect controls{area.x + std::max(0.0f, area.w - width), rest.y, width, side};
    auto shown = rest;
    if (beside) shown.w = controls.x - gap - shown.x;
    const auto timeline = capture_.Audio().View();
    DrawTimeline(timeline, shown, controls);
    DrawControls(controls, gap, timeline.bounds.Size() != 0);
    DrawMenu();
}

// As much of a notice as fits in the room it has. A shortened one shows in full when pointed at.
float Panel::DrawNotice(const char* text, const HkRect& room) {
    const auto* host = harken_.host;
    const auto& canvas = *harken_.canvas;
    const auto measure = [&](const std::string& shown) {
        float height = 0;
        canvas.text_size(host, shown.c_str(), room.w, nullptr, &height);
        return height;
    };
    std::string shown = text;
    float height = measure(shown);
    const bool cut = height > room.h + 0.5f;
    if (cut) {
        std::vector<size_t> ends; // of every character
        for (size_t at = 1; at < shown.size(); ++at)
            if ((shown[at] & 0xC0) != 0x80) ends.push_back(at);
        const auto shorten = [&](size_t end) { return std::string(text, end) + "\xE2\x80\xA6"; };
        const auto over = std::partition_point(ends.begin(), ends.end(), [&](size_t end) { return measure(shorten(end)) <= room.h + 0.5f; });
        if (over == ends.begin()) return 0;
        shown = shorten(*std::prev(over));
        height = measure(shown);
    }
    canvas.text(host, room.x, room.y, room.w, Color(HK_COLOR_TEXT), shown.c_str());
    if (cut) {
        canvas.area(host, "notice", {room.x, room.y, room.w, height});
        canvas.tooltip(host, text);
    }
    return height;
}

void Panel::DrawControls(const HkRect& area, float gap, bool recorded) {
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

    // Everything recorded, whatever is selected.
    x += side + gap;
    const bool ready = recorded && !job_.valid();
    if ((canvas.area(host, "export-all", {x - side * 0.5f, area.y, side, side}) & HK_AREA_CLICKED) && ready)
        if (const auto clip = capture_.Audio().FreezeCurrent()) Save(*clip);
    canvas.tooltip(host, Text("export-all"));
    const auto arrow = Color(HK_COLOR_TEXT, ready ? 1.0f : 0.4f);
    const float reach = side * 0.24f, tip = y + reach * 0.38f;
    canvas.line(host, x, y - reach, x, tip, arrow, 1.4f);
    canvas.line(host, x - reach * 0.55f, y - reach * 0.17f, x, tip, arrow, 1.4f);
    canvas.line(host, x + reach * 0.55f, y - reach * 0.17f, x, tip, arrow, 1.4f);
    canvas.line(host, x - reach, y + reach, x + reach, y + reach, arrow, 1.4f);

    x += side + gap;
    if (canvas.area(host, "settings", {x - side * 0.5f, area.y, side, side}) & HK_AREA_CLICKED)
        harken_.settings->open(host);
    canvas.tooltip(host, Text("settings"));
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
    if (chosen >= kPlaylist && selected_) {
        AddToLibrary(*selected_, playlists_[chosen - kPlaylist]);
    } else if (chosen == kSave) {
        if (const auto clip = selected_ ? selected_ : capture_.Audio().FreezeCurrent()) Save(*clip);
    } else if (chosen == kPreview && selected_) {
        Audition(*selected_, Route::Preview);
    } else if (chosen == kImport && selected_) {
        AddToLibrary(*selected_, 0);
    } else if (chosen == kRetry && retry_) {
        const bool added = AddFiles(*retry_);
        if (added) retry_.reset();
        message_ = added ? nullptr : "import-failed";
    }
}

void Panel::PickUp(Range frames, const Timeline& timeline) {
    peaks_.clear();
    for (const auto& column : timeline.columns)
        if (column.frames.end > frames.begin && column.frames.begin < frames.end)
            peaks_.push_back(std::max(-column.low, column.high));
}

void Panel::Select(Range frames, const Timeline& timeline) {
    selected_ = pinned_->Slice(frames);
    prepare_ = selected_.has_value();
    if (selected_) {
        PickUp(frames, timeline);
        Log("Selected %llu frames from %llu", static_cast<unsigned long long>(frames.Size()), static_cast<unsigned long long>(frames.begin));
    }
    pinned_.reset();
    preview_ = {};
}

void Panel::DrawTimeline(const Timeline& timeline, const HkRect& area, const HkRect& controls) {
    const auto* host = harken_.host;
    const auto& canvas = *harken_.canvas;
    const auto touched = canvas.area(host, "timeline", area);
    HkPointer pointer{sizeof(HkPointer)};
    harken_.input->pointer(host, &pointer);
    const bool hovered = (touched & HK_AREA_HOVERED) && !Contains(controls, pointer.x, pointer.y);
    const float right = area.x + area.w, bottom = area.y + area.h;

    // While recording in a loop the timeline stands still and the write head moves along it.
    // While selecting nothing moves, though recording goes on.
    const bool rolling = pinned_ ? pinRolling_ : timeline.recording && timeline.capacity;
    const bool selectable = timeline.bounds.Size() != 0;
    const double fraction = std::clamp(static_cast<double>(pointer.x - area.x) / area.w, 0.0, 1.0);
    if (wasRolling_ && !rolling) zoom_ = {};
    wasRolling_ = rolling;
    const Frame extent = rolling ? timeline.capacity : timeline.bounds.Size();
    auto view = pinned_ ? pinView_ : zoom_.Size() ? zoom_ : Range{0, extent};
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
    const auto from = [&](Range shown) {
        const float left = std::max(area.x, toX(shown.begin));
        source_ = {left, area.y, std::max(0.0f, std::min(right, toX(shown.end)) - left), area.h};
        dragX_ = pointer.x;
        dragY_ = pointer.y;
    };

    if (hovered && (pointer.pressed & HK_MOUSE_LEFT) && !job_.valid() && !audition_ && selectable) {
        if (inSelection) {
            dragging_ = true;
            from(onScreen(selected_->Bounds()));
            if (!prepared_) prepare_ = true;
        } else {
            DropPrepared();
            pinned_ = capture_.Audio().FreezeCurrent();
            pinView_ = view;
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
        if (!job_.valid() && (inSelection || (!selected_ && selectable))) {
            audition_ = inSelection ? selected_ : capture_.Audio().FreezeCurrent();
            if (!inSelection) PickUp(timeline.bounds, timeline);
            from(inSelection ? onScreen(selected_->Bounds()) : Range{first, first + count});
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
            harken_.drag->inside(host, HK_DROP_PLAYER | HK_DROP_LIBRARY | HK_DROP_PLAYLIST, &card);
        }
    }

    const bool spectrum = display_ != 2, wave = display_ != 1;
    // Several bars to a pixel. The overview has them as long as the view is wide enough.
    const auto step = LoopbackAnalysisStep(count, area.w * 4);
    const Frame peakStep = wave && step < timeline.step ? step : 0;
    const float dividing = !spectrum ? area.y : !wave ? bottom : area.y + area.h * harken_.spectrogram->share(host);
    const float middle = (dividing + bottom) * 0.5f, amplitude = (bottom - dividing) * 0.48f;
    const float scale = harken_.player->waveform_scale(host);
    const auto ink = Color(HK_COLOR_WAVEFORM);
    canvas.clip_push(host, area);
    if (wave) canvas.line(host, area.x, middle, right, middle, Color(HK_COLOR_TEXT_MUTED, 0.45f), 1);
    wave_.assign(static_cast<size_t>(std::ceil(area.w)), {});
    const auto details = DrawAnalysis(timeline, {first, first + count}, rolling, spectrum, peakStep, area, dividing);
    auto detail = details.begin();
    if (wave) for (const auto& column : timeline.columns) {
        for (Frame begin = std::max(column.frames.begin, timeline.bounds.begin), end; begin < column.frames.end; begin = end) {
            const auto cycle = rolling ? begin - begin % timeline.capacity : 0;
            end = rolling ? std::min(column.frames.end, cycle + timeline.capacity) : column.frames.end;
            while (detail != details.end() && detail->end <= begin) ++detail;
            if (detail != details.end() && detail->begin < end) {
                if (detail->begin <= begin) { // there already, and finer
                    end = std::min(end, detail->end);
                    continue;
                }
                end = detail->begin;
            }
            MarkPeak(wave_, toX(begin - cycle) - area.x, toX(end - cycle) - area.x, column);
        }
    }
    bars_.clear();
    for (size_t x = 0; x < wave_.size(); ++x) {
        if (wave_[x].high - wave_[x].low < 0.0001f) continue; // silence is the line in the middle
        const float top = middle - std::min(wave_[x].high * scale, 1.0f) * amplitude;
        const float low = middle - std::max(wave_[x].low * scale, -1.0f) * amplitude;
        bars_.push_back({area.x + x, std::min(top, (top + low - 1) * 0.5f), 1, std::max(low - top, 1.0f)});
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

// Spectrogram and fine waveform come in tiles, one at a time from the background. Returns where the
// waveform is there already.
std::vector<Range> Panel::DrawAnalysis(const Timeline& timeline, Range view, bool rolling, bool spectrum, Frame peakStep,
                                       const HkRect& area, float waveTop) {
    const auto* host = harken_.host;
    const auto& canvas = *harken_.canvas;
    const auto step = std::max<Frame>(spectrum ? 16 : 1, LoopbackAnalysisStep(view.Size(), area.w));
    const auto stride = step * kAnalysisTileColumns;
    const auto find = [&](Frame start, Frame size) {
        return std::find_if(tiles_.begin(), tiles_.end(), [&](const CachedTile& tile) {
            return tile.data.start == start && tile.data.step == size && tile.data.peakStep == peakStep && tile.spectrum == spectrum;
        });
    };
    if (analysisJob_.valid() && Done(analysisJob_)) {
        auto result = analysisJob_.get();
        if (!replaceAnalysis_ && result.rendered.Size() && result.step == step && result.peakStep == peakStep && pendingSpectrum_ == spectrum) {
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
        }
        replaceAnalysis_ = false;
    }
    std::vector<Range> details;
    if ((!spectrum && !peakStep) || !view.Size() || !timeline.bounds.Size()) return details;

    const auto screen = [&](Frame frame, Frame cycle) {
        return area.x + area.w * static_cast<float>((static_cast<double>(frame - cycle) - view.begin) / view.Size());
    };
    for (Frame begin = timeline.bounds.begin; begin < timeline.bounds.end;) {
        const Frame cycle = rolling ? begin - begin % timeline.capacity : 0;
        const Frame end = rolling ? std::min(timeline.bounds.end, cycle + timeline.capacity) : timeline.bounds.end;
        const auto visible = IntersectFrames({cycle + view.begin, cycle + view.end}, {begin, end});
        if (spectrum && visible.Size()) { // what is recorded but not analysed yet looks like silence
            const float left = screen(visible.begin, cycle);
            const HkRect ground{left, area.y, screen(visible.end, cycle) - left, waveTop - area.y};
            canvas.fill_rects(host, &ground, 1, 0xFF000000, 0);
        }
        for (Frame start = visible.begin - visible.begin % stride; visible.Size() && start < visible.end; start += stride) {
            const auto needed = IntersectFrames({start, start + stride}, timeline.bounds);
            // Where recording is going on it comes in steps; everything before that has to be complete.
            const bool growing = timeline.recording && needed.end == timeline.bounds.end;
            const auto found = find(start, step);
            if (found != tiles_.end()) {
                const auto shown = IntersectFrames(visible, found->data.rendered);
                if (shown.Size() && found->image) {
                    const float left = screen(shown.begin, cycle), edge = screen(shown.end, cycle);
                    const float from = static_cast<float>(shown.begin - start) / stride, to = static_cast<float>(shown.end - start) / stride;
                    canvas.image_draw(host, found->image, {left, area.y, edge - left, waveTop - area.y}, {from, 0, to - from, 1});
                    // Until the newest sound has been analysed the last column stands for it.
                    if (growing)
                        canvas.image_draw(host, found->image, {edge, area.y, screen(std::min(visible.end, needed.end), cycle) - edge, waveTop - area.y},
                                          {to - 0.5f / kAnalysisTileColumns, 0, 0, 1});
                }
                if (shown.Size() && peakStep) details.push_back(shown);
                for (const auto& peak : found->data.peaks) {
                    const auto clipped = IntersectFrames(shown, peak.frames);
                    if (clipped.Size()) MarkPeak(wave_, screen(clipped.begin, cycle) - area.x, screen(clipped.end, cycle) - area.x, peak);
                }
            }
            const auto threshold = growing ? std::max<Frame>(1, timeline.rate / 8) : 1;
            const bool missing = found == tiles_.end() || needed.end >= found->data.rendered.end + threshold ||
                                 needed.begin < found->data.rendered.begin;
            if (analysisJob_.valid() || !missing) continue;
            constexpr Frame padding = 8192;
            auto clip = capture_.Audio().Freeze(IntersectFrames(
                {needed.begin > padding ? needed.begin - padding : 0, needed.end + padding}, timeline.bounds));
            if (!clip) continue;
            pendingSpectrum_ = spectrum;
            try {
                analysisJob_ = std::async(std::launch::async,
                    [spectrogram = harken_.spectrogram, clip = std::move(*clip), start, step, needed, spectrum, peakStep] {
                        try { return RenderLoopbackTile(*spectrogram, clip, start, step, needed, spectrum, peakStep); }
                        catch (...) { return AnalysisTile{}; }
                    });
            } catch (...) {}
        }
        begin = end;
    }
    return details;
}

}
