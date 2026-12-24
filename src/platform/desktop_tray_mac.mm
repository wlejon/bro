// The macOS tray: an NSStatusItem in the menu bar. Everything is on the main
// thread. An open menu is an AppKit loop inside pollEvents, during which the
// event loop's modal timer goes on running frames (cocoa_event_loop.mm), so
// the page may change or remove the tray while its menu is open.
//
// With no handler for a click the menu is the item's own, and AppKit opens it
// on any press. With one it is lent to the item for a right click only.
#include "platform/cocoa/cocoa_backend.h"
#include "platform/desktop_tray.h"
#include "util/log.h"

#include "broimage/decode.h"

#include <algorithm>

static NSStatusItem* g_item = nil;

@interface BroTrayTarget : NSObject
@property(nonatomic, strong) NSMenu* menu;  // nil when the config has none
@property(nonatomic) BOOL clickable;
- (void)pressed:(id)sender;
- (void)chosen:(NSMenuItem*)sender;
@end

@implementation BroTrayTarget
- (void)pressed:(id)sender {
    NSEvent* event = NSApp.currentEvent;
    const bool secondary = event.type == NSEventTypeRightMouseUp || (event.modifierFlags & NSEventModifierFlagControl);
    if (!secondary) {
        if (self.clickable) bro::platform::desktop::queueTrayClick({});
    } else if (self.menu) {
        NSStatusItem* item = g_item;
        item.menu = self.menu;
        [item.button performClick:nil];
        // (The page may have set another tray meanwhile.)
        item.menu = self.clickable ? nil : self.menu;
    }
}
- (void)chosen:(NSMenuItem*)sender {
    bro::platform::desktop::queueTrayClick(((NSString*)sender.representedObject).UTF8String ?: "");
}
@end

static BroTrayTarget* g_target = nil;

namespace bro::platform::desktop::tray_native {

namespace {

constexpr CGFloat kIconPoints = 18;  // what the menu bar has room for

NSString* text(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

/// Black on clear is a template, which the menu bar draws light or dark as it is itself.
bool isTemplate(const broimage::Image& img) {
    const uint8_t* p = img.pixels.data();
    bool clear = false;
    for (size_t i = 0, n = static_cast<size_t>(img.width) * img.height; i < n; ++i, p += 4) {
        if (p[3] < 8) clear = true;
        else if (std::max({p[0], p[1], p[2]}) > 24) return false;
    }
    return clear;
}

NSImage* loadIcon(const std::string& path) {
    NSImage* image = nil;
    if (!path.empty()) {
        broimage::Image img;
        std::string err;
        if (broimage::decode_file(path, img, &err)) {
            image = cocoa::imageFromRgba(img.width, img.height, img.pixels.data());
            [image setTemplate:isTemplate(img)];
        } else {
            LOG_WARN("bro.window.setTray: could not load the icon '%s' (%s)", path.c_str(), err.c_str());
        }
    }
    if (!image) image = [NSApp.applicationIconImage copy];
    const NSSize size = image.size;
    if (size.height > 0) image.size = NSMakeSize(size.width * kIconPoints / size.height, kIconPoints);
    return image;
}

NSMenu* buildMenu(const std::vector<TrayMenuItem>& items) {
    NSMenu* menu = [[NSMenu alloc] initWithTitle:@""];
    menu.autoenablesItems = NO;
    for (const TrayMenuItem& item : items) {
        if (item.separator) {
            [menu addItem:NSMenuItem.separatorItem];
            continue;
        }
        const bool opens = !item.items.empty();
        NSMenuItem* line = [[NSMenuItem alloc] initWithTitle:text(item.label)
                                                      action:opens ? nil : @selector(chosen:)
                                               keyEquivalent:@""];
        line.target = g_target;
        line.representedObject = text(item.id);
        line.state = item.checked ? NSControlStateValueOn : NSControlStateValueOff;
        line.enabled = item.enabled;
        if (opens) line.submenu = buildMenu(item.items);
        [menu addItem:line];
    }
    return menu;
}

}  // namespace

bool available() { return true; }

bool show(const TrayConfig& c) {
    @autoreleasepool {
        cocoa::setupApplication();
        if (!g_target) g_target = [[BroTrayTarget alloc] init];
        if (!g_item) {
            g_item = [NSStatusBar.systemStatusBar statusItemWithLength:NSVariableStatusItemLength];
            if (!g_item.button) {
                hide();
                return false;
            }
            g_item.button.target = g_target;
            g_item.button.action = @selector(pressed:);
            [g_item.button sendActionOn:NSEventMaskLeftMouseUp | NSEventMaskRightMouseUp];
        }
        g_item.button.image = loadIcon(c.icon);
        g_item.button.toolTip = c.tooltip.empty() ? nil : text(c.tooltip);
        g_target.menu = c.menu.empty() ? nil : buildMenu(c.menu);
        g_target.clickable = c.clickable;
        g_item.menu = c.clickable ? nil : g_target.menu;
        return true;
    }
}

void hide() {
    @autoreleasepool {
        [g_target.menu cancelTrackingWithoutAnimation];
        if (g_item) [NSStatusBar.systemStatusBar removeStatusItem:g_item];
        g_item = nil;
        g_target.menu = nil;
    }
}

}  // namespace bro::platform::desktop::tray_native
