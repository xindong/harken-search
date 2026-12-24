#include "platform/thesaurus_json_dialog.h"

#include "Localization.h"

#define FolderInfo MacOSLegacyFolderInfo
#import <AppKit/AppKit.h>
#undef FolderInfo

namespace Platform::ThesaurusDialogs {

std::string OpenThesaurusJsonFileDialogUtf8(void*) {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        [panel setTitle:[NSString stringWithUTF8String:L(Set_ThesMerge)]];
        [panel setCanChooseFiles:YES];
        [panel setCanChooseDirectories:NO];
        [panel setAllowsMultipleSelection:NO];
        [panel setAllowedFileTypes:@[ @"json" ]];
        if ([panel runModal] != NSModalResponseOK) return {};
        NSURL* url = [panel URL];
        if (![url isFileURL]) return {};
        const char* path = [[url path] UTF8String];
        return path ? std::string(path) : std::string();
    }
}

} // namespace Platform::ThesaurusDialogs
