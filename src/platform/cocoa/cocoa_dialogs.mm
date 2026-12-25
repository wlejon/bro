// Native dialogs on macOS: NSAlert, NSOpenPanel and NSSavePanel, as sheets on
// the window that asked. A process told to stop, and `bro-ctl pick --cancel`,
// close the one that is up: a cancel.
#include "platform/cocoa/cocoa_window.h"
#include "platform/dialogs.h"
#include "util/interrupt.h"
#include "util/log.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

// The choice among several filters, under a file panel's list.
@interface BroFilterChoice : NSObject
@property(nonatomic, weak) NSSavePanel* panel;
@property(nonatomic) NSArray<NSArray<UTType*>*>* types;  // an empty one: every file
@end

@implementation BroFilterChoice
- (void)choose:(NSPopUpButton*)sender {
    self.panel.allowedContentTypes = self.types[static_cast<NSUInteger>(sender.indexOfSelectedItem)];
}
@end

namespace bro::platform::cocoa {

namespace {

// The window a dialog goes on; nil for one nobody sees, which would hold the
// dialog where nobody could answer it.
NSWindow* sheetParent(Window* parent) {
    NSWindow* w = parent ? (__bridge NSWindow*)parent->nativeHandle().cocoaWindow : nil;
    return w.visible && !w.miniaturized && !w.attachedSheet ? w : nil;
}

bool cancelled() { return util::interrupted() || Dialogs::blockingCancelRequested(); }

NSArray<UTType*>* typesOf(const std::string& pattern) {
    NSMutableArray<UTType*>* types = [NSMutableArray array];
    if (pattern == "*") return types;
    for (NSString* extension in [nsString(pattern) componentsSeparatedByString:@";"])
        if (UTType* type = [UTType typeWithFilenameExtension:extension.pathExtension.length ? extension.pathExtension : extension])
            [types addObject:type];
    return types;
}

BroFilterChoice* setFilters(NSSavePanel* panel, const std::vector<DialogBackend::FileFilter>& filters) {
    if (filters.empty()) return nil;
    BroFilterChoice* choice = [[BroFilterChoice alloc] init];
    choice.panel = panel;
    NSMutableArray* types = [NSMutableArray array];
    for (const auto& f : filters) [types addObject:typesOf(f.pattern)];
    choice.types = types;
    panel.allowedContentTypes = types.firstObject;
    if (filters.size() < 2) return choice;

    NSPopUpButton* names = [[NSPopUpButton alloc] initWithFrame:NSZeroRect pullsDown:NO];
    // Not addItemWithTitle:, which drops an earlier item of the same name.
    for (const auto& f : filters)
        [names.menu addItem:[[NSMenuItem alloc] initWithTitle:nsString(f.name) action:nil keyEquivalent:@""]];
    names.target = choice;
    names.action = @selector(choose:);
    [names sizeToFit];
    NSView* bar = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, names.frame.size.width + 40, names.frame.size.height + 16)];
    [names setFrameOrigin:NSMakePoint(20, 8)];
    [bar addSubview:names];
    panel.accessoryView = bar;
    if ([panel isKindOfClass:NSOpenPanel.class]) static_cast<NSOpenPanel*>(panel).accessoryViewDisclosed = YES;
    return choice;
}

void setLocation(NSSavePanel* panel, const std::string& location, bool save) {
    if (location.empty()) return;
    NSString* path = nsString(location).stringByExpandingTildeInPath;
    BOOL folder = NO;
    [NSFileManager.defaultManager fileExistsAtPath:path isDirectory:&folder];
    if (save && !folder) {
        panel.nameFieldStringValue = path.lastPathComponent;
        path = path.stringByDeletingLastPathComponent;
        if (!path.length) return;  // a name alone: wherever the panel was last
    }
    panel.directoryURL = [NSURL fileURLWithPath:path isDirectory:YES];
}

NSSavePanel* makePanel(const DialogBackend::FileDialogRequest& request) {
    using Kind = DialogBackend::FileDialogKind;
    if (request.kind == Kind::SaveFile) {
        NSSavePanel* save = [NSSavePanel savePanel];
        save.canCreateDirectories = YES;
        save.extensionHidden = NO;
        // A name typed with another extension than the filter's is the user's.
        save.allowsOtherFileTypes = YES;
        return save;
    }
    NSOpenPanel* open = [NSOpenPanel openPanel];
    const bool folder = request.kind == Kind::OpenFolder;
    open.canChooseFiles = !folder;
    open.canChooseDirectories = folder;
    open.canCreateDirectories = folder;
    open.allowsMultipleSelection = request.allowMultiple;
    return open;
}

