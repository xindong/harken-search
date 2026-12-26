#import <Cocoa/Cocoa.h>

#include "macos_consent.h"
#include "Localization.h"

using aris::legal::ConsentDocument;
using aris::legal::ConsentResult;

// Each document owns its own scroll position and modal response. Never carry
// the enabled state from the agreement into the privacy policy.
@interface HarkenConsentWindow : NSWindow <NSWindowDelegate> {
    NSScrollView* _scroll;
    NSButton* _agree;
}
- (instancetype)initWithDocument:(ConsentDocument)document text:(NSString*)text;
@end

@implementation HarkenConsentWindow

- (instancetype)initWithDocument:(ConsentDocument)document text:(NSString*)text {
    const NSSize screen = NSScreen.mainScreen.visibleFrame.size;
    const CGFloat width = MIN(730, screen.width - 40);
    const CGFloat height = MIN(570, screen.height - 64);
    self = [super initWithContentRect:NSMakeRect(0, 0, width, height)
                           styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                             backing:NSBackingStoreBuffered defer:NO];
    if (!self) return nil;
    self.releasedWhenClosed = NO;
    self.delegate = self;
    self.title = [NSString stringWithUTF8String:L(Consent_Title)];
    const BOOL first = document == ConsentDocument::Eula;
    NSTextField* title = [NSTextField labelWithString:
        [NSString stringWithUTF8String:first ? L(Consent_ReadEula) : L(Consent_ReadPrivacy)]];
    title.font = [NSFont boldSystemFontOfSize:21];
    title.frame = NSMakeRect(22, height - 49, width - 130, 30);
    [self.contentView addSubview:title];

    NSTextField* step = [NSTextField labelWithString:first ? @"1 / 2" : @"2 / 2"];
    step.font = [NSFont monospacedDigitSystemFontOfSize:14 weight:NSFontWeightMedium];
    step.textColor = NSColor.secondaryLabelColor;
    step.alignment = NSTextAlignmentRight;
    step.frame = NSMakeRect(width - 96, height - 44, 72, 22);
    [self.contentView addSubview:step];

    _scroll = [[[NSScrollView alloc] initWithFrame:NSMakeRect(24, 72, width - 48, height - 134)] autorelease];
    _scroll.borderType = NSBezelBorder;
    _scroll.hasVerticalScroller = YES;
    _scroll.hasHorizontalScroller = NO;
    _scroll.scrollerStyle = NSScrollerStyleLegacy;
    [self.contentView addSubview:_scroll];
    [_scroll tile];

    const NSSize viewport = _scroll.contentSize;
    NSTextView* body = [[[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, viewport.width, viewport.height)] autorelease];
    body.editable = NO;
    body.richText = NO;
    body.drawsBackground = YES;
    body.verticallyResizable = YES;
    body.horizontallyResizable = NO;
    body.autoresizingMask = NSViewWidthSizable;
    body.textContainerInset = NSMakeSize(12, 14);
    body.textContainer.widthTracksTextView = YES;
    body.textContainer.containerSize = NSMakeSize(viewport.width - 24, CGFLOAT_MAX);
    body.layoutManager.allowsNonContiguousLayout = NO;
    NSMutableParagraphStyle* paragraph = [[[NSMutableParagraphStyle alloc] init] autorelease];
    paragraph.lineSpacing = 4;
    paragraph.paragraphSpacing = 5;
    NSDictionary* style = @{ NSFontAttributeName: [NSFont systemFontOfSize:14],
                             NSForegroundColorAttributeName: NSColor.textColor,
                             NSParagraphStyleAttributeName: paragraph };
    [body.textStorage setAttributedString:[[[NSAttributedString alloc] initWithString:text
                                                                          attributes:style] autorelease]];
    _scroll.documentView = body;
    [body.layoutManager ensureLayoutForTextContainer:body.textContainer];
    [body sizeToFit];
    [body scrollPoint:NSZeroPoint];
    self.initialFirstResponder = body;

    _agree = [NSButton buttonWithTitle:[NSString stringWithUTF8String:L(Consent_Accept)]
                                target:self action:@selector(agree:)];
    _agree.enabled = NO;
    _agree.keyEquivalent = @"\r";
    [_agree sizeToFit];
    [_agree setFrameOrigin:NSMakePoint(width - 18 - NSWidth(_agree.frame), 20)];
    [self.contentView addSubview:_agree];
    NSButton* decline = [NSButton buttonWithTitle:[NSString stringWithUTF8String:L(Consent_Decline)]
                                           target:self action:@selector(decline:)];
    decline.keyEquivalent = @"\033";
    [decline sizeToFit];
    [decline setFrameOrigin:NSMakePoint(NSMinX(_agree.frame) - NSWidth(decline.frame) - 4, 20)];
    [self.contentView addSubview:decline];

    NSTextField* hint = [NSTextField wrappingLabelWithString:[NSString stringWithUTF8String:L(Consent_ScrollHint)]];
    hint.textColor = NSColor.secondaryLabelColor;
    hint.frame = NSMakeRect(22, 6, NSMinX(decline.frame) - 32, 36);
    [self.contentView addSubview:hint];
    _scroll.contentView.postsBoundsChangedNotifications = YES;
    [NSNotificationCenter.defaultCenter addObserver:self selector:@selector(updateAgreement:)
        name:NSViewBoundsDidChangeNotification object:_scroll.contentView];
    [self center];
    return self;
}

- (BOOL)atEnd {
    NSTextView* body = (NSTextView*)_scroll.documentView;
    const NSRect visible = _scroll.documentVisibleRect;
    return body.string.length > 0 && NSHeight(visible) > 0 &&
           NSMaxY(visible) >= NSMaxY(body.bounds);
}

- (void)updateAgreement:(NSNotification*)notification {
    _agree.enabled = [self atEnd];
}

- (void)agree:(id)sender {
    if (_agree.enabled && [self atEnd]) [NSApp stopModalWithCode:NSModalResponseOK];
}

- (void)decline:(id)sender {
    [NSApp stopModalWithCode:NSModalResponseCancel];
}

- (BOOL)windowShouldClose:(NSWindow*)sender {
    [self decline:sender];
    return NO;
}

- (void)dealloc {
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [super dealloc];
}
@end

namespace Platform::MacOS {
ConsentResult ReadConsentDocument(ConsentDocument document, const std::string& text,
                                  aris::legal::ConsentUiPresentedCallback onPresented) {
    @autoreleasepool {
        NSString* body = [[[NSString alloc] initWithBytes:text.data() length:text.size()
                                                  encoding:NSUTF8StringEncoding] autorelease];
        if (!body.length || text.find('\0') != std::string::npos) return ConsentResult::TechnicalFailure;
        HarkenConsentWindow* window = [[HarkenConsentWindow alloc] initWithDocument:document text:body];
        if (!window) return ConsentResult::TechnicalFailure;
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyAndOrderFront:nil];
        [window updateAgreement:nil];
        if (onPresented) onPresented();
        const NSModalResponse result = [NSApp runModalForWindow:window];
        [window orderOut:nil];
        window.delegate = nil;
        [window release];
        return result == NSModalResponseOK ? ConsentResult::Accepted : ConsentResult::Rejected;
    }
}
}  // namespace Platform::MacOS
