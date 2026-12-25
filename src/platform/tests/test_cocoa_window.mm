// The Cocoa window system on a window that is never shown: AppKit events put
// on the application's own queue, and what the event loop makes of them. No
// pointer moves, no other program is touched, nothing appears.
#include "platform/cocoa/cocoa_window.h"
#include "platform/event_loop.h"
#include "platform/window_system.h"

#import <Carbon/Carbon.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace bro::platform;

namespace {

int g_failures = 0;
#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++g_failures;                                                    \
        }                                                                    \
    } while (0)

double nowMs() {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Fixture {
    std::unique_ptr<Window> window;
    std::unique_ptr<EventLoop> loop;
    std::vector<std::string> log;

    Fixture() {
        WindowConfig config;
        config.title = "bro test";
        config.width = 400;
        config.height = 300;
        config.hidden = true;
        window = createWindow(config);
        loop = windowSystem().createEventLoop();
        auto say = [this](const char* format, auto... args) {
            char line[256];
            std::snprintf(line, sizeof line, format, args...);
            log.push_back(line);
        };
        loop->onMouseDown = [=, this](uint32_t, float x, float y, uint8_t b) {
            say("down %d %g,%g", b, x, y);
            if (onDown) onDown();
        };
        loop->onMouseUp = [=](uint32_t, float x, float y, uint8_t b) { say("up %d %g,%g", b, x, y); };
        loop->onMouseMove = [=](uint32_t, float x, float y, float dx, float dy) { say("move %g,%g by %g,%g", x, y, dx, dy); };
        loop->onWheel = [=](uint32_t, float, float, float dx, float dy) { say("wheel %g,%g", dx, dy); };
        loop->onKeyDown = [=](uint32_t, int32_t k, int32_t s, uint16_t m, bool r) { say("key %d %d %x%s", k, s, m, r ? " repeat" : ""); };
        loop->onKeyUp = [=](uint32_t, int32_t k, int32_t s, uint16_t m, bool) { say("keyup %d %d %x", k, s, m); };
        loop->onTextInput = [=](uint32_t, const std::string& t) { say("text %s", t.c_str()); };
        loop->onTextEditing = [=](uint32_t, const std::string& t, int32_t s, int32_t l) { say("editing [%s] %d+%d", t.c_str(), s, l); };
        loop->onResize = [=](uint32_t, uint32_t w, uint32_t h) { say("resize %ux%u", w, h); };
        loop->onOwnDragEnd = [=](const std::string& action) { say("dragend %s", action.c_str()); };
        loop->onCloseRequested = [this](uint32_t) { log.push_back("close"); };
        loop->onQuitRequested = [this] { log.push_back("quit?"); return false; };
        loop->pollEvents();
        log.clear();
    }

    std::function<void()> onDown;

    CocoaWindow& cocoa() { return static_cast<CocoaWindow&>(*window); }
    NSWindow* ns() { return cocoa().nswindow(); }

    void mouse(NSEventType type, float x, float y, NSEventModifierFlags flags = 0) {
        // To the view itself: AppKit gives a window that is not on the screen
        // no pointer.
        NSEvent* event = [NSEvent mouseEventWithType:type
                                            location:NSMakePoint(x, 300 - y)
                                       modifierFlags:flags
                                           timestamp:0
                                        windowNumber:ns().windowNumber
                                             context:nil
                                         eventNumber:0
                                          clickCount:1
                                            pressure:1];
        BroView* view = cocoa().view();
        if (type == NSEventTypeLeftMouseDown) [view mouseDown:event];
        else if (type == NSEventTypeLeftMouseUp) [view mouseUp:event];
        else if (type == NSEventTypeLeftMouseDragged) [view mouseDragged:event];
        else [view mouseMoved:event];
    }
    void key(NSEventType type, unsigned short code, NSString* characters, NSEventModifierFlags flags = 0, bool repeat = false) {
        [NSApp postEvent:[NSEvent keyEventWithType:type
                                          location:NSZeroPoint
                                     modifierFlags:flags
                                         timestamp:0
                                      windowNumber:ns().windowNumber
                                           context:nil
                                        characters:characters
                       charactersIgnoringModifiers:characters
                                         isARepeat:repeat
                                           keyCode:code]
                 atStart:NO];
    }
    std::string poll() {
        log.clear();
        loop->pollEvents();
        std::string all;
        for (const auto& line : log) all += (all.empty() ? "" : "; ") + line;
        return all;
    }
    void expect(const char* what, const std::string& want) {
        // The input method hands a key on in its own time: what has come so far
        // may be only the beginning of it.
        std::string got = poll();
        for (const double end = nowMs() + 5000; got != want && want.starts_with(got) && nowMs() < end;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            const std::string more = poll();
            if (!more.empty()) got += (got.empty() ? "" : "; ") + more;
        }
        if (got == want) return;
        std::printf("FAIL %s\n  want: %s\n  got:  %s\n", what, want.c_str(), got.c_str());
        ++g_failures;
    }
};

void testPointer(Fixture& f) {
    f.mouse(NSEventTypeLeftMouseDown, 10, 20);
    f.mouse(NSEventTypeLeftMouseDragged, 30, 25);
    f.mouse(NSEventTypeLeftMouseUp, 30, 25);
    f.expect("a press, a drag, a release", "down 1 10,20; move 30,25 by 20,5; up 1 30,25");
    f.mouse(NSEventTypeLeftMouseDown, 10, 20, NSEventModifierFlagControl);
    f.mouse(NSEventTypeLeftMouseUp, 10, 20);
    f.expect("Control-click is the right button to its release", "down 3 10,20; up 3 10,20");
    f.mouse(NSEventTypeLeftMouseUp, 10, 20);
    f.expect("a release with no press", "");
    f.mouse(NSEventTypeLeftMouseDown, 10, 20);
    f.mouse(NSEventTypeMouseMoved, 12, 20);
    f.expect("a release that went elsewhere", "down 1 10,20; up 1 12,20; move 12,20 by 0,0");
}

void testKeys(Fixture& f) {
    // The layout is the machine's: Return, Escape and an arrow are the same in all.
    f.key(NSEventTypeKeyDown, kVK_Return, @"\r");
    f.key(NSEventTypeKeyUp, kVK_Return, @"\r");
    f.expect("Return is no text", "key 13 40 0; keyup 13 40 0");
    f.key(NSEventTypeKeyDown, kVK_LeftArrow, @"\uF702", NSEventModifierFlagNumericPad | NSEventModifierFlagFunction);
    f.key(NSEventTypeKeyDown, kVK_LeftArrow, @"\uF702", NSEventModifierFlagNumericPad | NSEventModifierFlagFunction, true);
    f.key(NSEventTypeKeyUp, kVK_LeftArrow, @"\uF702");
    f.expect("an arrow, held", "key 1073741904 80 0; key 1073741904 80 0 repeat; keyup 1073741904 80 0");
    f.key(NSEventTypeKeyDown, kVK_Escape, @"\e", NSEventModifierFlagShift);
    f.key(NSEventTypeKeyUp, kVK_Escape, @"\e");
    f.expect("an event that says only Shift is the left one's", "key 27 41 1; keyup 27 41 0");

    f.key(NSEventTypeFlagsChanged, kVK_Command, @"", NSEventModifierFlagCommand | 0x8);
    f.key(NSEventTypeFlagsChanged, kVK_Command, @"", 0);
    f.expect("Command down and up", "key 1073742051 227 400; keyup 1073742051 227 0");
    f.key(NSEventTypeFlagsChanged, kVK_Command, @"", NSEventModifierFlagCommand | 0x8);
    f.key(NSEventTypeKeyDown, kVK_Escape, @"\e");
    f.key(NSEventTypeKeyUp, kVK_Escape, @"\e");
    f.expect("a Command whose release a menu had",
             "key 1073742051 227 400; keyup 1073742051 227 0; key 27 41 0; keyup 27 41 0");
}

void testText(Fixture& f) {
    f.key(NSEventTypeKeyDown, kVK_Space, @" ");
    f.key(NSEventTypeKeyUp, kVK_Space, @" ");
    f.expect("a page that takes no text gets none", "key 32 44 0; keyup 32 44 0");
    // The click focuses a field, whose handler starts text entry, with the
    // key already behind it in the queue.
    f.onDown = [&] { f.window->textInput().start(); };
    f.mouse(NSEventTypeLeftMouseDown, 5, 5);
    f.mouse(NSEventTypeLeftMouseUp, 5, 5);
    f.key(NSEventTypeKeyDown, kVK_Space, @" ");
    f.key(NSEventTypeKeyUp, kVK_Space, @" ");
    f.expect("typing right behind the click", "down 1 5,5; up 1 5,5; key 32 44 0; text  ; keyup 32 44 0");
    f.onDown = nullptr;
    f.key(NSEventTypeKeyDown, kVK_Space, @" ");
    f.key(NSEventTypeKeyUp, kVK_Space, @" ");
    f.expect("text, through the input method", "key 32 44 0; text  ; keyup 32 44 0");
    f.key(NSEventTypeKeyDown, kVK_Return, @"\r");
    f.key(NSEventTypeKeyUp, kVK_Return, @"\r");
    f.expect("Return in a field", "key 13 40 0; keyup 13 40 0");

    // What an input method calls as it composes and commits.
    BroView* view = f.cocoa().view();
    [view setMarkedText:@"か𠮷な" selectedRange:NSMakeRange(1, 2) replacementRange:NSMakeRange(NSNotFound, 0)];
    CHECK(view.hasMarkedText);
    f.expect("a composition, in characters", "editing [か𠮷な] 1+1");
    [view insertText:@"仮" replacementRange:NSMakeRange(NSNotFound, 0)];
    CHECK(!view.hasMarkedText);
    f.expect("a commit", "text 仮; editing [] 0+0");
    [view setMarkedText:@"x" selectedRange:NSMakeRange(1, 0) replacementRange:NSMakeRange(NSNotFound, 0)];
    f.window->textInput().stop();
    f.expect("leaving the field drops what was composed", "editing [x] 1+0; editing [] 0+0");
    CHECK(view.inputContext == nil);

    f.window->textInput().start();
    f.window->textInput().setArea(100, 50, 200, 20, 30);
    const NSRect caret = [view firstRectForCharacterRange:NSMakeRange(0, 0) actualRange:nullptr];
    const NSRect content = [f.ns() contentRectForFrameRect:f.ns().frame];
    CHECK(std::lround(caret.origin.x - content.origin.x) == 130);
    CHECK(std::lround(NSMaxY(content) - NSMaxY(caret)) == 50);
    f.window->textInput().stop();
    f.poll();
}

void testGeometry(Fixture& f) {
    Window& w = *f.window;
    auto is = [&](int x, int y, int width, int height) {
        int gx = 0, gy = 0, gw = 0, gh = 0;
        w.getPosition(gx, gy);
        w.getSize(gw, gh);
        if (gx == x && gy == y && gw == width && gh == height) return true;
        std::printf("  at %d,%d %dx%d, not %d,%d %dx%d\n", gx, gy, gw, gh, x, y, width, height);
        return false;
    };
    w.setPosition(200, 150);
    CHECK(is(200, 150, 400, 300));
    w.setWindowSize(500, 310);
    w.setWindowSize(520, 320);
    CHECK(is(200, 150, 520, 320));
    f.expect("only the newest size", "resize 520x320");
    int pw = 0, ph = 0;
    w.getSizeInPixels(pw, ph);
    CHECK(pw == std::lround(520 * w.getPixelDensity()) && ph == std::lround(320 * w.getPixelDensity()));

    w.setBorderless(true);
    CHECK(is(200, 150, 520, 320));
    w.setBorderless(false);
    CHECK(is(200, 150, 520, 320));
    w.setResizable(false);
    w.setResizable(true);
    CHECK(is(200, 150, 520, 320));
    CHECK(w.getTitle() == "bro test" && [f.ns().title isEqualToString:@"bro test"]);
    CHECK(f.ns().firstResponder == f.cocoa().view());

    w.setMinimumSize(600, 100);
    CHECK(is(200, 150, 600, 320));
    w.setMinimumSize(0, 0);
    w.setMaximumSize(300, 200);
    CHECK(is(200, 150, 300, 200));
    w.setWindowSize(900, 900);
    CHECK(is(200, 150, 300, 200));
    w.setMaximumSize(0, 0);
    w.setWindowSize(400, 300);
    CHECK(is(200, 150, 400, 300));
    f.poll();

    CHECK(w.isHidden() && !w.isMinimized() && !w.isMaximized() && !w.isFullscreen());
    w.setFullscreen(true);
    CHECK(w.isFullscreen() && !(f.ns().styleMask & NSWindowStyleMaskFullScreen));
    w.setFullscreen(false);
    CHECK(!w.isFullscreen());
    CHECK(w.currentDisplay() != 0);
}

void testClose(Fixture& f) {
    [f.ns() performClose:nil];
    f.expect("the last window's close asks to quit", "close; quit?");
    CHECK(!f.loop->shouldQuit());
    WindowConfig config;
    config.hidden = true;
    auto second = createWindow(config);
    [f.ns() performClose:nil];
    f.expect("with another window left", "close");
}

// What a drag offers other programs, written to a pasteboard of the test's.
void testDrag(Fixture& f) {
    NSPasteboard* board = [NSPasteboard pasteboardWithUniqueName];
    setenv("BRO_DRAG_TEST_PASTEBOARD", board.name.UTF8String, 1);
    DragSource drag;
    drag.data = {{"text/plain", "plain"}, {"text/html", "<b>h</b>"}, {"image/png", "png"}, {"application/x-bro-test", "own"},
                 {"text/uri-list", "file:///tmp/a%20b.txt\r\n# no\r\nfile:///tmp/c.txt\r\n"}};
    CHECK(!f.window->startDrag(drag));  // no drag out of a window not shown
    CHECK(cocoa::startDrag(f.cocoa(), drag));
    unsetenv("BRO_DRAG_TEST_PASTEBOARD");
    CHECK(board.pasteboardItems.count == 2);
    CHECK([[board stringForType:NSPasteboardTypeString] isEqualToString:@"plain"]);
    CHECK([[board stringForType:NSPasteboardTypeHTML] isEqualToString:@"<meta charset=\"utf-8\"><b>h</b>"]);
    CHECK([[board dataForType:NSPasteboardTypePNG] isEqualToData:[@"png" dataUsingEncoding:NSUTF8StringEncoding]]);
    CHECK([board dataForType:cocoa::typeForMime("application/x-bro-test")].length == 3);
    CHECK([[NSURL URLWithString:[board.pasteboardItems[0] stringForType:NSPasteboardTypeFileURL]].path isEqualToString:@"/tmp/a b.txt"]);
    CHECK([[NSURL URLWithString:[board.pasteboardItems[1] stringForType:NSPasteboardTypeFileURL]].path isEqualToString:@"/tmp/c.txt"]);
    CHECK(!cocoa::ownDragActive());
    [board releaseGlobally];
    f.expect("and it ends as a copy", "dragend copy");
}

void testWait(Fixture& f) {
    f.poll();
    double start = nowMs();
    // It blocks. (AppKit has events of its own now and then, so one wait may
    // end early; a loop that spun would go round many thousand times.)
    int waits = 0;
    while (nowMs() - start < 100.0) {
        f.loop->waitEvents(30.0);
        f.loop->pollEvents();
        ++waits;
    }
    CHECK(waits < 100);

    f.loop->wake();
    start = nowMs();
    f.loop->waitEvents(5000.0);
    CHECK(nowMs() - start < 1000.0);  // the wake came before the wait

    f.poll();
    std::thread waker([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        f.loop->wake();
    });
    start = nowMs();
    f.loop->waitEvents(5000.0);
    CHECK(nowMs() - start < 1000.0);
    waker.join();

    // Work on the main queue that queues an event ends a wait too.
    f.poll();
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 20 * NSEC_PER_MSEC), dispatch_get_main_queue(), ^{
        cocoa::Event e{};
        e.kind = cocoa::Event::Kind::Text;
        cocoa::post(std::move(e));
    });
    start = nowMs();
    f.loop->waitEvents(5000.0);
    CHECK(nowMs() - start < 1000.0);
    f.poll();
}

