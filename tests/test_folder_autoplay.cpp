// REQ-20261209-FOLDER-CLICK-AUTOPLAY-FIRST
// Unit checks for the shared folder-click audition wait: one slot bound to
// "which view + which path + which generation", plus the display-order pick of
// the first auditionable audio row.

#include "src/FolderAutoplayWait.h"

#include <cassert>
#include <cstddef>
#include <string>
#include <vector>

namespace {

struct Row {
    std::string path;
    std::string extension;
    bool directory = false;
};

bool IsPlayable(const Row& row) {
    return !row.directory && !row.path.empty() &&
           !row.extension.empty() && row.extension != ".mp4" && row.extension != ".png";
}

}  // namespace

int main() {
    using namespace aura::folder_autoplay;

    // SameFolderPath: case, separators, trailing separators, long-path prefix.
    assert(SameFolderPath("D:\\SFX\\Kick", "d:/sfx/kick"));
    assert(SameFolderPath("D:\\SFX\\Kick\\", "D:\\SFX\\Kick"));
    assert(SameFolderPath("\\\\?\\D:\\SFX\\Kick", "D:\\SFX\\Kick"));
    assert(SameFolderPath("\\\\?\\UNC\\server\\share\\a", "\\\\server\\share\\a"));
    assert(!SameFolderPath("D:\\SFX\\Kick", "D:\\SFX\\Kick2"));
    assert(!SameFolderPath("D:\\SFX", ""));
    assert(!SameFolderPath("", "D:\\SFX"));

    // NormalizeExtension: casing and missing dot both resolve to ".ext".
    assert(NormalizeExtension("WAV") == ".wav");
    assert(NormalizeExtension(".FLAC") == ".flac");
    assert(NormalizeExtension("Mp3") == ".mp3");
    assert(NormalizeExtension("") == "");

    // A fresh slot is idle and matches nothing.
    {
        WaitSlot slot;
        assert(!slot.Pending());
        assert(!slot.Matches(View::Database, "D:\\A", 1));
        assert(!slot.Accept(View::Database, "D:\\A", 1));
    }

    // The click's own delivery is accepted exactly once.
    {
        WaitSlot slot;
        slot.Request(View::Database, "D:\\SFX\\A", 7);
        assert(slot.Pending());
        assert(slot.Matches(View::Database, "d:/sfx/a", 7));
        assert(!slot.Matches(View::Browser, "D:\\SFX\\A", 7));
        assert(!slot.Matches(View::Database, "D:\\SFX\\B", 7));
        assert(!slot.Matches(View::Database, "D:\\SFX\\A", 8));
        assert(slot.Accept(View::Database, "D:\\SFX\\A", 7));
        assert(!slot.Pending());
        assert(!slot.Accept(View::Database, "D:\\SFX\\A", 7));
    }

    // Rapid clicks: the newest request wins and the older generation is inert.
    {
        WaitSlot slot;
        slot.Request(View::Database, "D:\\SFX\\A", 1);
        slot.Request(View::Database, "D:\\SFX\\B", 2);
        assert(!slot.Accept(View::Database, "D:\\SFX\\A", 1));
        assert(slot.Pending());
        assert(slot.Accept(View::Database, "D:\\SFX\\B", 2));
        assert(!slot.Pending());
    }

    // A→B→A: the first A request is replaced, so only the final A generation plays.
    {
        WaitSlot slot;
        slot.Request(View::Database, "D:\\SFX\\A", 1);
        slot.Request(View::Database, "D:\\SFX\\B", 2);
        slot.Request(View::Database, "D:\\SFX\\A", 3);
        assert(!slot.Accept(View::Database, "D:\\SFX\\A", 1));
        assert(slot.Pending());
        assert(slot.Accept(View::Database, "D:\\SFX\\A", 3));
    }

    // Same-scope refresh takeover (the deterministic regression): the intent is
    // keyed by the click-scope epoch, not the search request id. A refresh that
    // supersedes the original request within the same folder/view does NOT
    // advance the epoch, so its delivery still satisfies the intent exactly once;
    // a duplicate delivery must not double-play.
    {
        WaitSlot slot;
        slot.Request(View::Database, "D:\\SFX\\A", 1);  // click: intent on epoch 1
        // Same-scope refresh supersedes the original request; epoch stays 1.
        assert(slot.Matches(View::Database, "D:\\SFX\\A", 1));
        assert(slot.Accept(View::Database, "D:\\SFX\\A", 1));
        assert(!slot.Pending());
        assert(!slot.Accept(View::Database, "D:\\SFX\\A", 1));  // no double-play
    }

    // Clear() drops the wait, e.g. when the user leaves that view.
    {
        WaitSlot slot;
        slot.Request(View::Browser, "D:\\SFX\\A", 4);
        slot.Clear();
        assert(!slot.Pending());
        assert(!slot.Accept(View::Browser, "D:\\SFX\\A", 4));
    }

    // ---- Display-order pick of the first auditionable audio row ----

    // Leading video/image/non-audio rows are skipped, not played.
    {
        const std::vector<Row> rows = {
            {"D:\\SFX\\A\\clip.mp4", ".mp4", false},
            {"D:\\SFX\\A\\poster.png", ".png", false},
            {"D:\\SFX\\A\\Sub", "", true},
            {"D:\\SFX\\A\\empty", "", false},
            {"D:\\SFX\\A\\kick.wav", ".wav", false},
            {"D:\\SFX\\A\\snare.wav", ".wav", false},
        };
        const int position = FirstAudioRowPosition(
            rows.size(), [&rows](std::size_t i) -> const Row& { return rows[i]; }, IsPlayable);
        assert(position == 4);
    }

    // Order is the list's order, not a re-sort: the first row wins even when a
    // different row sorts earlier by name.
    {
        const std::vector<Row> rows = {
            {"D:\\SFX\\A\\zzz.wav", ".wav", false},
            {"D:\\SFX\\A\\aaa.wav", ".wav", false},
        };
        const int position = FirstAudioRowPosition(
            rows.size(), [&rows](std::size_t i) -> const Row& { return rows[i]; }, IsPlayable);
        assert(position == 0);
    }

    // Empty folder or audio-free folder: nothing to play, no fallback.
    {
        const std::vector<Row> empty;
        assert(FirstAudioRowPosition(
                   empty.size(), [&empty](std::size_t i) -> const Row& { return empty[i]; },
                   IsPlayable) == -1);
        const std::vector<Row> mediaOnly = {
            {"D:\\SFX\\A\\clip.mp4", ".mp4", false},
            {"D:\\SFX\\A\\Sub", "", true},
        };
        assert(FirstAudioRowPosition(
                   mediaOnly.size(),
                   [&mediaOnly](std::size_t i) -> const Row& { return mediaOnly[i]; },
                   IsPlayable) == -1);
    }

    // A display-order index list (sorted + filtered) resolves through the same rule.
    {
        const std::vector<Row> entries = {
            {"D:\\SFX\\A\\loop.wav", ".wav", false},
            {"D:\\SFX\\A\\clip.mp4", ".mp4", false},
            {"D:\\SFX\\A\\hit.wav", ".wav", false},
        };
        const std::vector<int> visibleRows = {1, 2, 0};
        const int position = FirstAudioRowPosition(
            visibleRows.size(),
            [&entries, &visibleRows](std::size_t i) -> const Row& {
                return entries[static_cast<std::size_t>(visibleRows[i])];
            },
            IsPlayable);
        assert(position == 1);
        assert(visibleRows[static_cast<std::size_t>(position)] == 2);
    }

    return 0;
}
