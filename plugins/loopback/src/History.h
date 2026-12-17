#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace harken::loopback {

using Frame = std::uint64_t;

struct Range {
    Frame begin = 0;
    Frame end = 0;
    Frame Size() const { return end > begin ? end - begin : 0; }
    bool Contains(Frame frame) const { return frame >= begin && frame < end; }
};

Range MapRollingSelection(Frame anchor, Frame pointer, Range recorded, Frame capacity);

struct Column {
    Range frames;
    float low = 0;
    float high = 0;
};

struct Timeline {
    Range bounds;
    Frame capacity = 0;
    unsigned rate = 0;
    bool recording = false;
    std::vector<Column> columns;
    Frame step = 0; // how many frames a column covers
};

class History;

class Clip {
public:
    Range Bounds() const { return frames_; }
    unsigned Rate() const { return rate_; }
    bool Read(Frame start, Frame count, float* stereo) const;
    std::optional<Clip> Slice(Range frames) const;

private:
    friend class History;
    struct Block;
    struct File;
    Range frames_;
    unsigned rate_ = 0;
    std::vector<std::shared_ptr<const Block>> blocks_;
    std::shared_ptr<const File> file_;
};

class History {
public:
    History();
    ~History();
    History(const History&) = delete;
    History& operator=(const History&) = delete;

    bool Begin(unsigned rate, unsigned rollingSeconds, const std::filesystem::path& scratch);
    bool Append(const float* input, Frame frames, unsigned channels = 2);
    void Stop();
    void Clear();
    Timeline View() const;
    std::optional<Clip> Freeze(Range frames) const;
    std::optional<Clip> FreezeCurrent() const;

private:
    std::optional<Clip> FreezeLocked(Range frames) const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
