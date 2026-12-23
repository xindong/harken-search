#pragma once

// The reads a scan makes for one file, in order: audio format, tags, artwork.
//
// They run inside FileReadGuard::Run, which walks away from them when the scan
// is paused or stopped. The tag and artwork readers do not read through the
// guard, so they would not notice: a reader left behind on a failing disk went
// on to read the same bad file twice more and kept the disk busy for whatever
// ran next. Each step therefore starts only while the scan still wants it.

#include "FileReadGuard.h"

#include <atomic>

namespace HarkenSearch {

// readInfo returns false when the file is not audio the scan can take in.
template <typename ReadInfo, typename ReadTags, typename ReadArt>
void ReadScanFileSteps(const std::atomic<bool>& stop, ReadInfo readInfo, ReadTags readTags, ReadArt readArt) {
    if (!readInfo()) return;
    FileReadGuard::NoteProgress();
    if (stop.load(std::memory_order_acquire)) return;
    readTags();
    FileReadGuard::NoteProgress();
    if (stop.load(std::memory_order_acquire)) return;
    readArt();
}

}  // namespace HarkenSearch
