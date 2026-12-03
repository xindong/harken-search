// Native macOS file panel for the "open library" flow.
//
// The shared UI calls Platform::DatabaseDialogs on Windows, where the dialog is
// the Win32 OPENFILENAME sheet. macOS gets the AppKit equivalent here instead of
// the cancel-only std stub, so the library picker is the same product action on
// both platforms. Nothing is drawn by this file: it shows the system panel and
// returns the chosen UTF-8 path, or an empty string on cancel.

#include "platform/database_file_dialog.h"

#ifndef _WIN32

#include "Localization.h"

#define FolderInfo MacOSLegacyFolderInfo
#import <AppKit/AppKit.h>
#undef FolderInfo

#include <string>

namespace Platform::DatabaseDialogs {
namespace {

std::string ShowDatabasePanel(void* ownerWindow, const std::wstring& initialDirectory) {
    @autoreleasepool {
        NSOpenPanel* panel = [NSOpenPanel openPanel];
        const char* panelTitle = GetLocalizedString(LStr::Dlg_TitleOpenDatabase);
        [panel setTitle:[NSString stringWithUTF8String:panelTitle ? panelTitle : ""]];
        [panel setCanChooseFiles:YES];
        [panel setCanChooseDirectories:NO];
        [panel setAllowsMultipleSelection:NO];
        [panel setAllowedFileTypes:@[ @"db" ]];
        if (!initialDirectory.empty()) {
            // std::wstring is UTF-32 here; convert through UTF-8 for NSURL.
            std::string initialUtf8;
            initialUtf8.reserve(initialDirectory.size());
            for (const wchar_t character : initialDirectory) {
                const unsigned int codePoint = static_cast<unsigned int>(character);
                if (codePoint < 0x80) {
                    initialUtf8.push_back(static_cast<char>(codePoint));
                } else if (codePoint < 0x800) {
                    initialUtf8.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
                    initialUtf8.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
                } else {
                    initialUtf8.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
                    initialUtf8.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
                    initialUtf8.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
                }
            }
            NSURL* directory = [NSURL fileURLWithPath:[NSString stringWithUTF8String:initialUtf8.c_str()]];
            if (directory) [panel setDirectoryURL:directory];
        }
        NSWindow* owner = ownerWindow ? (__bridge NSWindow*)ownerWindow : nil;
        (void)owner;
        const NSModalResponse response = [panel runModal];
        if (response != NSModalResponseOK) return {};
        NSURL* url = [panel URL];
        if (!url) return {};
        const char* path = [[url path] UTF8String];
        return path ? std::string(path) : std::string();
    }
}

}  // namespace

std::string OpenDatabaseFileDialogUtf8(void* ownerWindow) {
    return ShowDatabasePanel(ownerWindow, std::wstring());
}

std::string OpenDatabaseFileDialogWithInitialDirectoryUtf8(void* ownerWindow,
                                                           const std::wstring& initialDirectory) {
    return ShowDatabasePanel(ownerWindow, initialDirectory);
}

}  // namespace Platform::DatabaseDialogs

#endif  // !_WIN32
