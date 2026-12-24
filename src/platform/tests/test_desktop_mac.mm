// The desktop's own places, for real. The menu bar's tray icon is put there
// for a moment, clicked, its menu opened and chosen from, and taken away.
// Global hotkeys are registered with the system, and one is made to fire.
#include "platform/cocoa/cocoa_backend.h"
#include "platform/desktop_hotkeys.h"
#include "platform/desktop_progress.h"
#include "platform/desktop_tray.h"
#include "platform/event_loop.h"
#include "platform/window_system.h"

#import <Carbon/Carbon.h>

#include <cstdio>
#include <string>
#include <vector>

using namespace bro::platform;
namespace bro::platform::desktop { void pumpHotkeyEvents(); }

namespace {

int g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

NSStatusBarButton* findButton(NSView* view) {
    if ([view isKindOfClass:NSStatusBarButton.class]) return (NSStatusBarButton*)view;
    for (NSView* v in view.subviews)
        if (NSStatusBarButton* b = findButton(v)) return b;
    return nil;
}
NSStatusBarButton* button() {
    for (NSWindow* w in NSApp.windows)
        if (NSStatusBarButton* b = findButton(w.contentView)) return b;
    return nil;
}

/// The system telling the application that hotkey `id` was pressed.
void fire(uint32_t id) {
    EventRef event = nullptr;
    CreateEvent(nullptr, kEventClassKeyboard, kEventHotKeyPressed, GetCurrentEventTime(), kEventAttributeNone, &event);
    const EventHotKeyID key{'bro ', id};
    SetEventParameter(event, kEventParamDirectObject, typeEventHotKeyID, sizeof key, &key);
    SendEventToEventTarget(event, GetApplicationEventTarget());
    ReleaseEvent(event);
    desktop::pumpHotkeyEvents();
}

void testHotkeys() {
    std::vector<uint32_t> fired;
    const auto on = [&](uint32_t id) { fired.push_back(id); };
    // Chords nobody presses.
    const uint32_t f19 = desktop::registerGlobalHotkey(nullptr, "Ctrl+Alt+Shift+F19", on);
    const uint32_t k = desktop::registerGlobalHotkey(nullptr, "Ctrl+Alt+Shift+Cmd+K", on);
    CHECK(f19 > 0 && k > 0 && f19 != k);
    CHECK(desktop::registerGlobalHotkey(nullptr, "Ctrl+Alt+Shift+F19", on) == 0);
    CHECK(desktop::registerGlobalHotkey(nullptr, "Cmd", on) == 0);
    CHECK(desktop::registerGlobalHotkey(nullptr, "MediaPlayPause", on) == 0);
    CHECK(desktop::registerGlobalHotkey(nullptr, "Ctrl+Nonsense", on) == 0);
    fire(k);
    fire(f19);
    CHECK((fired == std::vector<uint32_t>{k, f19}));
    CHECK(desktop::unregisterGlobalHotkey(f19));
    fire(f19);
    CHECK(fired.size() == 2);
    // Free again.
    CHECK(desktop::registerGlobalHotkey(nullptr, "Ctrl+Alt+Shift+F19", on) > 0);
    desktop::unregisterAllGlobalHotkeys();
}

void testProgress(const char* picture) {
    using desktop::ProgressState;
    const NSSize size = NSApp.dockTile.size;
    NSImage* all = [[NSImage alloc] initWithSize:NSMakeSize(size.width * 5, size.height)];
    const struct { ProgressState state; int value; } shown[] = {
        {ProgressState::Normal, 0}, {ProgressState::Normal, 60}, {ProgressState::Error, 60},
        {ProgressState::Paused, 60}, {ProgressState::Indeterminate, 0}};
    int at = 0;
    for (const auto& s : shown) {
        CHECK(desktop::setTaskbarProgress(nullptr, s.state, s.value));
        NSView* view = NSApp.dockTile.contentView;
        CHECK(view != nil);
        NSBitmapImageRep* rep = [view bitmapImageRepForCachingDisplayInRect:view.bounds];
        [view cacheDisplayInRect:view.bounds toBitmapImageRep:rep];
        [all lockFocus];
        [rep drawAtPoint:NSMakePoint(size.width * at++, 0)];
        [all unlockFocus];
    }
    if (picture)
        [[[NSBitmapImageRep imageRepWithData:all.TIFFRepresentation] representationUsingType:NSBitmapImageFileTypePNG
                                                                                  properties:@{}]
            writeToFile:@(picture) atomically:YES];
    CHECK(desktop::setTaskbarProgress(nullptr, ProgressState::None, 0));
    CHECK(NSApp.dockTile.contentView == nil);
}

/// Runs the loop until it is so, a second at most.
template <class F>
bool until(EventLoop& loop, F so) {
    for (int i = 0; i < 100 && !so(); ++i) {
        loop.waitEvents(10);
        loop.pollEvents();
    }
    return so();
}

/// A press on the icon, by the loop, as one from the user comes.
void press(EventLoop& loop, NSEventType type) {
    NSWindow* w = button().window;
    const NSPoint at = NSMakePoint(NSMidX(button().bounds), NSMidY(button().bounds));
    for (NSEventType t : {type, type == NSEventTypeLeftMouseDown ? NSEventTypeLeftMouseUp : NSEventTypeRightMouseUp})
        [NSApp postEvent:[NSEvent mouseEventWithType:t location:at modifierFlags:0
                                           timestamp:NSProcessInfo.processInfo.systemUptime
                                        windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]
                 atStart:NO];
    loop.pollEvents();
}

}  // namespace

