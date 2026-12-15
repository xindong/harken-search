#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace aura::folder_autoplay {

// Which surface a folder click came from. The wait slot holds one request at a
// time, so a click in either view supersedes whatever was waiting before.
enum class View {
    None = 0,
    Database,
    Browser,
    Playlist,
};

// "Which view + which path + which generation" a folder click is waiting for.
// The generation is the surface's own monotonic counter (database: search
// request id, browser: directory-navigation epoch). A newer generation makes the
// older request stale instead of letting a late delivery audition something the
// user has already navigated away from.
struct Target {
    View view = View::None;
    std::string path;
    uint64_t generation = 0;
};

// Folder paths compare case-insensitively, with either separator, ignoring
// trailing separators and Windows long-path prefixes.
bool SameFolderPath(const std::string& lhs, const std::string& rhs);

// Lowercases an extension and gives it a leading dot ("WAV" -> ".wav") so audio
// classification is not fooled by casing or a missing dot.
std::string NormalizeExtension(std::string extension);

// One-slot wait state for folder-click autoplay. Request() replaces whatever was
// pending, so only the newest click can ever play; Accept() consumes the request
// exactly once and only for the delivery it was waiting for.
class WaitSlot {
public:
    void Request(View view, std::string path, uint64_t generation);
    void Clear();

    bool Pending() const { return request_.view != View::None; }
    const Target& Current() const { return request_; }

    // True when the pending click is waiting for exactly this delivery.
    bool Matches(View view, const std::string& path, uint64_t generation) const;

    // Consumes the pending click when it matches this delivery.
    bool Accept(View view, const std::string& path, uint64_t generation);

private:
    Target request_;
};

// Position, in the list's own display order, of the first row a folder click
// should audition. Rows that are not auditionable audio (directories, empty
// paths, video/image rows) are skipped. Returns -1 when the folder holds no
// auditionable audio, so the caller does nothing at all instead of falling back
// to another folder or to the previously played file.
template <typename RowAt, typename IsPlayableAudio>
int FirstAudioRowPosition(std::size_t rowCount,
                          RowAt rowAt,
                          IsPlayableAudio isPlayableAudio) {
    for (std::size_t i = 0; i < rowCount; ++i) {
        if (isPlayableAudio(rowAt(i))) return static_cast<int>(i);
    }
    return -1;
}

}  // namespace aura::folder_autoplay
