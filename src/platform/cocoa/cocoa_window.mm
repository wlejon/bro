// The Cocoa backend's window: creation, geometry, style and state. Its
// pointer, text entry and drops are in cocoa_view.mm.
#include "platform/cocoa/cocoa_window.h"

#include "platform/desktop_platform.h"
#include "platform/window_fit.h"
#include "util/log.h"

#include "broimage/decode.h"

#import <QuartzCore/CAMetalLayer.h>
#include <vulkan/vulkan_core.h>
// After the core header: the Metal surface.
#include <vulkan/vulkan_metal.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance, const char*);

using bro::platform::CocoaWindow;
using Kind = bro::platform::cocoa::Event::Kind;

@interface BroWindow : NSWindow
@end

@implementation BroWindow
// A borderless window takes the keyboard as any other does.
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
@end

@interface BroWindowDelegate : NSObject <NSWindowDelegate>
@property(nonatomic) CocoaWindow* owner;  // null once the window is gone
@end

@implementation BroWindowDelegate
- (BOOL)windowShouldClose:(NSWindow*)w {
    if (self.owner) self.owner->closeAsked();
    return NO;  // the app decides
}
- (void)windowDidBecomeKey:(NSNotification*)n { if (self.owner) self.owner->focusChanged(true); }
- (void)windowDidResignKey:(NSNotification*)n { if (self.owner) self.owner->focusChanged(false); }
- (void)windowDidMiniaturize:(NSNotification*)n { if (self.owner) self.owner->minimizedChanged(true); }
- (void)windowDidDeminiaturize:(NSNotification*)n { if (self.owner) self.owner->minimizedChanged(false); }
- (void)windowDidEndLiveResize:(NSNotification*)n { if (self.owner) self.owner->zoomChanged(); }
- (void)windowDidChangeOcclusionState:(NSNotification*)n { if (self.owner) self.owner->occlusionChanged(); }
- (void)windowWillEnterFullScreen:(NSNotification*)n { if (self.owner) self.owner->fullscreenWill(true); }
- (void)windowWillExitFullScreen:(NSNotification*)n { if (self.owner) self.owner->fullscreenWill(false); }
- (void)windowDidEnterFullScreen:(NSNotification*)n { if (self.owner) self.owner->fullscreenDid(true); }
- (void)windowDidExitFullScreen:(NSNotification*)n { if (self.owner) self.owner->fullscreenDid(false); }
- (void)windowDidFailToEnterFullScreen:(NSWindow*)w { if (self.owner) self.owner->fullscreenDid(false, true); }
- (void)windowDidFailToExitFullScreen:(NSWindow*)w { if (self.owner) self.owner->fullscreenDid(true, true); }
@end

