#include "platform/region_wav_export_dialog.h"

#import <AppKit/AppKit.h>

#include "Localization.h"

namespace Platform::RegionDialogs {

std::string SaveRegionWavFileDialogUtf8(void*) {
    @autoreleasepool {
        NSSavePanel* panel = [NSSavePanel savePanel];
        [panel setTitle:[NSString stringWithUTF8String:L(Dlg_TitleExportRegion)]];
        [panel setNameFieldStringValue:@"region_export.wav"];
        [panel setAllowedFileTypes:@[@"wav"]];
        if ([panel runModal] != NSModalResponseOK) return {};

        const char* path = [[[panel URL] path] UTF8String];
        return path ? std::string(path) : std::string();
    }
}

} // namespace Platform::RegionDialogs
