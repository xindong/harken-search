#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <windows.h>

namespace HarkenSearch::ProToolsExternalSpot {

// A drag released over Pro Tools is handed to Pro Tools itself, which places
// the file on the lane under the cursor and adds it to the Clip List.
// The drop is accepted only when that lane is an existing audio track whose
// channel count matches the file. A mismatch, or the empty area under the
// last track, is rejected so Pro Tools does not create a track.
enum class DropDecision {
    NotProTools,
    Native,
    Reject,
    Placed,
};

DropDecision DecideDragRelease(const std::vector<std::string>& pathsUtf8);
bool RunMediumIntegrityFileDrag(const std::vector<std::string>& pathsUtf8,
                                void (*pump)(),
                                HRESULT& dragResult,
                                DWORD& effect);

// Soundly Spot2Region.pyd / Soundminer build this document and send it with
// WM_COPYDATA (dwData = 'XMLR') to the hidden window class ptOpenWindowClass.
// trackNum -99 only fills the Clip List. It is not the drag path.
struct SpotFile {
    std::string pathUtf8;
    std::string clipNameUtf8;
    std::uint64_t startSample = 0;
    std::uint64_t stopSample = 0;
    std::int64_t sampleLoc = 0;
    int trackNum = 0;
    int trackOffset = 0;
    int stream = 0;
};

std::string BuildSpotRegionXml(const SpotFile& file);
bool TryReadWavFrameCount(const std::wstring& path, std::uint64_t& framesOut);

bool CursorIsOverProTools();
bool SpotWindowAvailable();
HWND ProToolsRootUnderCursor();
void LogDragReleaseDecision();
bool SendSpotRegion(const SpotFile& file);
bool SpotDraggedFiles(const std::vector<std::string>& pathsUtf8);

}