namespace bro::platform {

namespace {

uint32_t g_nextId = 1;
std::vector<CocoaWindow*> g_windows;

int rounded(CGFloat v) { return static_cast<int>(std::lround(v)); }

WorkArea workOf(NSScreen* screen) {
    const NSRect r = cocoa::flipDesktop(screen.visibleFrame);
    return {rounded(r.origin.x), rounded(r.origin.y), rounded(r.size.width), rounded(r.size.height)};
}

// The screen whose area holds a desktop point.
NSScreen* screenAt(int x, int y) {
    for (NSScreen* screen in NSScreen.screens)
        if (NSPointInRect(NSMakePoint(x, y), cocoa::flipDesktop(screen.frame))) return screen;
    return nil;
}

}  // namespace

namespace cocoa {

const std::vector<CocoaWindow*>& allWindows() { return g_windows; }

CocoaWindow* windowOf(NSWindow* window) {
    for (CocoaWindow* w : g_windows)
        if (window && w->nswindow() == window) return w;
    return nullptr;
}

CocoaWindow* windowById(uint32_t id) {
    for (CocoaWindow* w : g_windows)
        if (w->windowId() == id) return w;
    return nullptr;
}

}  // namespace cocoa

cocoa::Event CocoaWindow::event(Kind kind) const {
    cocoa::Event e{};
    e.kind = kind;
    e.window = m_id;
    return e;
}

CocoaWindow::CocoaWindow(const WindowConfig& cfg)
    : m_title(cfg.title), m_width(cfg.width), m_height(cfg.height), m_backend(cfg.backend), m_vsyncPref(cfg.vsync),
      m_alwaysOnTop(cfg.alwaysOnTop), m_borderless(cfg.borderless), m_resizable(cfg.resizable) {
    cocoa::setupApplication();
    @autoreleasepool {
        m_id = g_nextId++;
        m_transparent = cfg.transparent && m_backend == GraphicsBackend::Vulkan;
        if (cfg.transparent && !m_transparent && !cfg.hidden)
            LOG_WARN("Transparent window: needs the GPU (Vulkan) presentation; this one is opaque");

        const NSRect content = placement(cfg);
        m_window = [[BroWindow alloc] initWithContentRect:content styleMask:style() backing:NSBackingStoreBuffered defer:NO];
        if (!m_window) throw std::runtime_error("AppKit could not make a window");
        m_window.releasedWhenClosed = NO;
        m_window.restorable = NO;
        m_window.title = cocoa::nsString(m_title);
        // Said outright, or a transparent window's clear pixels pass clicks on.
        m_window.ignoresMouseEvents = NO;
        if (m_transparent) {
            m_window.opaque = NO;
            m_window.hasShadow = NO;
            m_window.backgroundColor = NSColor.clearColor;
        }

        m_view = [[BroView alloc] initWithFrame:NSMakeRect(0, 0, content.size.width, content.size.height)];
        m_view.metal = m_backend == GraphicsBackend::Vulkan;
        m_view.wantsLayer = YES;
        m_view.layer.opaque = !m_transparent;
        // Black, for the moment before the first frame.
        if (!m_transparent) m_view.layer.backgroundColor = CGColorGetConstantColor(kCGColorBlack);
        [m_view registerForDraggedTypes:cocoa::droppableTypes()];
        m_window.contentView = m_view;
        [m_window makeFirstResponder:m_view];
        // The content is where it was asked for, frame or no frame.
        setContentRect(content);
        m_scale = static_cast<float>(m_window.backingScaleFactor);
        m_view.layer.contentsScale = m_scale;
        m_size = m_view.bounds.size;

        BroWindowDelegate* delegate = [[BroWindowDelegate alloc] init];
        delegate.owner = this;
        m_delegate = delegate;
        m_window.delegate = delegate;
        m_view.owner = this;
        applyLevel();
        applyLimits();
        g_windows.push_back(this);
        m_creating = false;
        if (!cfg.hidden) show();
    }
    LOG_INFO("Created window \"%s\" (%ux%u) with %s, %.0f pixels per point", cfg.title.c_str(), m_width, m_height,
             m_backend == GraphicsBackend::Vulkan ? "Vulkan" : "software presentation", m_scale);
}

// Where the config asks for the window's content, in AppKit's coordinates.
NSRect CocoaWindow::placement(const WindowConfig& cfg) {
    const bool visible = !cfg.hidden;
    bool useXY = visible && cfg.x != WindowConfig::kPosUnset && cfg.y != WindowConfig::kPosUnset;
    NSScreen* screen = NSScreen.screens.firstObject;
    if (useXY) {
        // The display that shows the title bar's middle, if one does.
        const int midX = cfg.x + static_cast<int>(m_width) / 2, midY = cfg.y + 8;
        NSScreen* at = screenAt(midX, midY);
        const WorkArea a = at ? workOf(at) : WorkArea{};
        if (cfg.onScreenOnly && (!at || midX < a.x || midX >= a.x + a.w || midY < a.y || midY >= a.y + a.h)) {
            LOG_INFO("Window: %d,%d is on no display now; placing it as usual", cfg.x, cfg.y);
            useXY = false;
        } else if (at) {
            screen = at;
        }
    }
    if (!useXY && visible && cfg.displayId) {
        if (NSScreen* s = cocoa::screenOf(cfg.displayId)) screen = s;
    }

    ClientRect r{cfg.x, cfg.y, static_cast<int>(m_width), static_cast<int>(m_height)};
    if (screen) {
        const NSRect frame = [NSWindow frameRectForContentRect:NSMakeRect(0, 0, r.w, r.h) styleMask:style()];
        const FrameBorders borders{rounded(NSMaxY(frame)) - r.h, rounded(-frame.origin.x), rounded(-frame.origin.y),
                                   rounded(NSMaxX(frame)) - r.w};
        const WorkArea work = workOf(screen);
        const ClientRect asked = r;
        if (useXY) {
            if (cfg.onScreenOnly && !cfg.borderless) r = fitOnWorkArea(work, borders, r);
        } else {
            if (visible && cfg.fitToWorkArea && !cfg.borderless) {
                r.w = std::clamp(r.w, 1, std::max(1, work.w - borders.left - borders.right));
                r.h = std::clamp(r.h, 1, std::max(1, work.h - borders.top - borders.bottom));
            }
            r.x = work.x + std::max(0, (work.w - r.w - borders.left - borders.right) / 2) + borders.left;
            r.y = work.y + std::max(0, (work.h - r.h - borders.top - borders.bottom) / 2) + borders.top;
        }
        if (r.w != asked.w || r.h != asked.h) {
            LOG_INFO("Window: %dx%d fits the display as %dx%d", asked.w, asked.h, r.w, r.h);
            m_width = static_cast<uint32_t>(r.w);
            m_height = static_cast<uint32_t>(r.h);
        }
    }
    return cocoa::flipDesktop(NSMakeRect(r.x, r.y, r.w, r.h));
}

CocoaWindow::~CocoaWindow() {
    @autoreleasepool {
        setClickThrough(false);
        if (cocoa::grabWindow() == this) cocoa::setGrabWindow(nullptr);
        m_relative = false;
        applyRelative();
        stop();
        keepAwake(false);
        setKeepAwake(false);
        flash(false);
        std::erase(g_windows, this);
        const bool wasKey = m_window.keyWindow;
        static_cast<BroWindowDelegate*>(m_delegate).owner = nullptr;
        m_view.owner = nullptr;
        m_window.delegate = nil;
        [m_window close];
        // AppKit hands the keyboard on only from an event loop it runs itself.
        if (wasKey) {
            for (NSWindow* next in NSApp.orderedWindows) {
                if (!cocoa::windowOf(next) || !next.visible) continue;
                [next makeKeyAndOrderFront:nil];
                break;
            }
        }
    }
}

// --- Presentation ---

bool CocoaWindow::createVulkanSurface(VkInstance instance, VkSurfaceKHR* surface) {
    auto create = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(vkGetInstanceProcAddr(instance, "vkCreateMetalSurfaceEXT"));
    if (!create || !m_view.metal) {
        LOG_ERROR("Vulkan: %s", create ? "the window was made without a Metal layer" : "the instance has no VK_EXT_metal_surface");
        return false;
    }
    VkMetalSurfaceCreateInfoEXT info{};
    info.sType = VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT;
    info.pLayer = static_cast<CAMetalLayer*>(m_view.layer);
    const VkResult r = create(instance, &info, nullptr, surface);
    if (r != VK_SUCCESS) LOG_ERROR("vkCreateMetalSurfaceEXT failed (%d)", static_cast<int>(r));
    return r == VK_SUCCESS;
}

bool CocoaWindow::startDrag(const DragSource& drag) {
    return !m_hidden && !desktop::isHeadless() && cocoa::startDrag(*this, drag);
}

// --- Geometry ---

NSWindowStyleMask CocoaWindow::style() const {
    NSWindowStyleMask s = NSWindowStyleMaskMiniaturizable;
    if (!m_borderless) s |= NSWindowStyleMaskTitled | NSWindowStyleMaskClosable;
    if (m_resizable) s |= NSWindowStyleMaskResizable;
    return s;
}

NSRect CocoaWindow::contentRect() const { return [m_window contentRectForFrameRect:m_window.frame]; }

void CocoaWindow::setContentRect(NSRect content) {
    [m_window setFrame:[m_window frameRectForContentRect:content] display:YES];
}

NSSize CocoaWindow::limited(NSSize size) const {
    size.width = std::max<CGFloat>({size.width, 1, CGFloat(m_minW)});
    size.height = std::max<CGFloat>({size.height, 1, CGFloat(m_minH)});
    if (m_maxW) size.width = std::min<CGFloat>(size.width, m_maxW);
    if (m_maxH) size.height = std::min<CGFloat>(size.height, m_maxH);
    return size;
}

void CocoaWindow::getSize(int& w, int& h) const {
    w = rounded(m_size.width);
    h = rounded(m_size.height);
}

void CocoaWindow::getSizeInPixels(int& w, int& h) const {
    w = rounded(m_size.width * m_scale);
    h = rounded(m_size.height * m_scale);
}

void CocoaWindow::setWindowSize(uint32_t width, uint32_t height) {
    m_width = width;
    m_height = height;
    const NSSize size = limited(NSMakeSize(width, height));
    if (m_fullscreen || m_inTransition) {
        m_sizeAfterFullscreen = size;
        return;
    }
    // The top left stays, which AppKit's own y axis would have grow upwards.
    NSRect content = contentRect();
    content.origin.y += content.size.height - size.height;
    content.size = size;
    setContentRect(content);
}

void CocoaWindow::setPosition(int x, int y) {
    if (m_fullscreen || m_inTransition) return;
    NSRect content = contentRect();
    content.origin = NSMakePoint(x, y);
    setContentRect(cocoa::flipDesktop(content));
}

void CocoaWindow::getPosition(int& x, int& y) const {
    const NSRect content = cocoa::flipDesktop(contentRect());
    x = rounded(content.origin.x);
    y = rounded(content.origin.y);
}

// The limits bind the edges a user drags; fullscreen has none, or the window
// would not fill the display.
void CocoaWindow::applyLimits() {
    const bool on = !m_fullscreen && !m_inFullscreen;
    m_window.contentMinSize = on ? NSMakeSize(std::max(1, m_minW), std::max(1, m_minH)) : NSMakeSize(1, 1);
    m_window.contentMaxSize = on ? NSMakeSize(m_maxW ? m_maxW : CGFLOAT_MAX, m_maxH ? m_maxH : CGFLOAT_MAX)
                                 : NSMakeSize(CGFLOAT_MAX, CGFLOAT_MAX);
}

void CocoaWindow::setMinimumSize(int w, int h) {
    m_minW = std::max(0, w);
    m_minH = std::max(0, h);
    applyLimits();
    const NSSize size = limited(m_size);
    if (!m_fullscreen && !NSEqualSizes(size, m_size)) setWindowSize(uint32_t(size.width), uint32_t(size.height));
}

void CocoaWindow::setMaximumSize(int w, int h) {
    m_maxW = std::max(0, w);
    m_maxH = std::max(0, h);
    applyLimits();
    const NSSize size = limited(m_size);
    if (!m_fullscreen && !NSEqualSizes(size, m_size)) setWindowSize(uint32_t(size.width), uint32_t(size.height));
}

void CocoaWindow::resized() {
    const NSSize size = m_view.bounds.size;
    if (m_creating || NSEqualSizes(size, m_size)) return;
    m_size = size;
    cocoa::Event e = event(Kind::Resize);
    e.x = static_cast<float>(rounded(size.width));
    e.y = static_cast<float>(rounded(size.height));
    cocoa::post(std::move(e));
    // Zoomed or not is known once AppKit is done with the resize.
    const uint32_t id = m_id;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (CocoaWindow* w = cocoa::windowById(id)) w->zoomChanged();
    });
    // An edge being dragged: draw at this size now, not a timer tick later.
    if (m_window.inLiveResize) cocoa::modalTick();
}

