// 拖出或发送到 DAW 之前，把选中的音频整理成可以直接交付的文件。
// 函数体从 main.cpp 原样搬来；入口说明见 AudioTransferExport.h。

#include "AudioTransferExport.h"

#include "AppState.h"
#include "AudioEngine.h"
#include "Database.h"
#include "DawTarget.h"
#include "DragRenderFile.h"
#include "EmbedScript.h"
#include "FileBrowser.h"
#include "HarkenMeta.h"
#include "MetadataReader.h"
#include "MetadataWriter.h"
#include "SpotRequest.h"
#include "Utils.h"
#include "WindowsMain.h"
#include "clippackage/ReaperProject.h"
#include "platform/filesystem.h"
#include "platform/system.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

// Drag temp files (cleaned up FIFO to avoid unbounded growth)
struct TempDragEntry {
    std::string path;
    std::shared_ptr<const std::string> owner;
};
static std::vector<TempDragEntry> g_tempDragFiles;
static std::string g_lastDragBaseName; // without extension
static int g_lastDragDupCount = 0;

static std::string GetTempDragDirUtf8() {
    return Platform::GetTempDragDirectory();
}

// Clamp drag bounds and title length before collision handling.
static std::string MakeUniqueDragName(const std::string& dirUtf8, const std::string& baseNameNoExt, const std::string& extensionWithDot) {
    std::string finalBase = baseNameNoExt;

    // 1. 强制截断：防止文件名过长导致 Windows 路径超过 MAX_PATH (260) 从而写入失败
    std::wstring wBase = Utf8ToWide(finalBase);
    if (wBase.length() > 100) {
        wBase = wBase.substr(0, 100); // 截断到 100 个字符，绝对安全
        finalBase = WideToUtf8(wBase);
    }

    int suffix = 1;
    std::string candidateName;
    while (true) {
        candidateName = finalBase;
        if (suffix > 1) {
            candidateName += "_" + std::to_string(suffix);
        }
        candidateName += extensionWithDot;

        // 2. 真实系统探测：向操作系统申请独占写入权限，真实验证文件是否被 DAW 占用
#ifdef __APPLE__
        if (!Platform::FileSystem::Exists(dirUtf8 + candidateName)) {
#else
        if (Platform::CanOpenExclusiveWritePath(dirUtf8 + candidateName)) {
#endif
            break;
        }
        suffix++;
    }
    return candidateName;
}

void TrackTempDragFile(const std::string& pathUtf8, std::shared_ptr<const std::string> owner) {
    g_tempDragFiles.push_back({pathUtf8, std::move(owner)});
    const size_t kMaxKeep = 30;
    while (g_tempDragFiles.size() > kMaxKeep) {
        if (!g_tempDragFiles.front().owner)
            Platform::FileSystem::RemoveFile(g_tempDragFiles.front().path);
        g_tempDragFiles.erase(g_tempDragFiles.begin());
    }
}

namespace drag_export {
static void SplitFileNameUtf8(const std::string& pathUtf8, std::string& outStem, std::string& outExtWithDot) {
    try {
        const fs::path p = fs::u8path(pathUtf8);
        outStem = p.stem().u8string();
        outExtWithDot = p.extension().u8string();
    } catch (...) {
        // fallback: naive
        outStem = pathUtf8;
        outExtWithDot = ".wav";
    }
    outStem = SanitizeWindowsName(outStem);
    if (outExtWithDot.empty()) outExtWithDot = ".wav";
}
}

// Unified audio transfer payload builder
// Shared by: StartRegionDrag() and SendToDAW()
// Rule: "what you hear is what you send/drag"

std::string TransferHarkenMetaForPath(AppState& state, const std::string& path) {
    if (path.empty() || !state.database.isOpen()) return std::string();
    const AudioRecord record = state.database.getFileByPath(path);
    if (record.id <= 0) return std::string();
    return record.getMeta("harken_meta");
}

static bool EmbedTransferMetadata(const std::string& tempWavPath,
                                  const std::string& sourcePath,
                                  uint64_t regionStartFrame,
                                  const EmbedExtraParams& stem,
                                  uint64_t* outSpotInTime = nullptr,
                                  const std::string& harkenMetaJson = std::string()) {
    AudioMetadata metadata;
    MetadataReader::readMetadata(sourcePath, metadata);
    const uint64_t sourceTimeReference = metadata.bwTimeStamp;
    const uint64_t spotInTime = sourceTimeReference + regionStartFrame;
    if (outSpotInTime) *outSpotInTime = spotInTime;

    std::unordered_map<std::string, std::string> fields;
    auto put = [&](const char* key, const std::string& value) {
        if (!value.empty()) fields[key] = value;
    };
    put("Description", !metadata.description.empty() ? metadata.description : metadata.bwDescription);
    put("BWDescription", metadata.bwDescription);
    put("BWOriginator", metadata.originator);
    put("BWOriginatorRef", metadata.originatorRef);
    put("BWDate", metadata.originationDate);
    put("BWTime", metadata.originationTime);
    put("Category", metadata.category);
    put("SubCategory", metadata.subcategory);
    put("Keywords", metadata.keywords);
    put("Library", metadata.library);
    put("Designer", metadata.designer);
    put("Artist", metadata.artist);
    put("Manufacturer", metadata.manufacturer);
    put("CDTitle", metadata.album);
    put("TrackTitle", metadata.title);
    put("URL", metadata.url);
    put("Notes", metadata.notes);
    put("ixmlProject", metadata.project);
    put("Scene", metadata.scene);
    put("Take", metadata.take);
    put("Tape", metadata.tape);
    const HarkenMeta::Values harkenValues = HarkenMeta::Parse(harkenMetaJson);
    put("HarkenCategory", harkenValues.category);
    put("HarkenFunction", harkenValues.function);

    EmbedConfig config = EmbedEngine::getDefaultConfig();
    BEXTData bext;
    IXMLData ixml;
    SteinbergData steinberg;
    ID3EmbedData id3;
    LISTInfoData list;
    EmbedEngine::buildEmbedData(fields, "WAVE", config, stem, bext, ixml, steinberg, id3, list);
    ixml.circled = metadata.circled;

    MetadataFieldPatch patch;
    patch.title = !id3.title.empty() ? id3.title : metadata.title;
    patch.artist = !id3.leadArtist.empty() ? id3.leadArtist : metadata.artist;
    patch.description = !bext.description.empty() ? bext.description : metadata.description;
    patch.keywords = EmbedEngine::getField(fields, "Keywords");
    patch.category = EmbedEngine::getField(fields, "Category");
    patch.album = !id3.album.empty() ? id3.album : metadata.album;
    patch.comment = !id3.comment.empty() ? id3.comment : metadata.comment;
    patch.genre = !id3.contentType.empty() ? id3.contentType : metadata.genre;
    patch.bwOriginator = bext.originator;
    patch.bwOriginatorRef = bext.originatorRef;
    patch.bwDate = bext.date;
    patch.bwTime = bext.time;
    patch.bwUMID = metadata.umid;
    patch.bwTimeReference = spotInTime;
    patch.hasTimeReference = true;
    patch.ixmlChunk = EmbedEngine::serializeIXML(ixml);

    std::string error;
    const bool wroteFields = MetadataWriter::writeMetadataFields(tempWavPath, patch, error);
    if (!wroteFields) {
        AppendDiagLogF(L"Transfer EmbedTransferMetadata: writeMetadataFields failed path=%s error=%hs",
                       Utf8ToWide(tempWavPath).c_str(), error.c_str());
    }

    if (metadata.albumArt.hasData()) {
        if (!MetadataWriter::writeAlbumArt(tempWavPath, metadata.albumArt.data, metadata.albumArt.mimeType)) {
            AppendDiagLogF(L"Transfer EmbedTransferMetadata: writeAlbumArt failed path=%s",
                           Utf8ToWide(tempWavPath).c_str());
        }
    }

    return wroteFields;
}

static void LogSpotRequestDiag(const SpotRequest& spot) {
    AppendDiagLogF(L"Transfer SpotRequest daw=%s region=%d dst=%s name=%s frames=%llu rate=%u start=%llu stop=%llu spot=%llu streams=%d",
                   Utf8ToWide(spot.daw).c_str(),
                   spot.spotAsRegion ? 1 : 0,
                   Utf8ToWide(spot.destinationFilePath).c_str(),
                   Utf8ToWide(spot.regionName).c_str(),
                   (unsigned long long)spot.totalFrames,
                   spot.sampleRate,
                   (unsigned long long)spot.startSample,
                   (unsigned long long)spot.stopSample,
                   (unsigned long long)spot.spotInTime,
                   spot.spotIntoStreams);
}

static const char* TransferChannelSoloSuffix(int soloMode) {
    switch (soloMode) {
    case 1: return "_L";
    case 2: return "_R";
    case 3: return "_C";
    case 4: return "_LFE";
    case 5: return "_LS";
    case 6: return "_RS";
    case 7: return "_BL";
    case 8: return "_BR";
    default:
        static thread_local char buf[16];
        snprintf(buf, sizeof(buf), "_C%d", soloMode);
        return buf;
    }
}

bool PrepareCurrentAudioForTransfer(AudioEngine& engine,
                                           std::vector<std::string>& outFiles,
                                           std::string& outError,
                                           float regionFadeInNorm,
                                           float regionFadeOutNorm,
                                           bool keepHarkenSearchProcessingSuffix,
                                           const std::string& harkenMetaJson) {
    if (!engine.isLoaded()) { outError = "No audio loaded"; return false; }

    const AudioEngine::TransferProcessingSnapshot processingSnapshot =
        engine.captureTransferProcessingSnapshot();
    const float inPt = processingSnapshot.inPoint;
    const float outPt = processingSnapshot.outPoint;
    const bool hasPitch = std::abs(processingSnapshot.pitchSemitones) > 0.01f;
    const bool hasVolume = std::abs(processingSnapshot.volume - 1.0f) > 0.01f;
    const bool hasPan = std::abs(processingSnapshot.pan) > 0.001f;
    const bool hasReverse = processingSnapshot.reverse;
    const bool hasMono = processingSnapshot.mono;
    const int chSolo = processingSnapshot.channelSolo;
    bool hasSolo    = (chSolo != 0);
    const bool hasCenter = std::abs(processingSnapshot.centerSense) > 0.001f;
    const bool hasMagicEQ = processingSnapshot.magicEQ.enabled;
    const bool needsProc = hasPitch || hasVolume || hasPan || hasReverse || hasMono ||
                           hasSolo || hasCenter || hasMagicEQ;

    constexpr float kEps = 0.001f;
    bool hasRegion = !(inPt < kEps && outPt > (1.0f - kEps));

    if (needsProc || hasRegion) {
        std::string stem, ext;
        drag_export::SplitFileNameUtf8(engine.getFileInfo().filePath, stem, ext);
        std::string suffix;
        if (keepHarkenSearchProcessingSuffix) {
            suffix = hasRegion ? "_region" : "";
            if (hasPitch)   suffix += "_pitch";
            if (hasVolume)  suffix += "_vol";
            if (hasPan)     suffix += "_pan";
            if (hasReverse) suffix += "_rev";
            if (hasMono)    suffix += "_mono";
            if (hasSolo)    suffix += TransferChannelSoloSuffix(chSolo);
            if (hasCenter)  suffix += "_center";
            if (hasMagicEQ) suffix += "_eq";
        }

        std::string tempDir = GetTempDragDirUtf8();
        if (tempDir.empty()) { outError = "Drag temporary directory unavailable"; return false; }
        std::string finalName = MakeUniqueDragName(tempDir, stem + suffix, ".wav");
        const std::string tempFile = tempDir + finalName;
        DragRenderFile output(tempFile, kStageNamedDragRender && !suffix.empty());
        if (output.path().empty()) { outError = "Drag staging failed"; return false; }

        ExportRegionInfo info;
        if (!engine.exportRegion(output.path(), regionFadeInNorm, regionFadeOutNorm, &info,
                                 &processingSnapshot)) {
            outError = engine.getLastExportError().empty() ? "Export failed" : engine.getLastExportError();
            return false;
        }
        uint64_t spotInTime = info.regionStartFrame;
        EmbedExtraParams embedStem;
        EmbedTransferMetadata(output.path(), engine.getFileInfo().filePath, info.regionStartFrame, embedStem,
                              &spotInTime, harkenMetaJson);
        if (!output.publish()) { outError = "Drag file publication failed"; return false; }
        SpotRequest spot;
        spot.daw = "drag";
        spot.spotAsRegion = true;
        spot.destinationFilePath = tempFile;
        spot.regionName = finalName;
        spot.totalFrames = info.totalFrames;
        spot.sampleRate = info.sampleRate;
        spot.startSample = info.regionStartFrame;
        spot.stopSample = info.regionStartFrame + info.framesWritten;
        spot.spotInTime = spotInTime;
        spot.spotIntoStreams = (int)info.channels;
        LogSpotRequestDiag(spot);
        TrackTempDragFile(tempFile);
        outFiles.push_back(tempFile);
        return true;
    }

    outFiles.push_back(engine.getFileInfo().filePath);
    return true;
}

static bool TransferHasProcessing(const AudioEngine::TransferProcessingSnapshot& snapshot) {
    return std::abs(snapshot.pitchSemitones) > 0.01f ||
           std::abs(snapshot.volume - 1.0f) > 0.01f ||
           std::abs(snapshot.pan) > 0.001f ||
           std::abs(snapshot.centerSense) > 0.001f ||
           snapshot.reverse ||
           snapshot.channelSolo != 0 ||
           snapshot.mono ||
           snapshot.magicEQ.enabled;
}

static bool TransferHasRegion(const AudioEngine::TransferProcessingSnapshot& snapshot) {
    constexpr float kEps = 0.001f;
    return snapshot.inPoint > kEps || snapshot.outPoint < (1.0f - kEps);
}

static std::string BuildTransferSuffix(
    const AudioEngine::TransferProcessingSnapshot& snapshot,
    bool hasRegion,
    bool keepHarkenSearchProcessingSuffix) {
    if (!keepHarkenSearchProcessingSuffix) return "";
    std::string suffix = hasRegion ? "_region" : "";
    if (std::abs(snapshot.pitchSemitones) > 0.01f) suffix += "_pitch";
    if (std::abs(snapshot.volume - 1.0f) > 0.01f) suffix += "_vol";
    if (std::abs(snapshot.pan) > 0.001f) suffix += "_pan";
    if (snapshot.reverse) suffix += "_rev";
    if (snapshot.mono) suffix += "_mono";
    if (snapshot.channelSolo != 0) suffix += TransferChannelSoloSuffix(snapshot.channelSolo);
    if (std::abs(snapshot.centerSense) > 0.001f) suffix += "_center";
    return suffix;
}

static bool ExportFileWithCurrentTransferProcessing(AudioEngine& currentEngine,
                                                    const std::string& sourcePath,
                                                    bool includeRegion,
                                                    float regionFadeInNorm,
                                                    float regionFadeOutNorm,
                                                    bool keepHarkenSearchProcessingSuffix,
                                                    const AudioEngine::TransferProcessingSnapshot& processingSnapshot,
                                                    const std::string& harkenMetaJson,
                                                    std::string& outFile,
                                                    std::string& outError) {
    outFile.clear();
    outError.clear();
    if (sourcePath.empty()) {
        outError = "Empty transfer path";
        return false;
    }

    std::string stem, ext;
    drag_export::SplitFileNameUtf8(sourcePath, stem, ext);
    std::string tempDir = GetTempDragDirUtf8();
    if (tempDir.empty()) { outError = "Drag temporary directory unavailable"; return false; }
    const auto suffix = BuildTransferSuffix(processingSnapshot, includeRegion, keepHarkenSearchProcessingSuffix);
    std::string finalName = MakeUniqueDragName(tempDir, stem + suffix, ".wav");
    const std::string tempFile = tempDir + finalName;
    DragRenderFile output(tempFile, kStageNamedDragRender && !suffix.empty());
    if (output.path().empty()) { outError = "Drag staging failed"; return false; }

    const bool useCurrentEngineRegion =
        includeRegion &&
        currentEngine.isLoaded() &&
        currentEngine.getFileInfo().filePath == sourcePath;

    const bool currentEngineMatchesSource =
        currentEngine.isLoaded() &&
        currentEngine.getFileInfo().filePath == sourcePath;
    uint64_t regionStartFrame = 0;
    uint64_t exportedFrames = currentEngineMatchesSource ? currentEngine.getFileInfo().totalFrames : 0;
    uint64_t totalFrames = currentEngineMatchesSource ? currentEngine.getFileInfo().totalFrames : 0;
    uint32_t sampleRate = currentEngineMatchesSource ? currentEngine.getFileInfo().sampleRate : 0;
    uint32_t channels = currentEngineMatchesSource ? currentEngine.getFileInfo().channels : 0;
    if (useCurrentEngineRegion) {
        ExportRegionInfo info;
        if (!currentEngine.exportRegion(output.path(), regionFadeInNorm, regionFadeOutNorm, &info,
                                        &processingSnapshot)) {
            outError = currentEngine.getLastExportError().empty() ? "Export failed" : currentEngine.getLastExportError();
            return false;
        }
        regionStartFrame = info.regionStartFrame;
        exportedFrames = info.framesWritten;
        totalFrames = info.totalFrames;
        sampleRate = info.sampleRate;
        channels = info.channels;
    } else {
        if (!currentEngine.exportFileProcessed(sourcePath, output.path(), &processingSnapshot)) {
            outError = currentEngine.getLastExportError().empty() ? "Export failed" : currentEngine.getLastExportError();
            return false;
        }
    }
    uint64_t spotInTime = regionStartFrame;
    EmbedExtraParams embedStem;
    EmbedTransferMetadata(output.path(), sourcePath, regionStartFrame, embedStem, &spotInTime, harkenMetaJson);
    if (!output.publish()) { outError = "Drag file publication failed"; return false; }
    SpotRequest spot;
    spot.daw = "drag";
    spot.spotAsRegion = includeRegion;
    spot.destinationFilePath = tempFile;
    spot.regionName = finalName;
    spot.totalFrames = totalFrames;
    spot.sampleRate = sampleRate;
    spot.startSample = regionStartFrame;
    spot.stopSample = regionStartFrame + exportedFrames;
    spot.spotInTime = spotInTime;
    spot.spotIntoStreams = (int)channels;
    LogSpotRequestDiag(spot);

    TrackTempDragFile(tempFile);
    outFile = tempFile;
    return true;
}

bool BuildTransferPayloadForPaths(AudioEngine& engine,
                                         const std::vector<std::string>& sourcePaths,
                                         bool allowRegion,
                                         float regionFadeInNorm,
                                         float regionFadeOutNorm,
                                         bool keepHarkenSearchProcessingSuffix,
                                         std::vector<std::string>& outFiles,
                                         std::string& outError,
                                         Database* database) {
    if (sourcePaths.empty()) {
        outError = "No files selected";
        return false;
    }

    constexpr size_t kMax = 200;
    const size_t count = (std::min)(sourcePaths.size(), kMax);
    const bool multiSelect = count > 1;
    const AudioEngine::TransferProcessingSnapshot processingSnapshot =
        engine.captureTransferProcessingSnapshot();
    const bool hasProcessing = engine.isLoaded() && TransferHasProcessing(processingSnapshot);
    const bool hasRegion = allowRegion && engine.isLoaded() && TransferHasRegion(processingSnapshot);
    const std::string currentPath = engine.isLoaded() ? engine.getFileInfo().filePath : std::string();

    outFiles.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (sourcePaths[i].empty()) continue;

        if (harken::reaper_project::AppEnabled && harken::reaper_project::IsProjectPath(sourcePaths[i])) {
            const auto native = harken::reaper_project::NativeTransferPath(Utf8ToPath(sourcePaths[i]));
            if (native.empty()) {
                outError = "REAPER 工程文件缺失或无法读取";
                return false;
            }
            outFiles.push_back(PathToUtf8(native));
            continue;
        }

        std::string normalizedPath = sourcePaths[i];
#ifdef _WIN32
        // Windows paths only; macOS keeps its native '/' paths so AppKit and
        // the exporter get a file that exists.
        std::replace(normalizedPath.begin(), normalizedPath.end(), '/', '\\');
#endif

        const bool isCurrentFile = !currentPath.empty() && currentPath == normalizedPath;
        const bool includeRegionForThisFile = !multiSelect && isCurrentFile && hasRegion;
        const bool shouldUseProcessedCopy =
            multiSelect ? hasProcessing : (isCurrentFile && (hasProcessing || includeRegionForThisFile));

        if (!shouldUseProcessedCopy) {
            outFiles.push_back(normalizedPath);
            continue;
        }

        std::string processedFile;
        std::string harkenMeta;
        if (database) {
            const AudioRecord record = database->getFileByPath(sourcePaths[i]);
            if (record.id > 0) harkenMeta = record.getMeta("harken_meta");
        }
        if (!ExportFileWithCurrentTransferProcessing(
                engine,
                normalizedPath,
                includeRegionForThisFile,
                regionFadeInNorm,
                regionFadeOutNorm,
                keepHarkenSearchProcessingSuffix,
                processingSnapshot,
                harkenMeta,
                processedFile,
                outError)) {
            return false;
        }
        outFiles.push_back(processedFile);
    }

    if (outFiles.empty()) {
        outError = "No valid file paths";
        return false;
    }
    return true;
}

