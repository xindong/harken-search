#include "src/FileTypeVisibilityPolicy.h"

#include <algorithm>
#include <cassert>

int main() {
    using namespace aura::file_types;
    FileTypeVisibility visibility;
    visibility.showWav = false;
    visibility.showOther = false;
    const auto policy = BuildPolicy(visibility);
    assert(!policy.allVisible);
    assert(policy.includeOnlyKnownExtensions);
    assert(policy.excludedExtensions.size() == 3);
    assert(!policy.losslessWavPackOnly);
    assert(!isVisible(visibility, ".wav"));
    assert(!isVisible(visibility, "WAVE"));
    assert(isVisible(visibility, ".mp3"));
    assert(!isVisible(visibility, ".unknown"));

    FileTypeVisibility lossless;
    lossless.showMp3 = lossless.showOgg = lossless.showM4a = false;
    lossless.showWma = lossless.showOther = false;
    lossless.showLosslessWavPack = true;
    const auto losslessPolicy = BuildPolicy(lossless);
    assert(losslessPolicy.losslessWavPackOnly);
    assert(losslessPolicy.includeOnlyKnownExtensions);
    assert(std::find(losslessPolicy.excludedExtensions.begin(),
                     losslessPolicy.excludedExtensions.end(), ".wv") ==
           losslessPolicy.excludedExtensions.end());
    assert(isVisible(lossless, ".wav"));
    assert(isVisible(lossless, ".flac"));
    assert(isVisible(lossless, ".aif"));
    assert(isVisible(lossless, ".WV", true));
    assert(isVisible(lossless, "wv", true));
    assert(!isVisible(lossless, ".WV", false));
    assert(!isVisible(lossless, ".wvc"));
    assert(!isVisible(lossless, ".mp3"));
    const FileTypeVisibility all;
    assert(isVisible(all, ".wv", true));
    assert(isVisible(all, ".WV", false));
    // Clip packages are their own checkable type: unchecking it hides them
    // without touching the "other" bucket.
    FileTypeVisibility noClipPackages;
    noClipPackages.showClipPackage = false;
    const auto noClipPolicy = BuildPolicy(noClipPackages);
    assert(!noClipPolicy.allVisible);
    assert(std::find(noClipPolicy.excludedExtensions.begin(),
                     noClipPolicy.excludedExtensions.end(), ".clippackage") !=
           noClipPolicy.excludedExtensions.end());
    assert(!isVisible(noClipPackages, ".clippackage"));
    assert(!isVisible(noClipPackages, ".CLIPPACKAGE"));
    assert(isVisible(noClipPackages, ".wav"));
    assert(isVisible(noClipPackages, ".unknown"));
    const FileTypeVisibility withClipPackages;
    assert(isVisible(withClipPackages, ".clippackage"));
    FileTypeVisibility othersOff;
    othersOff.showOther = false;
    assert(isVisible(othersOff, ".clippackage"));

    FileTypeVisibility wavOnly = lossless;
    wavOnly.showFlac = wavOnly.showAiff = wavOnly.showLosslessWavPack = false;
    assert(isVisible(wavOnly, ".WAVE"));
    assert(!isVisible(wavOnly, ".WV", true));
    return 0;
}