void CocoaWindow::zoomChanged() {
    if (m_window.inLiveResize) return;
    // A window that cannot be resized always counts as zoomed to AppKit.
    const bool zoomed = m_resizable && !m_fullscreen && !m_inFullscreen && m_window.zoomed;
    if (zoomed == m_zoomed) return;
    m_zoomed = zoomed;
    if (!zoomed) m_beforeZoom.reset();
    cocoa::post(event(zoomed ? Kind::Maximized : Kind::Restored));
}

void CocoaWindow::scaleChanged() {
    const float scale = static_cast<float>(m_window.backingScaleFactor);
    m_view.layer.contentsScale = scale;
    if (m_creating || scale == m_scale) return;
    m_scale = scale;
    cocoa::post(event(Kind::ScaleChanged));
    // The same size in points, another in pixels.
    cocoa::Event e = event(Kind::Resize);
    e.x = static_cast<float>(rounded(m_size.width));
    e.y = static_cast<float>(rounded(m_size.height));
    cocoa::post(std::move(e));
}

uint32_t CocoaWindow::currentDisplay() const {
    // A window that is not on the screen has none of its own yet.
    NSScreen* screen = m_window.screen;
    if (!screen) {
        const NSRect r = cocoa::flipDesktop(m_window.frame);
        screen = screenAt(rounded(NSMidX(r)), rounded(NSMidY(r)));
    }
    return cocoa::displayIdOf(screen ? screen : NSScreen.screens.firstObject);
}