// A loop AppKit runs inside the pump (an open menu): the hook ticks from it.
void testModalHook(Fixture& f) {
    static int ticks = 0;  // static: the block below would take a local's value
    f.loop->setModalWindowEventHook([] { ++ticks; });
    f.poll();
    CHECK(ticks == 0);
    dispatch_async(dispatch_get_main_queue(), ^{
        NSDate* until = [NSDate dateWithTimeIntervalSinceNow:5.0];
        while (ticks < 3 && until.timeIntervalSinceNow > 0)
            [NSRunLoop.currentRunLoop runMode:NSEventTrackingRunLoopMode
                                   beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.02]];  // a timer does not end it
    });
    f.poll();
    CHECK(ticks >= 3);
    // Outside a poll nothing ticks.
    ticks = 0;
    [NSRunLoop.currentRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.1]];
    CHECK(ticks == 0);
    f.loop->setModalWindowEventHook(nullptr);
}

}  // namespace

int main() {
    @autoreleasepool {
        // No Dock icon, no focus taken.
        [[NSApplication sharedApplication] setActivationPolicy:NSApplicationActivationPolicyAccessory];
        selectWindowSystem(WindowSystemKind::Native);
        Fixture f;
        testPointer(f);
        testKeys(f);
        testText(f);
        testGeometry(f);
        testClose(f);
        testDrag(f);
        testWait(f);
        testModalHook(f);
    }
    std::printf(g_failures ? "%d failure(s)\n" : "cocoa window: all passed\n", g_failures);
    return g_failures ? 1 : 0;
}