std::vector<std::string> BuildBrowserTransferSourcePaths(const AppState& state,
                                                                const std::vector<FileEntry>& entries,
                                                                int anchorEntryIndex) {
    std::vector<std::string> paths;
    auto addPathIfFile = [&](int idx) {
        if (idx < 0 || idx >= (int)entries.size()) return;
        const auto& entry = entries[(size_t)idx];
        if (entry.isDirectory || entry.fullPath.empty()) return;
        if (std::find(paths.begin(), paths.end(), entry.fullPath) == paths.end()) {
            paths.push_back(entry.fullPath);
        }
    };

    const bool anchorIsPartOfMultiSelect =
        anchorEntryIndex >= 0 &&
        state.browserSelectedIndicesSet.size() > 1 &&
        state.browserSelectedIndicesSet.count(anchorEntryIndex) > 0;
    if (anchorIsPartOfMultiSelect) {
        for (int idx : state.browserSelectedIndicesSet) {
            addPathIfFile(idx);
        }
        if (!paths.empty()) {
            return paths;
        }
    }

    addPathIfFile(anchorEntryIndex);
    if (!paths.empty()) {
        return paths;
    }

    for (int idx : state.browserSelectedIndicesSet) {
        addPathIfFile(idx);
    }
    if (!paths.empty()) {
        return paths;
    }

    addPathIfFile(state.fileBrowser.getSelectedIndex());
    return paths;
}