bool CocoaWindow::moveToDisplay(uint32_t displayId) {
    NSScreen* screen = cocoa::screenOf(displayId);
    if (!screen) {
        LOG_INFO("moveToDisplay(%u): no such display", displayId);
        return false;
    }
    const NSRect work = screen.visibleFrame;
    const NSSize size = m_window.frame.size;
    [m_window setFrameOrigin:NSMakePoint(work.origin.x + std::max<CGFloat>(0, floor((work.size.width - size.width) / 2)),
                                         NSMaxY(work) - size.height -
                                             std::max<CGFloat>(0, floor((work.size.height - size.height) / 2)))];
    return true;
}

// --- Style and state ---

void CocoaWindow::setTitle(const std::string& title) {
    m_title = title;
    m_window.title = cocoa::nsString(title);
}

void CocoaWindow::setOpacity(float opacity) {
    m_opacity = std::clamp(opacity, 0.0f, 1.0f);
    m_window.alphaValue = m_opacity;
}

// The content stays where it is as the frame around it comes or goes.
void CocoaWindow::restyle() {
    if (m_fullscreen || m_inTransition || m_inFullscreen) return;  // when it is a plain window again
    const NSRect content = contentRect();
    applyStyle();
    setContentRect(content);
    applyLimits();
}

void CocoaWindow::applyStyle() {
    m_window.styleMask = style();
    // A change of style forgets both.
    m_window.title = cocoa::nsString(m_title);
    [m_window makeFirstResponder:m_view];
}