struct Answer {
    bool done = false;
    std::vector<std::string> picked;
};

class PendingPanel final : public DialogBackend::PendingFileDialog {
public:
    PendingPanel(Window* parent, const DialogBackend::FileDialogRequest& request) : m_answer(std::make_shared<Answer>()) {
        setupApplication();
        @autoreleasepool {
            NSSavePanel* panel = makePanel(request);
            m_panel = panel;
            m_choice = setFilters(panel, request.filters);
            setLocation(panel, request.defaultLocation, request.kind == DialogBackend::FileDialogKind::SaveFile);
            const std::shared_ptr<Answer> answer = m_answer;
            auto answered = ^(NSModalResponse response) {
                if (response == NSModalResponseOK) {
                    if ([panel isKindOfClass:NSOpenPanel.class]) {
                        for (NSURL* url in static_cast<NSOpenPanel*>(panel).URLs) answer->picked.push_back(utf8(url.path));
                    } else if (panel.URL) {
                        answer->picked.push_back(utf8(panel.URL.path));
                    }
                }
                answer->done = true;
                wakeWait();
            };
            if (NSWindow* on = sheetParent(parent)) {
                [panel beginSheetModalForWindow:on completionHandler:answered];
            } else {
                [NSApp activateIgnoringOtherApps:YES];
                [panel beginWithCompletionHandler:answered];
            }
        }
    }
    ~PendingPanel() override { cancel(); }

    void cancel() {
        if (!m_answer->done) [m_panel cancel:nil];
    }
    bool done() const { return m_answer->done; }
    bool poll(bool& ok, std::vector<std::string>& picked, std::string&) override {
        if (!m_answer->done) return false;
        ok = true;
        picked = m_answer->picked;
        return true;
    }

private:
    // The panel's completion handler holds it too, and may run after this.
    const std::shared_ptr<Answer> m_answer;
    NSSavePanel* m_panel = nil;
    BroFilterChoice* m_choice = nil;
};

class CocoaDialogs final : public DialogBackend {
public:
    std::optional<bool> messageBox(Window* parent, const std::string& message, const Buttons& buttons) override {
        setupApplication();
        @autoreleasepool {
            NSAlert* alert = [[NSAlert alloc] init];
            alert.messageText = parent ? nsString(parent->getTitle()) : @"";
            alert.informativeText = nsString(message);
            [alert addButtonWithTitle:nsString(buttons.yes)];
            // (Escape is AppKit's own only for a button called Cancel.)
            if (!buttons.no.empty()) [alert addButtonWithTitle:nsString(buttons.no)].keyEquivalent = @"\033";
            // The alert's own loop looks at nothing else, so this does.
            NSTimer* watch = [NSTimer timerWithTimeInterval:0.05
                                                    repeats:YES
                                                      block:^(NSTimer*) {
                                                          if (cancelled()) [NSApp abortModal];
                                                      }];
            [NSRunLoop.currentRunLoop addTimer:watch forMode:NSModalPanelRunLoopMode];
            NSModalResponse answer;
            if (NSWindow* on = sheetParent(parent)) {
                [alert beginSheetModalForWindow:on
                              completionHandler:^(NSModalResponse response) { [NSApp stopModalWithCode:response]; }];
                answer = [NSApp runModalForWindow:alert.window];
                if (on.attachedSheet) [on endSheet:alert.window];
            } else {
                [NSApp activateIgnoringOtherApps:YES];
                answer = [alert runModal];
            }
            [alert.window orderOut:nil];
            [watch invalidate];
            return answer == NSAlertFirstButtonReturn;
        }
    }

    std::unique_ptr<PendingFileDialog> openFileDialog(Window* parent, const FileDialogRequest& request) override {
        return std::make_unique<PendingPanel>(parent, request);
    }

    bool fileDialog(Window* parent, const FileDialogRequest& request, std::vector<std::string>& picked,
                    std::string& refusal) override {
        // The script that asked is on the stack, so nothing of the page runs
        // meanwhile; the window is kept answering, its input queued.
        PendingPanel pending(parent, request);
        while (!pending.done()) {
            if (cancelled()) {
                LOG_INFO("dialog: closed as a cancel (%s)", util::interrupted() ? "the process is stopping"
                                                                                : "asked by the control socket");
                pending.cancel();
                picked.clear();
                return true;
            }
            waitForMessage(50.0);
            pumpMessages();
        }
        bool ok = false;
        pending.poll(ok, picked, refusal);
        return ok;
    }
};

}  // namespace

DialogBackend& dialogs() {
    static CocoaDialogs d;
    return d;
}

}  // namespace bro::platform::cocoa
