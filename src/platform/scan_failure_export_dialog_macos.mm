#include "platform/scan_failure_export_dialog.h"

#import <AppKit/AppKit.h>

#include "Localization.h"

namespace Platform::ScanFailureDialogs {

std::string RunSavePanel(void*, const std::string& suggestedNameUtf8, NSString* allowedType) {
    @autoreleasepool {
        NSSavePanel* panel = [NSSavePanel savePanel];
        [panel setTitle:[NSString stringWithUTF8String:L(Dlg_TitleExportScanFailures)]];
        [panel setAllowedFileTypes:@[allowedType]];
        NSString* suggestedName = [NSString stringWithUTF8String:suggestedNameUtf8.c_str()];
        if (suggestedName.length > 0) {
            [panel setNameFieldStringValue:suggestedName];
        }
        if ([panel runModal] != NSModalResponseOK) return {};
        const char* path = [[[panel URL] path] UTF8String];
        return path ? std::string(path) : std::string();
    }
}


std::string SaveScanFailureCsvFileDialogUtf8(void* ownerWindow, const std::string& suggestedNameUtf8) {
    return RunSavePanel(ownerWindow, suggestedNameUtf8, @"csv");
}

std::string SaveScanFailureDiagnosticsFileDialogUtf8(void* ownerWindow, const std::string& suggestedNameUtf8) {
    return RunSavePanel(ownerWindow, suggestedNameUtf8, @"json");
}

}