void CocoaWindow::setResizable(bool resizable) {
    m_resizable = resizable;
    restyle();
}

void CocoaWindow::setBorderless(bool borderless) {
    m_borderless = borderless;
    restyle();
}

void CocoaWindow::applyLevel() {
    m_window.level = m_alwaysOnTop && !m_fullscreen ? NSFloatingWindowLevel : NSNormalWindowLevel;
}

void CocoaWindow::setAlwaysOnTop(bool onTop) {
    m_alwaysOnTop = onTop;
    applyLevel();
}

// --- Fullscreen ---
//
// macOS's own, a space of the window's: what the green button does. It takes
// most of a second each way and cannot be turned back meanwhile, so what is
// asked for in between is done when it ends.

void CocoaWindow::setFullscreen(bool fullscreen) {
    if (fullscreen == m_fullscreen) return;
    m_fullscreen = fullscreen;
    // A window nobody sees yet goes fullscreen as it is shown.
    if (m_hidden || m_inTransition || fullscreen == m_inFullscreen) return;
    if (fullscreen) {
        // Only a window with a title bar and edges can be given a space.
        m_window.styleMask = style() | NSWindowStyleMaskTitled | NSWindowStyleMaskResizable;
        m_window.collectionBehavior |= NSWindowCollectionBehaviorFullScreenPrimary;
        if (m_window.miniaturized) [m_window deminiaturize:nil];
        applyLimits();
    }
    m_inTransition = true;
    [m_window toggleFullScreen:nil];
}

void CocoaWindow::fullscreenWill(bool enter) {
    // The user's own (the green button, the menu) is a request like ours.
    if (!m_inTransition) m_fullscreen = enter;
    m_inTransition = true;
    applyLevel();
    applyLimits();
}

void CocoaWindow::fullscreenDid(bool enter, bool failed) {
    if (failed) {
        LOG_WARN("Fullscreen: macOS refused to %s it", enter ? "leave" : "enter");
        m_fullscreen = enter;
    }
    m_inTransition = false;
    m_inFullscreen = enter;
    keepAwake(enter);
    if (enter == m_fullscreen) {
        if (!enter) {
            // The plain window it was, or was asked to be since.
            const NSRect was = contentRect();
            applyStyle();
            setContentRect(was);
            applyLevel();
            applyLimits();
            const NSSize size = m_sizeAfterFullscreen;
            m_sizeAfterFullscreen = NSZeroSize;
            if (size.width > 0) setWindowSize(uint32_t(size.width), uint32_t(size.height));
        }
        return;
    }
    // Asked for the other way meanwhile. AppKit is still inside
    // the end of this one: the next goes after it.
    m_fullscreen = enter;
    const uint32_t id = m_id;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (CocoaWindow* w = cocoa::windowById(id)) w->setFullscreen(!enter);
    });
}

