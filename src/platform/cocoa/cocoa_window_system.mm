// The Cocoa window system: this process as an application (its menus, what
// macOS asks of it), and the services that belong to no window: power, the
// light / dark setting, opening a URL.
#include "platform/backends.h"
#include "platform/clipboard.h"
#include "platform/cocoa/cocoa_window.h"
#include "platform/event_loop.h"
#include "platform/gamepads.h"
#include "platform/system_info.h"
#include "util/interrupt.h"
#include "util/log.h"

#import <Carbon/Carbon.h>
#import <IOKit/ps/IOPSKeys.h>
#import <IOKit/ps/IOPowerSources.h>

using bro::platform::CocoaWindow;
namespace cocoa = bro::platform::cocoa;
using Kind = cocoa::Event::Kind;

namespace {

void postEvent(Kind kind, uint32_t window = 0) {
    cocoa::Event e{};
    e.kind = kind;
    e.window = window;
    cocoa::post(std::move(e));
}

NSString* applicationName() {
    NSBundle* bundle = NSBundle.mainBundle;
    for (NSString* key in @[ @"CFBundleDisplayName", @"CFBundleName" ]) {
        NSString* name = [bundle objectForInfoDictionaryKey:key];
        if ([name isKindOfClass:NSString.class] && name.length) return name;
    }
    return NSProcessInfo.processInfo.processName;
}

NSMenu* addMenu(NSMenu* bar, NSString* title) {
    NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:title action:nil keyEquivalent:@""];
    item.submenu = [[NSMenu alloc] initWithTitle:title];
    [bar addItem:item];
    return item.submenu;
}

// The menus every Mac application has. Their shortcuts reach the page as
// keys first (cocoa::keyEvent).
void createMenus() {
    NSString* name = applicationName();
    NSMenu* bar = [[NSMenu alloc] init];
    NSApp.mainMenu = bar;

    NSMenu* app = addMenu(bar, @"");
    [app addItemWithTitle:[@"About " stringByAppendingString:name] action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    NSMenu* services = [[NSMenu alloc] initWithTitle:@""];
    [app addItemWithTitle:@"Services" action:nil keyEquivalent:@""].submenu = services;
    NSApp.servicesMenu = services;
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:[@"Hide " stringByAppendingString:name] action:@selector(hide:) keyEquivalent:@"h"];
    [app addItemWithTitle:@"Hide Others" action:@selector(hideOtherApplications:) keyEquivalent:@"h"].keyEquivalentModifierMask =
        NSEventModifierFlagOption | NSEventModifierFlagCommand;
    [app addItemWithTitle:@"Show All" action:@selector(unhideAllApplications:) keyEquivalent:@""];
    [app addItem:NSMenuItem.separatorItem];
    [app addItemWithTitle:[@"Quit " stringByAppendingString:name] action:@selector(terminate:) keyEquivalent:@"q"];

    NSMenu* window = addMenu(bar, @"Window");
    [window addItemWithTitle:@"Close" action:@selector(performClose:) keyEquivalent:@"w"];
    [window addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [window addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
    [window addItemWithTitle:@"Enter Full Screen" action:@selector(toggleFullScreen:) keyEquivalent:@"f"].keyEquivalentModifierMask =
        NSEventModifierFlagControl | NSEventModifierFlagCommand;
    NSApp.windowsMenu = window;
}

}  // namespace

@interface BroAppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation BroAppDelegate

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)sender {
    // Quit in the menu, the Dock, or a logout: the page is asked when the
    // event is dispatched, and the engine then stops as it does for a close.
    postEvent(Kind::Quit);
    return NSTerminateCancel;
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
    return NO;
}

- (BOOL)applicationSupportsSecureRestorableState:(NSApplication*)app {
    return YES;
}

// "Open With", a file dropped on the Dock icon, a URL scheme of the bundle's.
- (void)application:(NSApplication*)application openURLs:(NSArray<NSURL*>*)urls {
    cocoa::Event e{};
    e.kind = Kind::DropFiles;
    for (NSURL* url in urls) e.paths.push_back(cocoa::utf8(url.isFileURL ? url.path : url.absoluteString));
    if (!e.paths.empty()) cocoa::post(std::move(e));
}

