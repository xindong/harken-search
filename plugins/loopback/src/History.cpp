#include "History.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <fstream>
#include <mutex>
#include <utility>

#ifdef _WIN32
#include <share.h>
#endif

namespace harken::loopback {
namespace {
constexpr Frame kBlockFrames = 4096;
constexpr size_t kMaxContinuousColumns = 4096;

Range Intersect(Range first, Range second) {
    return {std::max(first.begin, second.begin), std::min(first.end, second.end)};
}

Column Combine(Column left, const Column& right) {
    left.frames.end = right.frames.end;
    left.low = std::min(left.low, right.low);
    left.high = std::max(left.high, right.high);
    return left;
}
}

Range MapRollingSelection(Frame anchor, Frame pointer, Range recorded, Frame capacity) {
    if (capacity == 0 || recorded.Size() == 0) return {};
    const Frame cycle = recorded.end - recorded.end % capacity;
    const Frame head = recorded.end % capacity;
    anchor = std::min(anchor, capacity);
    pointer = std::min(pointer, capacity);
    Frame anchorFrame = 0;
    Frame pointerFrame = 0;
    if (anchor <= head && head != 0) {
        anchorFrame = cycle + anchor;
        pointerFrame = cycle + std::min(pointer, head);
    } else if (cycle >= capacity) {
        anchorFrame = cycle - capacity + anchor;
        pointerFrame = cycle - capacity + std::max(pointer, head);
    } else {
        return {};
    }
    return Intersect({std::min(anchorFrame, pointerFrame), std::max(anchorFrame, pointerFrame)}, recorded);
}

struct Clip::Block {
    std::array<float, kBlockFrames * 2> data{};
};

struct Clip::File {
    std::filesystem::path path;
    ~File() {
        std::error_code error;
        if (!path.empty()) std::filesystem::remove(path, error);
    }
};

bool Clip::Read(Frame start, Frame count, float* stereo) const {
    if (start < frames_.begin || start > frames_.end || count > frames_.end - start) return false;
    if (count == 0) return true;
    if (file_) {
        constexpr auto bytesPerFrame = sizeof(float) * 2;
        std::ifstream input(file_->path, std::ios::binary);
        if (!input.seekg(static_cast<std::streamoff>(start * bytesPerFrame))) return false;
        return static_cast<bool>(
            input.read(reinterpret_cast<char*>(stereo), static_cast<std::streamsize>(count * bytesPerFrame)));
    }
    while (count > 0) {
        const Frame offset = start % kBlockFrames;
        const Frame take = std::min(count, kBlockFrames - offset);
        const auto& block = blocks_[start / kBlockFrames - frames_.begin / kBlockFrames];
        std::copy_n(block->data.data() + offset * 2, take * 2, stereo);
        start += take;
        count -= take;
        stereo += take * 2;
    }
    return true;
}

std::optional<Clip> Clip::Slice(Range frames) const {
    if (!frames.Size() || frames.begin < frames_.begin || frames.end > frames_.end) return std::nullopt;
    Clip result;
    result.frames_ = frames;
    result.rate_ = rate_;
    result.file_ = file_;
    if (!file_) {
        const Frame first = frames.begin / kBlockFrames - frames_.begin / kBlockFrames;
        const Frame last = (frames.end - 1) / kBlockFrames - frames_.begin / kBlockFrames;
        result.blocks_.assign(blocks_.begin() + first, blocks_.begin() + last + 1);
    }
    return result;
}

struct History::Impl {
    mutable std::mutex mutex;
    std::deque<std::shared_ptr<Clip::Block>> blocks;
    std::shared_ptr<Clip::File> file;
    std::unique_ptr<std::FILE, decltype(&std::fclose)> disk{nullptr, std::fclose};
    std::deque<Column> columns;
    Column pending;
    Frame observed = 0;
    Frame end = 0;
    Frame capacity = 0;
    Frame step = 1;
    unsigned rate = 0;
    bool recording = false;

    Range Bounds() const { return {capacity && end > capacity ? end - capacity : 0, end}; }

    void FinishColumn() {
        columns.push_back(pending);
        pending = {};
        pending.frames.begin = observed;
        if (!capacity && columns.size() == kMaxContinuousColumns) {
            for (size_t index = 0; index < columns.size(); index += 2)
                columns[index / 2] = Combine(columns[index], columns[index + 1]);
            columns.resize(kMaxContinuousColumns / 2);
            step *= 2;
        }
    }

