#include "platform/reaper_file_list_dialog.h"
#include "Localization.h"

#import <AppKit/AppKit.h>

namespace Platform::ReaperDialogs {

std::string OpenReaperFileListDialogUtf8(void*) {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.title = [NSString stringWithUTF8String:L(PL_ReaperImportTitle)];
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        panel.allowedFileTypes = @[@"ReaperFileList"];
        if ([panel runModal] != NSModalResponseOK || !panel.URL.isFileURL) return {};
        const char* path = panel.URL.path.UTF8String;
        return path ? std::string(path) : std::string();
    }
}

} // namespace Platform::ReaperDialogs