// A hidden application (Command+H) shows nothing: its pages are not visible.
- (void)applicationDidHide:(NSNotification*)note {
    for (const CocoaWindow* w : cocoa::allWindows())
        if (!w->isMinimized()) postEvent(Kind::Minimized, w->windowId());
}

- (void)applicationDidUnhide:(NSNotification*)note {
    for (const CocoaWindow* w : cocoa::allWindows())
        if (!w->isMinimized()) postEvent(Kind::Restored, w->windowId());
}

- (void)applicationDidChangeScreenParameters:(NSNotification*)note {
    for (const CocoaWindow* w : cocoa::allWindows()) postEvent(Kind::ScaleChanged, w->windowId());
}

- (void)observeValueForKeyPath:(NSString*)path ofObject:(id)object change:(NSDictionary*)change context:(void*)context {
    postEvent(Kind::ThemeChanged);
}

@end

namespace bro::platform {

namespace cocoa {

NSString* nsString(const std::string& s) {
    NSString* str = [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding];
    return str ? str : @"";
}

std::string utf8(NSString* s) {
    NSData* bytes = [s dataUsingEncoding:NSUTF8StringEncoding allowLossyConversion:YES];
    return bytes ? std::string(static_cast<const char*>(bytes.bytes), bytes.length) : std::string();
}

void setupApplication() {
    static BroAppDelegate* delegate = nil;
    if (delegate) return;
    @autoreleasepool {
        util::installSignalHandler();
        [NSUserDefaults.standardUserDefaults registerDefaults:@{
            @"AppleMomentumScrollSupported" : @YES,
            // bro reads its own command line: a path on it is not a document.
            @"NSTreatUnknownArgumentsAsOpen" : @"NO",
            // A key held repeats; it does not open the menu of accents.
            @"ApplePressAndHoldEnabled" : @NO,
            @"ApplePersistenceIgnoreState" : @YES,
        }];
        [NSApplication sharedApplication];
        // A program that is no bundle starts out unable to have a window; a
        // bundle says itself what it is.
        if (NSApp.activationPolicy == NSApplicationActivationPolicyProhibited)
            [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        NSWindow.allowsAutomaticWindowTabbing = NO;
        if (!NSApp.mainMenu) createMenus();
        delegate = [[BroAppDelegate alloc] init];
        NSApp.delegate = delegate;
        [NSApp finishLaunching];
        [NSApp addObserver:delegate forKeyPath:@"effectiveAppearance" options:0 context:nullptr];
    }
}

namespace {

class CocoaSystemInfo final : public SystemInfo {
public:
    PowerInfo power() override {
        PowerInfo info;
        @autoreleasepool {
            CFTypeRef blob = IOPSCopyPowerSourcesInfo();
            if (!blob) return info;
            NSArray* sources = CFBridgingRelease(IOPSCopyPowerSourcesList(blob));
            info.state = PowerInfo::State::NoBattery;
            for (id source in sources) {
                NSDictionary* d = (__bridge NSDictionary*)IOPSGetPowerSourceDescription(blob, (__bridge CFTypeRef)source);
                // Not the charge of a UPS or of a mouse.
                if (![d[@kIOPSTypeKey] isEqual:@kIOPSInternalBatteryType] || ![d[@kIOPSIsPresentKey] boolValue]) continue;
                const bool onAc = [d[@kIOPSPowerSourceStateKey] isEqual:@kIOPSACPowerValue];
                const bool charging = [d[@kIOPSIsChargingKey] boolValue];
                info.state = !onAc     ? PowerInfo::State::OnBattery
                             : charging ? PowerInfo::State::Charging
                                        : PowerInfo::State::Charged;
                const int most = [d[@kIOPSMaxCapacityKey] intValue];
                if (most > 0) info.percent = [d[@kIOPSCurrentCapacityKey] intValue] * 100 / most;
                // Minutes; -1 while macOS is still working it out.
                const int minutes = onAc ? -1 : [d[@kIOPSTimeToEmptyKey] intValue];
                if (minutes > 0) info.secondsLeft = minutes * 60;
                break;
            }
            CFRelease(blob);
        }
        return info;
    }

    SystemTheme theme() override {
        @autoreleasepool {
            if (NSApp && NSThread.isMainThread) {
                NSAppearanceName is = [NSApp.effectiveAppearance
                    bestMatchFromAppearancesWithNames:@[ NSAppearanceNameAqua, NSAppearanceNameDarkAqua ]];
                return [is isEqualToString:NSAppearanceNameDarkAqua] ? SystemTheme::Dark : SystemTheme::Light;
            }
            // The setting itself, where there is no application.
            NSString* style = [NSUserDefaults.standardUserDefaults stringForKey:@"AppleInterfaceStyle"];
            return [style isEqualToString:@"Dark"] ? SystemTheme::Dark : SystemTheme::Light;
        }
    }

    bool openUrl(const std::string& url, std::string* error) override {
        @autoreleasepool {
            NSString* s = nsString(url);
            NSURL* target = [NSURL URLWithString:s];
            if (!target.scheme) target = [NSURL fileURLWithPath:s];
            if (![NSWorkspace.sharedWorkspace URLForApplicationToOpenURL:target]) {
                if (error)
                    *error = target.isFileURL && ![NSFileManager.defaultManager fileExistsAtPath:target.path]
                                 ? "not found" : "nothing is set up to open it";
                return false;
            }
            if ([NSWorkspace.sharedWorkspace openURL:target]) return true;
            if (error) *error = "macOS could not open it";
            return false;
        }
    }

    std::optional<UserActivity> userActivity() override {
        UserActivity now;
        now.idleMs = 1000.0 * CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState,
                                                                     kCGAnyInputEventType);
        @autoreleasepool {
            NSDictionary* session = CFBridgingRelease(CGSessionCopyCurrentDictionary());
            now.locked = [session[@"CGSSessionScreenIsLocked"] boolValue];
        }
        return now;
    }
};

class CocoaWindowSystem final : public WindowSystem {
public:
    const char* name() const override { return "cocoa"; }
    std::string driverName() const override { return allWindows().empty() ? "" : "cocoa"; }
    std::unique_ptr<Window> createWindow(const WindowConfig& config) override {
        return std::make_unique<CocoaWindow>(config);
    }
    std::unique_ptr<EventLoop> createEventLoop() override { return cocoa::createEventLoop(); }
    void pumpEvents() override { pumpMessages(); }
    bool inputPending(bool continuous) override {
        if (!NSApp) return false;
        NSEventMask mask = NSEventMaskKeyDown | NSEventMaskKeyUp | NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp |
                           NSEventMaskRightMouseDown | NSEventMaskRightMouseUp | NSEventMaskOtherMouseDown |
                           NSEventMaskOtherMouseUp;
        if (continuous)
            mask |= NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged | NSEventMaskRightMouseDragged |
                    NSEventMaskOtherMouseDragged | NSEventMaskScrollWheel;
        @autoreleasepool {
            return [NSApp nextEventMatchingMask:mask
                                      untilDate:NSDate.distantPast
                                         inMode:NSDefaultRunLoopMode
                                        dequeue:NO] != nil;
        }
    }
    std::vector<std::string> vulkanInstanceExtensions() override {
        return {"VK_KHR_surface", "VK_EXT_metal_surface"};
    }
    Displays& displays() override { return cocoa::displays(); }
    Keyboard& keyboard() override { return cocoa::keyboard(); }
    Clipboard& clipboard() override { return cocoa::clipboard(); }
    DialogBackend& dialogs() override { return cocoa::dialogs(); }
    SystemInfo& systemInfo() override { return cocoa::systemInfo(); }
    Gamepads& gamepads() override { return cocoa::gamepads(); }
};

}  // namespace

SystemInfo& systemInfo() {
    static CocoaSystemInfo s;
    return s;
}

}  // namespace cocoa

WindowSystem& nativeWindowSystem() {
    static cocoa::CocoaWindowSystem s;
    return s;
}

}  // namespace bro::platform
