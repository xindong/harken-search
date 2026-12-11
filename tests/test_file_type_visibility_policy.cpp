#include "src/FileTypeVisibilityPolicy.h"

#include <algorithm>
#include <cassert>

int main() {
    using namespace aura::file_types;

    // Default state: ordinary types stay visible.
    {
        const FileTypeVisibility all;
        const auto policy = BuildPolicy(all);
        assert(!policy.allVisible);
        assert(policy.excludedExtensions == std::vector<std::string>{".clippackage"});
        assert(!policy.losslessWavPackOnly);
        assert(isVisible(all, ".wv", true));
        assert(isVisible(all, ".wv", false));
    }

    // Hiding WAV/WV and Other keeps the known-extension whitelist semantics.
    {
        FileTypeVisibility visibility;
        visibility.showWav = false;
        visibility.showOther = false;
        visibility.showWv = false;
        const auto policy = BuildPolicy(visibility);
        assert(!policy.allVisible);
        assert(policy.includeOnlyKnownExtensions);
        assert((policy.excludedExtensions ==
                std::vector<std::string>{".wav", ".wave", ".wv", ".clippackage"}));
        assert(!policy.losslessWavPackOnly);
        assert(!isVisible(visibility, ".wav"));
        assert(!isVisible(visibility, "WAVE"));
        assert(isVisible(visibility, ".mp3"));
        assert(!isVisible(visibility, ".unknown"));
        assert(!isVisible(visibility, ".wv", true));
    }

    // Unchecking only WV hides .wv; Other still shows unknown extensions.
    {
        FileTypeVisibility visibility;
        visibility.showWv = false;
        const auto policy = BuildPolicy(visibility);
        assert(!policy.allVisible);
        assert(std::find(policy.excludedExtensions.begin(),
                         policy.excludedExtensions.end(), ".wv") !=
               policy.excludedExtensions.end());
        assert(!isVisible(visibility, ".wv", true));
        assert(!isVisible(visibility, ".wv", false));
        assert(isVisible(visibility, ".bin"));
    }

    // Unchecking Other no longer hides WV: the WV checkbox owns that decision.
    {
        FileTypeVisibility visibility;
        visibility.showOther = false;
        const auto policy = BuildPolicy(visibility);
        assert(policy.includeOnlyKnownExtensions);
        assert(!policy.losslessWavPackOnly);
        assert(std::find(policy.excludedExtensions.begin(),
                         policy.excludedExtensions.end(), ".wv") ==
               policy.excludedExtensions.end());
        assert(isVisible(visibility, ".wv", false));
        assert(!isVisible(visibility, ".unknown"));
    }

    // Lossless Only keeps WV, restricted to lossless WavPack.
    {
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
    }

    // WAV Only preset excludes WV.
    {
        FileTypeVisibility wavOnly;
        wavOnly.showMp3 = wavOnly.showFlac = wavOnly.showOgg = false;
        wavOnly.showAiff = wavOnly.showM4a = wavOnly.showWma = false;
        wavOnly.showOther = false;
        wavOnly.showWv = false;
        assert(isVisible(wavOnly, ".WAVE"));
        assert(!isVisible(wavOnly, ".WV", true));
    }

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
    assert(!isVisible(withClipPackages, ".clippackage"));
    assert(!isVisible(withClipPackages, ".CLIPPACKAGE"));
    assert(!BuildPolicy(withClipPackages).allVisible);
    assert(isVisible(withClipPackages, ".wav"));
    assert(isVisible(withClipPackages, ".WV"));
    FileTypeVisibility othersOff;
    othersOff.showOther = false;
    assert(!isVisible(othersOff, ".clippackage"));

    FileTypeVisibility wavOnly = lossless;
    wavOnly.showFlac = wavOnly.showAiff = wavOnly.showLosslessWavPack = false;
    wavOnly.showWv = false;  // the WAV-only preset also turns WV off
    assert(isVisible(wavOnly, ".WAVE"));
    assert(!isVisible(wavOnly, ".WV", true));
    return 0;
}