bool BuildTransferPayload(AppState& state,
                                 std::vector<std::string>& outFiles,
                                 std::string& outError) {
    auto selected = state.getSelectedRecords();
    if (selected.empty() && state.selectedResultIndex >= 0 &&
        state.selectedResultIndex < (int)state.searchResults.size())
        selected.push_back(state.searchResults[state.selectedResultIndex]);
    std::vector<std::string> selectedPaths;
    selectedPaths.reserve(selected.size());
    for (const auto& record : selected) {
        if (!record.filePath.empty()) {
            selectedPaths.push_back(record.filePath);
        }
    }
    if (selectedPaths.empty()) {
        if (state.audioEngine.isLoaded()) {
            return PrepareCurrentAudioForTransfer(
                state.audioEngine,
                outFiles,
                outError,
                state.uiState.regionFadeInNorm,
                state.uiState.regionFadeOutNorm,
                state.settings.keepHarkenSearchOutputProcessingSuffix,
                TransferHarkenMetaForPath(state, state.audioEngine.getFileInfo().filePath));
        }
        outError = "No files selected";
        return false;
    }
    return BuildTransferPayloadForPaths(
        state.audioEngine,
        selectedPaths,
        true,
        state.uiState.regionFadeInNorm,
        state.uiState.regionFadeOutNorm,
        state.settings.keepHarkenSearchOutputProcessingSuffix,
        outFiles,
        outError,
        &state.database);
}

// Legacy wrapper (kept for existing keyboard shortcut callers)
// Legacy wrapper — delegates to BuildTransferPayload for unified drag/send logic
bool BuildTransferPayloadForSourcePaths(AppState& state,
                                               const DawTarget& target,
                                               const std::vector<std::string>& sourcePaths,
                                               std::vector<std::string>& outFiles,
                                               std::string& outError) {
    (void)target;
    return BuildTransferPayloadForPaths(
        state.audioEngine,
        sourcePaths,
        true,
        state.uiState.regionFadeInNorm,
        state.uiState.regionFadeOutNorm,
        state.settings.keepHarkenSearchOutputProcessingSuffix,
        outFiles,
        outError,
        &state.database);
}
