#import <AppKit/AppKit.h>
#include "executable_file_dialog.h"
#include "text_encoding.h"

namespace Platform::ExecutableDialogs {
std::string OpenExecutableFileDialogUtf8(void*, const std::wstring& title, const std::wstring& initial) {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        panel.canChooseFiles = YES;
        panel.canChooseDirectories = NO;
        panel.allowsMultipleSelection = NO;
        panel.treatsFilePackagesAsDirectories = NO;
        panel.allowedFileTypes = @[@"app"];
        panel.title = [NSString stringWithUTF8String:TextEncoding::WideToUtf8Permissive(title).c_str()];
        NSString* path = [NSString stringWithUTF8String:TextEncoding::WideToUtf8Permissive(initial).c_str()];
        panel.directoryURL = [NSURL fileURLWithPath:path.length ? path.stringByDeletingLastPathComponent : @"/Applications"];
        if ([panel runModal] != NSModalResponseOK) return {};
        NSBundle* app = [NSBundle bundleWithURL:panel.URL];
        if (!app.executablePath || ![NSFileManager.defaultManager isExecutableFileAtPath:app.executablePath]) return {};
        return panel.URL.path.UTF8String;
    }
}
}