// The display stays on while a window fills it.
void CocoaWindow::keepAwake(bool on) {
    if (on == (m_awake != nil)) return;
    if (on) {
        m_awake = [NSProcessInfo.processInfo
            beginActivityWithOptions:NSActivityUserInitiated | NSActivityIdleDisplaySleepDisabled
                              reason:@"A window is fullscreen"];
    } else {
        [NSProcessInfo.processInfo endActivity:m_awake];
        m_awake = nil;
    }
}

bool CocoaWindow::setKeepAwake(bool on) {
    if (on == (m_askedAwake != nil)) return true;
    if (on) {
        m_askedAwake = [NSProcessInfo.processInfo
            beginActivityWithOptions:NSActivityUserInitiated | NSActivityIdleDisplaySleepDisabled
                              reason:@"The app keeps the display on"];
    } else {
        [NSProcessInfo.processInfo endActivity:m_askedAwake];
        m_askedAwake = nil;
    }
    return true;
}

void CocoaWindow::sync() {
    // Everything but a change to or from fullscreen has happened by now.
    NSDate* until = [NSDate dateWithTimeIntervalSinceNow:3.0];
    while (m_inTransition && until.timeIntervalSinceNow > 0) {
        cocoa::waitForMessage(20.0);
        cocoa::pumpMessages();
    }
}

void CocoaWindow::minimize() {
    if (m_hidden) m_showAs = Show::Minimized;
    else [m_window miniaturize:nil];
}

void CocoaWindow::maximize() {
    if (m_hidden) m_showAs = Show::Maximized;
    else if (!m_fullscreen) {
        if (!m_beforeZoom) m_beforeZoom = m_window.frame;
        if (!m_window.zoomed) [m_window zoom:nil];
    }
    zoomChanged();
}

void CocoaWindow::restore() {
    m_showAs = Show::Normal;
    if (m_window.miniaturized) [m_window deminiaturize:nil];
    else if (m_beforeZoom) [m_window setFrame:*m_beforeZoom display:YES];
    // (To where its user had it. AppKit makes a place up for a window that has
    // been no other size, which is why the one above is kept.)
    else if (m_zoomed) [m_window zoom:nil];
    m_beforeZoom.reset();
    zoomChanged();
}

void CocoaWindow::minimizedChanged(bool minimized) { cocoa::post(event(minimized ? Kind::Minimized : Kind::Restored)); }

void CocoaWindow::occlusionChanged() {
    const bool occluded = !(m_window.occlusionState & NSWindowOcclusionStateVisible);
    if (occluded == m_occluded) return;
    m_occluded = occluded;
    cocoa::post(event(occluded ? Kind::Occluded : Kind::Exposed));
}

void CocoaWindow::show() {
    if (desktop::isHeadless()) return;
    m_hidden = false;
    const Show as = std::exchange(m_showAs, Show::Normal);
    if (as == Show::Minimized) {
        [m_window miniaturize:nil];
        return;
    }
    [m_window makeKeyAndOrderFront:nil];
    if (as == Show::Maximized && !m_window.zoomed) [m_window zoom:nil];
    if (m_fullscreen != m_inFullscreen) {
        const bool to = m_fullscreen;
        m_fullscreen = m_inFullscreen;
        setFullscreen(to);
    }
    // The program just started is the one its user is waiting for.
    static bool activated = false;
    if (!std::exchange(activated, true)) [NSApp activateIgnoringOtherApps:YES];
}

void CocoaWindow::hide() {
    if (m_hidden) return;
    m_hidden = true;
    applyRelative();
    [m_window orderOut:nil];
}

void CocoaWindow::raise() {
    if (m_hidden || desktop::isHeadless()) return;
    [NSApp activateIgnoringOtherApps:YES];
    [m_window makeKeyAndOrderFront:nil];
}

void CocoaWindow::focusChanged(bool focused) {
    if (focused == m_focused) return;
    if (!focused) cocoa::releaseKeys(m_id);
    m_focused = focused;
    applyRelative();
    cocoa::applyGrab();
    cocoa::post(event(focused ? Kind::FocusGained : Kind::FocusLost));
}

void CocoaWindow::closeAsked() {
    cocoa::post(event(Kind::CloseRequested));
    // The last window's close is the app's quit.
    if (g_windows.size() == 1) cocoa::post(event(Kind::Quit));
}

