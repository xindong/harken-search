// SoundManager - 文件传输/转换引擎模块
// TransferEngine.cpp - 目录结构生成和传输逻辑
// File transfer naming and destination helpers for library delivery.

#include "TransferEngine.h"
#include "MetadataReader.h"
#include "platform/filesystem.h"
#include <algorithm>
#include <sstream>
#include <cmath>

TransferDestinationResolution TransferEngine::resolveExistingDestinationPath(
    const std::string& requestedPath,
    ExistingFileBehavior behavior,
    int maxSuffix) {
    namespace fs = std::filesystem;
    TransferDestinationResolution result;
    result.path = requestedPath;
    if (requestedPath.empty()) {
        result.shouldCopy = false;
        result.errorMessage = "Destination path is empty";
        return result;
    }

    std::string probeError;
    const auto requestedStatus = Platform::FileSystem::ProbePath(requestedPath, &probeError);
    if (requestedStatus == Platform::FileSystem::PathStatus::Error) {
        result.shouldCopy = false;
        result.errorMessage = probeError;
        return result;
    }
    if (requestedStatus == Platform::FileSystem::PathStatus::Missing) return result;

    if (behavior == ExistingFileBehavior::SkipExisting ||
        behavior == ExistingFileBehavior::UpdateMetadata) {
        result.shouldCopy = false;
        result.skipped = true;
        return result;
    }
    if (behavior == ExistingFileBehavior::ReplaceExisting) {
        result.wouldOverwrite = true;
        return result;
    }

    const fs::path requested = fs::u8path(requestedPath);
    const fs::path parent = requested.parent_path();
    const std::string stem = requested.stem().u8string();
    const std::string ext = requested.extension().u8string();
    for (int i = 1; i <= maxSuffix; ++i) {
        const fs::path candidate = parent / (stem + "_" + std::to_string(i) + ext);
        probeError.clear();
        const auto candidateStatus = Platform::FileSystem::ProbePath(
            candidate.u8string(), &probeError);
        if (candidateStatus == Platform::FileSystem::PathStatus::Missing) {
            result.path = candidate.u8string();
            return result;
        }
        if (candidateStatus == Platform::FileSystem::PathStatus::Error) {
            result.shouldCopy = false;
            result.errorMessage = probeError;
            return result;
        }
    }

    result.shouldCopy = false;
    result.errorMessage = "No free destination suffix";
    return result;
}

// Helpers

char TransferEngine::getPathDivider() {
#ifdef _WIN32
    return '\\';
#else
    return '/';
#endif
}

