#include "FileTypeVisibilityPolicy.h"
#include "clippackage/ClipPackageFormat.h"

#include <algorithm>
#include <cctype>

namespace aura::file_types {
namespace {

void AddExcluded(std::vector<std::string>& output,
                 bool visible,
                 std::initializer_list<const char*> extensions) {
    if (visible) return;
    for (const auto* extension : extensions) output.emplace_back(extension);
}

std::string Normalize(std::string extension) {
    std::transform(extension.begin(), extension.end(), extension.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    if (!extension.empty() && extension.front() == '.') extension.erase(extension.begin());
    return extension;
}

}  // namespace

FileTypeVisibilityPolicy BuildPolicy(const FileTypeVisibility& visibility) {
    FileTypeVisibilityPolicy policy;
    const bool clipPackagesVisible = harken::clippackage::AppEnabled && visibility.showClipPackage;
    policy.allVisible = visibility.showWav && visibility.showMp3 &&
        visibility.showFlac && visibility.showOgg && visibility.showAiff &&
        visibility.showM4a && visibility.showWma && visibility.showOther &&
        clipPackagesVisible && visibility.showWv;
    if (policy.allVisible) return policy;
    AddExcluded(policy.excludedExtensions, visibility.showWav, {".wav", ".wave"});
    AddExcluded(policy.excludedExtensions, visibility.showMp3, {".mp3"});
    AddExcluded(policy.excludedExtensions, visibility.showFlac, {".flac"});
    AddExcluded(policy.excludedExtensions, visibility.showOgg, {".ogg"});
    AddExcluded(policy.excludedExtensions, visibility.showAiff, {".aiff", ".aif"});
#if defined(__APPLE__)
    AddExcluded(policy.excludedExtensions, visibility.showM4a, {".m4a", ".aac", ".mp4"});
#else
    AddExcluded(policy.excludedExtensions, visibility.showM4a, {".m4a"});
#endif
    AddExcluded(policy.excludedExtensions, visibility.showWma, {".wma"});
    AddExcluded(policy.excludedExtensions, visibility.showWv, {".wv"});
    AddExcluded(policy.excludedExtensions, clipPackagesVisible, {harken::clippackage::Extension});
    policy.includeOnlyKnownExtensions = !visibility.showOther;
    policy.losslessWavPackOnly = visibility.showWv && visibility.showLosslessWavPack;
    return policy;
}

bool isVisible(const FileTypeVisibility& visibility, const std::string& extension,
               bool wavPackLossless) {
    const std::string normalized = Normalize(extension);
    if (normalized == "clippackage") return harken::clippackage::AppEnabled && visibility.showClipPackage;
    if (normalized == "wav" || normalized == "wave") return visibility.showWav;
    if (normalized == "mp3") return visibility.showMp3;
    if (normalized == "flac") return visibility.showFlac;
    if (normalized == "ogg") return visibility.showOgg;
    if (normalized == "aiff" || normalized == "aif") return visibility.showAiff;
    if (normalized == "m4a") return visibility.showM4a;
#if defined(__APPLE__)
    if (normalized == "aac" || normalized == "mp4") return visibility.showM4a;
#endif
    if (normalized == "wma") return visibility.showWma;
    if (normalized == "wv") return visibility.showWv &&
        (!visibility.showLosslessWavPack || wavPackLossless);
    return visibility.showOther;
}

}  // namespace aura::file_types
