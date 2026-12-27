#import <Cocoa/Cocoa.h>

#include "platform/macos_consent.h"
#include "platform/filesystem.h"

#include <cstdio>
#include <filesystem>
#include <unistd.h>

using namespace aris::legal;

namespace {
int pages = 0;
int declinePage = 0;
int presented = 0;

void Check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

void ExerciseReader(NSWindow* window) {
    ++pages;
    Check(pages <= 2, "unexpected extra document");
    NSScrollView* scroll = nil;
    NSButton* agree = nil;
    NSButton* decline = nil;
    for (NSView* view in window.contentView.subviews) {
        if ([view isKindOfClass:[NSScrollView class]]) scroll = (NSScrollView*)view;
        if (![view isKindOfClass:[NSButton class]]) continue;
        NSButton* button = (NSButton*)view;
        if ([button.keyEquivalent isEqualToString:@"\r"]) agree = button;
        if ([button.keyEquivalent isEqualToString:@"\033"]) decline = button;
    }
    Check(scroll && agree && decline && !agree.enabled && decline.enabled, "initial state");
    NSTextView* body = (NSTextView*)scroll.documentView;
    Check([body.string hasPrefix:pages == 1 ? @"Agreement" : @"Privacy"], "document order");
    Check(!body.editable && NSMinY(scroll.documentVisibleRect) == 0, "read-only, starts at top");

    const CGFloat bottom = NSHeight(body.bounds) - NSHeight(scroll.documentVisibleRect);
    Check(bottom > 1, "fixture must overflow");
    [body scrollPoint:NSMakePoint(0, bottom - 1)];
    Check(!agree.enabled, "one point short of end");
    [body scrollPoint:NSMakePoint(0, bottom)];
    Check(agree.enabled, "exact end");
    [body scrollPoint:NSZeroPoint];
    Check(!agree.enabled, "return to top must disable agreement");
    if (declinePage == pages) {
        [decline performClick:nil];
    } else {
        [body scrollPoint:NSMakePoint(0, bottom)];
        [agree performClick:nil];
    }
}
}  // namespace

int main() {
    @autoreleasepool {
        [NSApplication sharedApplication];
        [NSApp finishLaunching];
        const auto dir = std::filesystem::temp_directory_path() /
            ("harken-consent-" + std::to_string(getpid()));
        Check(std::filesystem::create_directory(dir), "isolated directory");
        const auto settings = (dir / "settings.ini").string();
        const auto receipt = settings + ".legal-consent";
        std::string lines;
        for (int i = 0; i < 100; ++i) lines += "\nA line of text to read.";
        Check(Platform::FileSystem::WriteFileText((dir / "EULA.md").string(), "Agreement" + lines) &&
              Platform::FileSystem::WriteFileText((dir / "PRIVACY_POLICY.md").string(), "Privacy" + lines),
              "fixtures");
        NSTimer* driver = [NSTimer timerWithTimeInterval:0.08 repeats:YES block:^(NSTimer*) {
            if (NSApp.modalWindow) ExerciseReader(NSApp.modalWindow);
        }];
        [NSRunLoop.currentRunLoop addTimer:driver forMode:NSModalPanelRunLoopMode];
        auto run = [&](int decline) {
            pages = presented = 0;
            declinePage = decline;
            return EnsureRequiredConsent(nullptr, settings, "test", dir.string(),
                                         [] { ++presented; }, Platform::MacOS::ReadConsentDocument);
        };
        for (int page : {1, 2}) {
            Check(run(page) == ConsentResult::Rejected && pages == page && presented == 1,
                  "decline either document");
            Check(!std::filesystem::exists(receipt), "no partial acceptance");
        }
        Check(run(0) == ConsentResult::Accepted && pages == 2 && presented == 1, "both accepted");
        Check(run(0) == ConsentResult::Accepted && !pages && !presented, "next launch skips reader");
        ConsentManager manager(settings);
        Check(manager.recordConsent("test", "old", "0", "1"), "previous version");
        Check(run(1) == ConsentResult::Rejected && pages == 1, "version change prompts again");
        std::filesystem::remove(dir / "PRIVACY_POLICY.md");
        Check(run(0) == ConsentResult::TechnicalFailure && !pages, "missing document fails closed");
        LegalDocuments translated;
        Check(Platform::FileSystem::WriteFileText((dir / "EULA.en.md").string(), "English terms") &&
              Platform::FileSystem::WriteFileText((dir / "PRIVACY_POLICY.en.md").string(), "English policy") &&
              LoadLegalDocuments(dir.string(), translated, LegalDocumentLanguage::English) &&
              translated.eulaText == "English terms" && translated.privacyText == "English policy",
              "English documents must be selected together");
        [driver invalidate];
        std::filesystem::remove_all(dir);
        std::puts("PASS: Cocoa exact end, scroll back, decline either, accept both, restart, update, missing file");
    }
    return 0;
}
