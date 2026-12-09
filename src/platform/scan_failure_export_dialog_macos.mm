#include "platform/scan_failure_export_dialog.h"

#import <AppKit/AppKit.h>

#include "Localization.h"

namespace Platform::ScanFailureDialogs {

std::string SaveScanFailureCsvFileDialogUtf8(void*, const std::string& suggestedNameUtf8) {
    @autoreleasepool {
        NSSavePanel* panel = [NSSavePanel savePanel];
        [panel setTitle:[NSString stringWithUTF8String:L(Dlg_TitleExportScanFailures)]];
        [panel setAllowedFileTypes:@[@"csv"]];
        NSString* suggestedName = [NSString stringWithUTF8String:suggestedNameUtf8.c_str()];
        if (suggestedName.length > 0) {
            [panel setNameFieldStringValue:suggestedName];
        }
        if ([panel runModal] != NSModalResponseOK) return {};
        const char* path = [[[panel URL] path] UTF8String];
        return path ? std::string(path) : std::string();
    }
}

}