// The Dock icon bounces until the application is used.
bool CocoaWindow::flash(bool on) {
    if (desktop::isHeadless()) return true;
    if (m_attention) [NSApp cancelUserAttentionRequest:m_attention];
    m_attention = on ? [NSApp requestUserAttention:NSCriticalRequest] : 0;
    return true;
}

void CocoaWindow::setIcon(const std::string& pngPath) {
    broimage::Image img;
    std::string err;
    if (!broimage::decode_file(pngPath, img, &err)) {
        LOG_INFO("Window icon: could not load '%s' (%s)", pngPath.c_str(), err.c_str());
        return;
    }
    setIconPixels(img.width, img.height, img.pixels.data());
}

// Windows have no icon on macOS: it is the application's, in the Dock.
bool CocoaWindow::setIconPixels(int width, int height, const uint8_t* rgba) {
    if (width <= 0 || height <= 0 || !rgba) return false;
    if (desktop::isHeadless()) return true;
    @autoreleasepool {
        NSImage* image = cocoa::imageFromRgba(width, height, rgba);
        if (!image) return false;
        NSApp.applicationIconImage = image;
        if (NSApp.dockTile.contentView) [NSApp.dockTile display];  // the progress bar is drawn over it
    }
    return true;
}

NSImage* cocoa::imageFromRgba(int width, int height, const uint8_t* rgba) {
    NSBitmapImageRep* rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
                                                                    pixelsWide:width
                                                                    pixelsHigh:height
                                                                 bitsPerSample:8
                                                               samplesPerPixel:4
                                                                      hasAlpha:YES
                                                                      isPlanar:NO
                                                                colorSpaceName:NSDeviceRGBColorSpace
                                                                  bitmapFormat:NSBitmapFormatAlphaNonpremultiplied
                                                                   bytesPerRow:width * 4
                                                                  bitsPerPixel:32];
    if (!rep) return nil;
    std::copy_n(rgba, static_cast<size_t>(width) * height * 4, rep.bitmapData);
    NSImage* image = [[NSImage alloc] initWithSize:NSMakeSize(width, height)];
    [image addRepresentation:rep];
    return image;
}

// --- Click-through ---
//
// A window takes all pointer input or none of it (ignoresMouseEvents), so it
// follows the pointer: over the region it takes input, elsewhere it lets it
// by. While it does it hears of no motion itself; a monitor of the events
// other applications get tells of the pointer coming back.

bool CocoaWindow::setClickThrough(bool on) {
    if (on == m_clickThrough) return true;
    m_clickThrough = on;
    if (desktop::isHeadless()) return true;
    if (on) {
        const uint32_t id = m_id;
        m_pointerMonitor = [NSEvent
            addGlobalMonitorForEventsMatchingMask:NSEventMaskMouseMoved | NSEventMaskLeftMouseDragged |
                                                  NSEventMaskRightMouseDragged | NSEventMaskOtherMouseDragged
                                          handler:^(NSEvent*) {
                                              if (CocoaWindow* w = cocoa::windowById(id)) w->followPointer();
                                          }];
        followPointer();
    } else {
        if (m_pointerMonitor) [NSEvent removeMonitor:m_pointerMonitor];
        m_pointerMonitor = nil;
        m_window.ignoresMouseEvents = NO;
    }
    return true;
}

void CocoaWindow::setInputRegion(const std::vector<WindowRect>& rects) {
    m_inputRegion = rects;
    if (m_clickThrough && m_pointerMonitor) followPointer();
}

void CocoaWindow::followPointer() {
    if (m_buttons) return;  // a drag begun on the page stays its own
    const NSPoint p = [m_view convertPoint:m_window.mouseLocationOutsideOfEventStream fromView:nil];
    const bool takes = std::any_of(m_inputRegion.begin(), m_inputRegion.end(), [&](const WindowRect& r) {
        return p.x >= r.x && p.x < r.x + r.w && p.y >= r.y && p.y < r.y + r.h;
    });
    if (m_window.ignoresMouseEvents != !takes) m_window.ignoresMouseEvents = !takes;
}

void CocoaWindow::setKeyboardGrab(bool on) {
    if (on) cocoa::setGrabWindow(this);
    else if (cocoa::grabWindow() == this) cocoa::setGrabWindow(nullptr);
}

NativeHandle CocoaWindow::nativeHandle() const {
    NativeHandle h;
    h.kind = NativeHandle::Kind::Cocoa;
    h.cocoaWindow = (__bridge void*)m_window;
    return h;
}

}  // namespace bro::platform