int main(int argc, char** argv) {
    @autoreleasepool {
        [[NSApplication sharedApplication] setActivationPolicy:NSApplicationActivationPolicyAccessory];
        selectWindowSystem(WindowSystemKind::Native);
        auto loop = windowSystem().createEventLoop();
        loop->pollEvents();
        std::vector<std::string> clicks;
        const auto onClick = [&](const std::string& id) { clicks.push_back(id); };

        desktop::TrayConfig c;
        c.tooltip = "bro test";
        c.clickable = true;
        desktop::TrayMenuItem record{.id = "record", .label = "Record", .checked = true};
        desktop::TrayMenuItem line{.separator = true};
        desktop::TrayMenuItem off{.id = "off", .label = "Not now", .enabled = false};
        desktop::TrayMenuItem more{.id = "more", .label = "More", .items = {{.id = "deep", .label = "Deeper"}}};
        c.menu = {record, line, off, more};
        CHECK(desktop::isTrayAvailable());
        CHECK(desktop::setTray(c, onClick));
        CHECK(until(*loop, [] { return button() != nil && button().window.visible; }));
        CHECK(button().image != nil && button().image.size.height == 18);
        CHECK([button().toolTip isEqualToString:@"bro test"]);

        // (The menu bar takes a moment to take the icon in; until then a press goes nowhere.)
        for (int i = 0; i < 20 && clicks.empty(); ++i) {
            press(*loop, NSEventTypeLeftMouseDown);
            const double soon = NSProcessInfo.processInfo.systemUptime + 0.1;
            until(*loop, [&] { desktop::pumpTrayEvents(); return !clicks.empty() || NSProcessInfo.processInfo.systemUptime > soon; });
        }
        CHECK(clicks == std::vector<std::string>{""});

        // The menu, opened by the right button; frames go on while it is.
        static NSMenu* seen = nil;
        id watch = [NSNotificationCenter.defaultCenter addObserverForName:NSMenuDidBeginTrackingNotification object:nil queue:nil
                                                               usingBlock:^(NSNotification* n) { seen = n.object; }];
        const auto openAndChoose = [&](NSEventType type, int (*choose)(NSMenu*)) {
            int frames = 0;
            seen = nil;
            clicks.clear();
            loop->setModalWindowEventHook([&] {
                if (seen && ++frames == 5) {
                    const int at = choose(seen);
                    if (at >= 0) [seen performActionForItemAtIndex:at];
                    [seen cancelTrackingWithoutAnimation];
                }
            });
            press(*loop, type);
            // (Posted events may come a pump later.)
            until(*loop, [&] { return frames >= 5; });
            loop->setModalWindowEventHook(nullptr);
            desktop::pumpTrayEvents();
            return frames;
        };
        CHECK(openAndChoose(NSEventTypeRightMouseDown, [](NSMenu* m) {
                  CHECK(m.numberOfItems == 4);
                  CHECK([m itemAtIndex:0].state == NSControlStateValueOn);
                  CHECK([m itemAtIndex:1].separatorItem);
                  CHECK(![m itemAtIndex:2].enabled);
                  CHECK([[m itemAtIndex:3].submenu.itemArray.firstObject.title isEqualToString:@"Deeper"]);
                  return 0;
              }) >= 5);
        CHECK(clicks == std::vector<std::string>{"record"});

        // With no handler for a click, any click opens the menu.
        c.clickable = false;
        c.menu = {desktop::TrayMenuItem{.id = "quit", .label = "Quit"}};
        CHECK(desktop::setTray(c, onClick));
        CHECK(openAndChoose(NSEventTypeLeftMouseDown, [](NSMenu* m) { CHECK(m.numberOfItems == 1); return 0; }) >= 5);
        CHECK(clicks == std::vector<std::string>{"quit"});

        // Removed by the page while its menu is open.
        openAndChoose(NSEventTypeLeftMouseDown, [](NSMenu*) { CHECK(desktop::removeTray()); return -1; });
        CHECK(clicks.empty());
        CHECK(!desktop::hasTray());
        CHECK(until(*loop, [] { return !button() || !button().window.visible; }));
        [NSNotificationCenter.defaultCenter removeObserver:watch];

        testHotkeys();
        testProgress(argc > 1 ? argv[1] : nullptr);
    }
    std::printf(g_failures ? "%d failure(s)\n" : "mac desktop: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