    void Observe(const float* stereo, Frame frames) {
        for (Frame index = 0; index < frames; ++index) {
            const auto left = stereo[index * 2];
            const auto right = stereo[index * 2 + 1];
            pending.low = std::min({pending.low, left, right});
            pending.high = std::max({pending.high, left, right});
            pending.frames.end = ++observed;
            if (pending.frames.Size() >= step) FinishColumn();
        }
        while (!columns.empty() && columns.front().frames.end <= Bounds().begin) columns.pop_front();
    }
};

History::History() : impl_(std::make_unique<Impl>()) {}
History::~History() = default;

bool History::Begin(unsigned rate, unsigned rollingSeconds, const std::filesystem::path& scratch) {
    if (!rate || rate > 384000 || (rollingSeconds != 0 && rollingSeconds != 60 && rollingSeconds != 120)) return false;
    std::scoped_lock lock(impl_->mutex);
    auto& state = *impl_;
    if (state.recording) return false;
    std::shared_ptr<Clip::File> file;
    std::FILE* disk = nullptr;
    if (!rollingSeconds) {
        file = std::make_shared<Clip::File>();
        auto path = scratch;
#ifdef _WIN32
        disk = _wfsopen(path.c_str(), L"wbx", _SH_DENYWR);
#else
        disk = std::fopen(path.c_str(), "wbx");
#endif
        if (!disk) return false;
        std::setvbuf(disk, nullptr, _IONBF, 0);
        file->path.swap(path);
    }
    state.disk.reset(disk);
    state.file = std::move(file);
    state.blocks.clear();
    state.columns.clear();
    state.pending = {};
    state.observed = state.end = 0;
    state.capacity = static_cast<Frame>(rate) * rollingSeconds;
    state.step = std::max<Frame>(rate / 100, 1);
    state.rate = rate;
    state.recording = true;
    return true;
}

bool History::Append(const float* input, Frame frames, unsigned channels) {
    std::scoped_lock lock(impl_->mutex);
    auto& state = *impl_;
    if (!state.recording || (channels != 1 && channels != 2)) return false;
    std::array<float, kBlockFrames * 2> stereo;
    while (frames > 0) {
        const Frame offset = state.end % kBlockFrames;
        const Frame count = std::min(frames, kBlockFrames - offset);
        for (Frame index = 0; index < count; ++index) {
            const float left = input && std::isfinite(input[index * channels]) ? input[index * channels] : 0.0f;
            if (!input || channels == 1) {
                stereo[index * 2] = stereo[index * 2 + 1] = left;
            } else {
                const float right = input[index * 2 + 1];
                stereo[index * 2] = left;
                stereo[index * 2 + 1] = std::isfinite(right) ? right : 0.0f;
            }
        }
        Frame written = count;
        if (state.capacity) {
            if (!offset) state.blocks.push_back(std::make_shared<Clip::Block>());
            auto& last = state.blocks.back();
            if (last.use_count() != 1) last = std::make_shared<Clip::Block>(*last);
            std::copy_n(stereo.data(), count * 2, last->data.data() + offset * 2);
        } else {
            written = std::fwrite(stereo.data(), sizeof(float) * 2, count, state.disk.get());
        }
        state.end += written;
        while (state.blocks.size() > (state.end + kBlockFrames - 1) / kBlockFrames -
                                     state.Bounds().begin / kBlockFrames)
            state.blocks.pop_front();
        state.Observe(stereo.data(), written);
        if (written != count) return false;
        frames -= count;
        if (input) input += count * channels;
    }
    return true;
}

void History::Stop() {
    std::scoped_lock lock(impl_->mutex);
    if (!impl_->recording) return;
    impl_->disk.reset();
    impl_->recording = false;
    if (impl_->pending.frames.Size()) impl_->FinishColumn();
}

void History::Clear() {
    std::scoped_lock lock(impl_->mutex);
    if (impl_->recording) return;
    impl_->blocks.clear();
    impl_->file.reset();
    impl_->columns.clear();
    impl_->pending = {};
    impl_->observed = impl_->end = impl_->capacity = 0;
    impl_->rate = 0;
}

Timeline History::View() const {
    std::scoped_lock lock(impl_->mutex);
    Timeline result{impl_->Bounds(), impl_->capacity, impl_->rate, impl_->recording, {}, impl_->step};
    result.columns.assign(impl_->columns.begin(), impl_->columns.end());
    if (impl_->pending.frames.Size()) result.columns.push_back(impl_->pending);
    return result;
}

std::optional<Clip> History::Freeze(Range frames) const {
    std::scoped_lock lock(impl_->mutex);
    return FreezeLocked(frames);
}

std::optional<Clip> History::FreezeCurrent() const {
    std::scoped_lock lock(impl_->mutex);
    return FreezeLocked(impl_->Bounds());
}

std::optional<Clip> History::FreezeLocked(Range frames) const {
    const auto& state = *impl_;
    if (frames.Size() == 0 || frames.begin < state.Bounds().begin || frames.end > state.end) return std::nullopt;
    Clip result;
    result.rate_ = state.rate;
    result.frames_ = frames;
    result.file_ = state.file;
    if (state.capacity) {
        const Frame base = state.Bounds().begin / kBlockFrames;
        result.blocks_.assign(state.blocks.begin() + (frames.begin / kBlockFrames - base),
                              state.blocks.begin() + ((frames.end - 1) / kBlockFrames - base + 1));
    }
    return result;
}

}