std::string TransferEngine::cleanFieldForPath(const std::string& field) {
    if (field.empty()) return "";
    std::string result = field;
    // Normalize separators for destination-friendly mirror paths.
    for (auto& c : result) {
        if (c == ':') c = ' ';
        else if (c == '/') c = '_';
        else if (c == '\\') c = '_';
        else if (c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') c = '_';
    }
    return result;
}

static std::string getFieldOrError(const std::unordered_map<std::string, std::string>& metadata,
                                    const std::string& field, std::string& errorMessage) {
    auto it = metadata.find(field);
    if (it == metadata.end() || it->second.empty()) {
        errorMessage = "Missing " + field + " field";
        return "";
    }
    return it->second;
}

// Generate Destination Folder Path

std::string TransferEngine::generateDestFolderPath(
    FolderNamingStrategy strategy,
    const std::string& exportFolder,
    const std::unordered_map<std::string, std::string>& metadata,
    std::string& errorMessage) {
    
    char pd = getPathDivider();
    std::string base = exportFolder;
    if (!base.empty() && base.back() != pd && base.back() != '/' && base.back() != '\\') {
        base += pd;
    }
    
    auto getField = [&](const std::string& name) -> std::string {
        return getFieldOrError(metadata, name, errorMessage);
    };
    
    auto clean = [](const std::string& f) { return cleanFieldForPath(f); };
    
    switch (strategy) {
        case FolderNamingStrategy::SingleFolder:
            return base;
            
        case FolderNamingStrategy::ByCategory: {
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            return base + clean(cat) + pd;
        }
        
        case FolderNamingStrategy::ByCategorySubCategory: {
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            std::string sub = getField("SubCategory");
            if (sub.empty()) return "";
            return base + clean(cat) + pd + clean(sub) + pd;
        }
        
        case FolderNamingStrategy::ByCategoryOptionalSubCategory: {
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            std::string result = base + clean(cat) + pd;
            auto subIt = metadata.find("SubCategory");
            if (subIt != metadata.end() && !subIt->second.empty()) {
                result += clean(subIt->second) + pd;
            }
            return result;
        }
        
        case FolderNamingStrategy::ByCategorySubCategoryCDTitle: {
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            std::string sub = getField("SubCategory");
            if (sub.empty()) return "";
            std::string cd = getField("CDTitle");
            if (cd.empty()) return "";
            return base + clean(cat) + pd + clean(sub) + pd + clean(cd) + pd;
        }
        
        case FolderNamingStrategy::ByLibrary: {
            auto cdIt = metadata.find("CDTitle");
            if (cdIt != metadata.end() && !cdIt->second.empty()) {
                return base + clean(cdIt->second) + pd;
            }
            auto libIt = metadata.find("Library");
            if (libIt != metadata.end() && !libIt->second.empty()) {
                return base + clean(libIt->second) + pd;
            }
            errorMessage = "Missing Library/CDTitle field";
            return "";
        }
        
        case FolderNamingStrategy::ByLibraryCategory: {
            std::string lib = getField("Library");
            if (lib.empty()) return "";
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            return base + clean(lib) + pd + clean(cat) + pd;
        }
        
        case FolderNamingStrategy::ByLibraryCategorySubCategory: {
            std::string lib = getField("Library");
            if (lib.empty()) return "";
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            std::string sub = getField("SubCategory");
            if (sub.empty()) return "";
            return base + clean(lib) + pd + clean(cat) + pd + clean(sub) + pd;
        }
        
        case FolderNamingStrategy::ByLibraryVolume: {
            std::string lib = getField("Library");
            if (lib.empty()) return "";
            std::string vol = getField("Volume");
            if (vol.empty()) return "";
            return base + clean(lib) + pd + clean(vol) + pd;
        }
        
        case FolderNamingStrategy::ByLibraryVolumeCDTitle: {
            std::string lib = getField("Library");
            if (lib.empty()) return "";
            std::string vol = getField("Volume");
            if (vol.empty()) return "";
            std::string cd = getField("CDTitle");
            if (cd.empty()) return "";
            return base + clean(lib) + pd + clean(vol) + pd + clean(cd) + pd;
        }
        
        case FolderNamingStrategy::ByLibraryCDTitle: {
            std::string lib = getField("Library");
            if (lib.empty()) return "";
            std::string cd = getField("CDTitle");
            if (cd.empty()) return "";
            return base + clean(lib) + pd + clean(cd) + pd;
        }
        
        case FolderNamingStrategy::ByShowCategory: {
            std::string show = getField("Show");
            if (show.empty()) return "";
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            return base + clean(show) + pd + clean(cat) + pd;
        }
        
        case FolderNamingStrategy::ByShowCategorySubCategory: {
            std::string show = getField("Show");
            if (show.empty()) return "";
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            std::string sub = getField("SubCategory");
            if (sub.empty()) return "";
            return base + clean(show) + pd + clean(cat) + pd + clean(sub) + pd;
        }
        
        case FolderNamingStrategy::ByShowCategoryOptionalSubCategory: {
            std::string show = getField("Show");
            if (show.empty()) return "";
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            std::string result = base + clean(show) + pd + clean(cat) + pd;
            auto subIt = metadata.find("SubCategory");
            if (subIt != metadata.end() && !subIt->second.empty()) {
                result += clean(subIt->second) + pd;
            }
            return result;
        }
        
        case FolderNamingStrategy::ByDesignerCategorySubCategory: {
            std::string des = getField("Designer");
            if (des.empty()) return "";
            std::string cat = getField("Category");
            if (cat.empty()) return "";
            std::string sub = getField("SubCategory");
            if (sub.empty()) return "";
            return base + clean(des) + pd + clean(cat) + pd + clean(sub) + pd;
        }
        
        case FolderNamingStrategy::ByComposer: {
            std::string comp = getField("Composer");
            if (comp.empty()) return "";
            return base + clean(comp) + pd;
        }
        
        case FolderNamingStrategy::ByChannelLayout: {
            std::string ch = getField("ChannelLayout");
            if (ch.empty()) return "";
            std::string cleaned = clean(ch);
            // Remove slashes from channel layout
            cleaned.erase(std::remove(cleaned.begin(), cleaned.end(), '/'), cleaned.end());
            return base + cleaned + pd;
        }
        
        case FolderNamingStrategy::MirrorSource: {
            auto pathIt = metadata.find("Pathname");
            if (pathIt == metadata.end() || pathIt->second.empty()) {
                errorMessage = "Missing Pathname field";
                return "";
            }
            std::string originalPath = pathIt->second;
            
#ifdef _WIN32
            // On Windows, strip drive letter prefix for mirroring
            if (originalPath.length() >= 3 && originalPath[1] == ':') {
                originalPath = originalPath.substr(2);
            }
            // Convert forward slashes to backslashes
            for (auto& c : originalPath) {
                if (c == '/') c = '\\';
            }
#else
            // On macOS, strip /Volumes/DriveName or /Users/Username prefix
            if (originalPath.find("/Volumes/") == 0) {
                size_t secondSlash = originalPath.find('/', 9);
                if (secondSlash != std::string::npos)
                    originalPath = originalPath.substr(secondSlash);
            } else if (originalPath.find("/Users/") == 0) {
                size_t secondSlash = originalPath.find('/', 7);
                if (secondSlash != std::string::npos)
                    originalPath = originalPath.substr(secondSlash);
            }
#endif
            return base + originalPath;
        }
        
        default:
            errorMessage = "Unknown folder naming strategy";
            return "";
    }
}

// Strategy List

std::vector<std::pair<FolderNamingStrategy, std::string>> TransferEngine::getFolderStrategyList() {
    return {
        {FolderNamingStrategy::SingleFolder,                      "Build Using Single Folder"},
        {FolderNamingStrategy::ByCategory,                        "Build Using Category"},
        {FolderNamingStrategy::ByCategorySubCategory,             "Build Using Category then SubCategory"},
        {FolderNamingStrategy::ByCategoryOptionalSubCategory,     "Build Using Category then [optional] SubCategory"},
        {FolderNamingStrategy::ByCategorySubCategoryCDTitle,      "Build Using Category then SubCategory then CDTitle"},
        {FolderNamingStrategy::ByLibraryCategory,                 "Build Using Library then Category"},
        {FolderNamingStrategy::ByLibraryCategorySubCategory,      "Build Using Library then Category then SubCategory"},
        {FolderNamingStrategy::ByLibraryVolume,                   "Build Using Library then Volume"},
        {FolderNamingStrategy::ByLibraryVolumeCDTitle,            "Build Using Library then Volume then CDTitle"},
        {FolderNamingStrategy::ByLibraryCDTitle,                  "Build Using Library then CDTitle"},
        {FolderNamingStrategy::ByShowCategory,                    "Build Using Show then Category"},
        {FolderNamingStrategy::ByShowCategorySubCategory,         "Build Using Show then Category then SubCategory"},
        {FolderNamingStrategy::ByShowCategoryOptionalSubCategory, "Build Using Show then Category then [optional] SubCategory"},
        {FolderNamingStrategy::ByDesignerCategorySubCategory,     "Build Using Designer then Category then SubCategory"},
        {FolderNamingStrategy::ByComposer,                        "Build Using Composer"},
        {FolderNamingStrategy::ByChannelLayout,                   "Build Using ChannelLayout"},
        {FolderNamingStrategy::MirrorSource,                      "Mirror Source Folder Structure"}
    };
}

// Format Choices

std::vector<std::pair<std::string, uint32_t>> TransferEngine::getSampleRateChoices() {
    return {
        {"44.1 kHz", 44100},
        {"48 kHz",   48000},
        {"88.2 kHz", 88200},
        {"96 kHz",   96000},
        {"192 kHz",  192000}
    };
}

std::vector<std::pair<std::string, int>> TransferEngine::getBitDepthChoices() {
    return {
        {"16 bit", 16},
        {"24 bit", 24}
    };
}

std::vector<std::pair<std::string, TransferFileType>> TransferEngine::getFileTypeChoices() {
    return {
        {"Broadcast Wave", TransferFileType::WAV},
        {"AIFF",           TransferFileType::AIFF},
        {"FLAC (Lossless)", TransferFileType::FLAC},
        {"MP3",            TransferFileType::MP3},
        {"Source Format",  TransferFileType::SourceFormat}
    };
}

std::vector<std::pair<std::string, ExistingFileBehavior>> TransferEngine::getExistingBehaviorChoices() {
    return {
        {"Always Create New", ExistingFileBehavior::AlwaysCreateNew},
        {"Skip Existing",     ExistingFileBehavior::SkipExisting},
        {"Update Metadata",   ExistingFileBehavior::UpdateMetadata},
        {"Replace Existing",  ExistingFileBehavior::ReplaceExisting}
    };
}

// Default Prefs

TransferPrefs TransferEngine::getDefaultPrefs() {
    return TransferPrefs(); // Use struct defaults
}
