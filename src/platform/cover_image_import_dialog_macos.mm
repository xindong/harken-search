#include "platform/cover_image_import_dialog.h"

#include "Localization.h"

#define FolderInfo MacOSLegacyFolderInfo
#import <AppKit/AppKit.h>
#undef FolderInfo

namespace Platform::CoverDialogs {

std::string OpenCoverImageImportFileDialogUtf8(void*) {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        [panel setTitle:[NSString stringWithUTF8String:L(Dlg_TitleChooseCover)]];
        [panel setCanChooseFiles:YES];
        [panel setCanChooseDirectories:NO];
        [panel setAllowsMultipleSelection:NO];
        [panel setAllowedFileTypes:@[ @"jpg", @"jpeg", @"png" ]];
        if ([panel runModal] != NSModalResponseOK) return {};
        NSURL* url = [panel URL];
        if (![url isFileURL]) return {};
        const char* path = [[url path] UTF8String];
        return path ? std::string(path) : std::string();
    }
}

}
