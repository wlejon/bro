// `bro.window` (docs/window-api.js) + `bro.quit` + global `resizeTo`/`resizeBy`:
// the calling realm's platform window (a secondary window's own, else the main
// one): its state, flags, geometry, displays, and desktop APIs.

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_bro_namespaces.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/native_window_internal.h"
#include "embed/embed_bind.h"
#include "embed/embed_object_builder.h"
#include "engine/engine.h"
#include "platform/desktop_hotkeys.h"
#include "platform/desktop_platform.h"
#include "platform/window.h"
#include "util/interrupt.h"
#include "util/log.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string>

namespace ev = bronze::embed;

namespace bro::bronze_host {

bool windowIsHeadless() {
    auto* eng = hostEngine();
    return !eng || eng->displayMode() == engine::DisplayMode::Headless;
}

engine::WindowHost* windowChildHost() {
    auto* eng = hostEngine();
    dom::Document* doc = currentHostDocument();
    return eng && doc ? eng->windowHosts().forDocument(doc) : nullptr;
}

platform::Window* windowCurrentPlatform() {
    auto* eng = hostEngine();
    if (!eng) return nullptr;
    if (auto* h = windowChildHost()) return h->window.get();
    return eng->window();
}

void windowSetSizeImpl(int32_t width, int32_t height) {
    if (width < 1 || height < 1) return;
    auto* eng = hostEngine();
    if (!eng) return;
    if (auto* child = windowChildHost()) {
        child->opts.width = child->width = width;
        child->opts.height = child->height = height;
        if (child->window) child->window->setSize(width, height);
        return;
    }
    if (windowIsHeadless()) {
        eng->handleResize(width, height);
        return;
    }
    if (auto* w = windowCurrentPlatform()) {
        w->setWindowSize(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
}

void windowGetSizeImpl(int& wOut, int& hOut) {
    wOut = 0;
    hOut = 0;
    auto* eng = hostEngine();
    if (auto* child = windowChildHost()) {
        wOut = child->width;
        hOut = child->height;
        return;
    }
    if (!windowIsHeadless()) {
        if (auto* win = windowCurrentPlatform()) win->getSize(wOut, hOut);
    } else if (eng) {
        wOut = eng->viewportWidth();
        hOut = eng->viewportHeight();
    }
}

namespace {

std::string stateGet() {
    auto* w = windowCurrentPlatform();
    if (w) {
        if (w->isMinimized()) return "minimized";
        if (w->isFullscreen()) return "fullscreen";
        if (w->isMaximized()) return "maximized";
    }
    return "normal";
}

bool borderlessGet() { auto* w = windowCurrentPlatform(); return w && w->isBorderless(); }
void borderlessSet(ev::Value v) { if (auto* w = windowCurrentPlatform()) w->setBorderless(ev::toBool(v)); }

bool alwaysOnTopGet() { auto* w = windowCurrentPlatform(); return w && w->isAlwaysOnTop(); }
// The main window's goes through the engine, under the viewer's window.onTop.
void alwaysOnTopSet(ev::Value v) {
    auto* eng = hostEngine();
    if (eng && !windowChildHost()) { eng->setAppAlwaysOnTop(ev::toBool(v)); return; }
    if (auto* w = windowCurrentPlatform()) w->setAlwaysOnTop(ev::toBool(v));
}

// The main window's only: a secondary window (bro.window.open) is opaque
// and takes all of its input.
bool transparentGet() {
    auto* eng = hostEngine();
    return eng && !windowChildHost() && eng->windowTransparent();
}

bool clickThroughGet() {
    auto* eng = hostEngine();
    return eng && !windowChildHost() && eng->clickThrough();
}

void clickThroughSet(ev::Value v) {
    auto* eng = hostEngine();
    if (!eng || windowChildHost()) return;
    const bool on = ev::toBool(v);
    if (!eng->setClickThrough(on) && on) {
        LOG_WARN("bro.window.clickThrough: this window system cannot pass input through a window");
    }
}

std::string titleGet() {
    if (auto* child = windowChildHost()) return child->opts.title;
    if (auto* w = windowCurrentPlatform()) return w->getTitle();
    return {};
}

void titleSet(ev::Value v) {
    const std::string t = (ev::isUndefined(v) || ev::isNull(v)) ? std::string() : ev::toUtf8(v);
    if (auto* child = windowChildHost()) {
        child->opts.title = t;
        if (child->window) child->window->setTitle(t);
        return;
    }
    if (auto* w = windowCurrentPlatform()) w->setTitle(t);
}

ev::Value setTitleFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    titleSet(args.empty() ? ev::undefined() : args[0]);
    return ev::undefined();
}

double opacityGet() {
    if (auto* child = windowChildHost()) {
        return child->window ? static_cast<double>(child->window->getOpacity()) : 1.0;
    }
    if (auto* w = windowCurrentPlatform()) return static_cast<double>(w->getOpacity());
    return 1.0;
}

void opacitySet(ev::Value v) {
    const double n = ev::toDouble(v);
    const double clamped = std::isfinite(n) ? std::max(0.0, std::min(1.0, n)) : 1.0;
    const float op = static_cast<float>(clamped);
    if (auto* child = windowChildHost()) {
        if (child->window) child->window->setOpacity(op);
        return;
    }
    if (auto* w = windowCurrentPlatform()) w->setOpacity(op);
}

ev::Value setOpacityFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    opacitySet(args.empty() ? ev::undefined() : args[0]);
    return ev::undefined();
}

bool fullscreenGet() {
    if (auto* child = windowChildHost()) {
        return child->window ? child->window->isFullscreen() : false;
    }
    if (auto* w = windowCurrentPlatform()) return w->isFullscreen();
    return false;
}

void fullscreenSet(ev::Value v) {
    const bool fs = ev::toBool(v);
    if (auto* child = windowChildHost()) {
        if (child->window) child->window->setFullscreen(fs);
        return;
    }
    if (auto* w = windowCurrentPlatform()) w->setFullscreen(fs);
}

ev::Value setFullscreenFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    fullscreenSet(args.empty() ? ev::undefined() : args[0]);
    return ev::undefined();
}

bool toggleFullscreenFn() {
    const bool next = !fullscreenGet();
    fullscreenSet(ev::fromBool(next));
    return fullscreenGet();
}

bool focusedGet() {
    auto* eng = hostEngine();
    if (auto* child = windowChildHost()) {
        if (child->window && !windowIsHeadless()) return child->window->isFocused();
        return child->focused;
    }
    if (auto* w = windowCurrentPlatform()) {
        if (!windowIsHeadless()) return w->isFocused();
    }
    return eng ? eng->isWindowFocused() : true;
}

std::string displayModeGet() {
    auto* eng = hostEngine();
    if (!eng) return "headless";
    switch (eng->displayMode()) {
        case engine::DisplayMode::Windowed: return "windowed";
        case engine::DisplayMode::Headless: return "headless";
        case engine::DisplayMode::Server: return "server";
        case engine::DisplayMode::Drm: return "drm";
    }
    return "windowed";
}

std::string hotkeyRoutingGet() {
    auto* eng = hostEngine();
    if (!eng || eng->displayMode() == engine::DisplayMode::Headless ||
        eng->displayMode() == engine::DisplayMode::Server) {
        return "none";
    }
    if (eng->displayMode() == engine::DisplayMode::Drm || platform::desktop::desktopShellKeyboard()) {
        return "keyboard";
    }
#if defined(_WIN32) || defined(__APPLE__)
    return "system";
#else
    return "none";
#endif
}

void minimizeFn() { if (!windowIsHeadless()) if (auto* w = windowCurrentPlatform()) w->minimize(); }
void maximizeFn() { if (!windowIsHeadless()) if (auto* w = windowCurrentPlatform()) w->maximize(); }
// Off the screen and the taskbar, the page going on (at 60 frames a second at
// most, Engine::Impl::paceUnseen); show() brings it back to the front.
void hideFn() {
    if (!windowIsHeadless())
        if (auto* w = windowCurrentPlatform()) w->hide();
    if (auto* e = hostEngine(); e && !windowChildHost()) e->setPageVisibility(false);
}
ev::Value showFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    if (!args.empty() && ev::isObject(args[0]) && ev::toBool(ev::getProperty(args[0], "minimized"))) {
        auto* w = windowIsHeadless() ? nullptr : windowCurrentPlatform();
        if (w && w->isHidden()) {
            w->minimize();
            w->show();
        }
        return ev::undefined();
    }
    if (!windowIsHeadless()) {
        if (auto* w = windowCurrentPlatform()) {
            w->show();
            if (w->isMinimized()) w->restore();
            w->raise();
        }
    }
    if (auto* e = hostEngine(); e && !windowChildHost()) e->setPageVisibility(true);
    return ev::undefined();
}
void restoreFn() { if (!windowIsHeadless()) if (auto* w = windowCurrentPlatform()) w->restore(); }

ev::Value getPositionFn() {
    int x = 0, y = 0;
    if (auto* w = windowCurrentPlatform()) w->getPosition(x, y);
    ev::ObjectBuilder o;
    o.set("x", x);
    o.set("y", y);
    return o.build();
}

void setPositionFn(int32_t x, int32_t y) {
    if (windowIsHeadless()) return;
    if (auto* w = windowCurrentPlatform()) w->setPosition(x, y);
}

ev::Value getMinSizeFn() {
    int w = 0, h = 0;
    if (auto* win = windowCurrentPlatform()) win->getMinimumSize(w, h);
    ev::ObjectBuilder o;
    o.set("width", w);
    o.set("height", h);
    return o.build();
}

void setMinSizeFn(int32_t width, int32_t height) {
    if (auto* win = windowCurrentPlatform()) win->setMinimumSize(width, height);
}

ev::Value getMaxSizeFn() {
    int w = 0, h = 0;
    if (auto* win = windowCurrentPlatform()) win->getMaximumSize(w, h);
    ev::ObjectBuilder o;
    o.set("width", w);
    o.set("height", h);
    return o.build();
}

void setMaxSizeFn(int32_t width, int32_t height) {
    if (auto* win = windowCurrentPlatform()) win->setMaximumSize(width, height);
}

ev::Value getDisplaysFn() {
    ev::ArrayBuilder arr;
    auto* win = windowCurrentPlatform();
    if (!win) return arr.build();
    for (const auto& d : win->getDisplays()) {
        ev::ObjectBuilder bounds;
        bounds.set("x", d.x);
        bounds.set("y", d.y);
        bounds.set("width", d.width);
        bounds.set("height", d.height);

        ev::ObjectBuilder workArea;
        workArea.set("x", d.workX);
        workArea.set("y", d.workY);
        workArea.set("width", d.workWidth);
        workArea.set("height", d.workHeight);

        ev::ObjectBuilder o;
        o.set("id", static_cast<double>(d.id));
        o.set("name", d.name);
        o.set("x", d.x);
        o.set("y", d.y);
        o.set("width", d.width);
        o.set("height", d.height);
        o.set("workX", d.workX);
        o.set("workY", d.workY);
        o.set("workWidth", d.workWidth);
        o.set("workHeight", d.workHeight);
        o.set("bounds", bounds.build());
        o.set("workArea", workArea.build());
        o.set("refreshRate", d.refreshRate);
        o.set("contentScale", d.contentScale);
        o.set("isPrimary", d.isPrimary);
        o.set("isCurrent", d.isCurrent);
        arr.push(o.build());
    }
    return arr.build();
}

bool moveToDisplayFn(double id) {
    auto* w = windowCurrentPlatform();
    if (!w || windowIsHeadless()) return false;
    return w->moveToDisplay(static_cast<uint32_t>(id));
}

ev::Value getSizeFn() {
    int w = 0, h = 0;
    windowGetSizeImpl(w, h);
    ev::ObjectBuilder o;
    o.set("width", w);
    o.set("height", h);
    return o.build();
}

void checkAndSetSize(ev::Value wVal, ev::Value hVal) {
    if (ev::isUndefined(wVal) || ev::isUndefined(hVal)) {
        ev::throwTypeError("bro.window.setSize: width and height are required");
    }
    const double dw = ev::toDouble(wVal);
    const double dh = ev::toDouble(hVal);
    if (!std::isfinite(dw) || !std::isfinite(dh)) {
        ev::throwRangeError("bro.window.setSize: width and height must be >= 1");
    }
    const double rw = std::floor(dw + 0.5);
    const double rh = std::floor(dh + 0.5);
    if (!(rw >= 1.0 && rh >= 1.0)) {
        ev::throwRangeError("bro.window.setSize: width and height must be >= 1");
    }
    windowSetSizeImpl(static_cast<int32_t>(rw), static_cast<int32_t>(rh));
}

ev::Value setSizeFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    checkAndSetSize(args.empty() ? ev::undefined() : args[0],
                    args.size() > 1 ? args[1] : ev::undefined());
    return ev::undefined();
}

void windowQuitFn() {
    if (windowIsHeadless()) return;
    if (!bro::util::interrupted()) bro::util::requestInterrupt();
}

ev::Value resizeToGlobalFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    checkAndSetSize(args.empty() ? ev::undefined() : args[0],
                    args.size() > 1 ? args[1] : ev::undefined());
    return ev::undefined();
}

ev::Value resizeByGlobalFn(ev::Value /*self*/, std::span<const ev::Value> args) {
    int curW = 0, curH = 0;
    windowGetSizeImpl(curW, curH);
    const double dx = args.empty() ? 0.0 : ev::toDouble(args[0]);
    const double dy = args.size() > 1 ? ev::toDouble(args[1]) : 0.0;
    const double nx = curW + (std::isfinite(dx) ? dx : 0.0);
    const double ny = curH + (std::isfinite(dy) ? dy : 0.0);
    checkAndSetSize(ev::fromDouble(nx), ev::fromDouble(ny));
    return ev::undefined();
}

}  // namespace

void installWindowApi(ev::Value broRoot) {
    ev::Persistent broP(broRoot);

    ev::bindNamespace(broP.get(), "bro")
        .fn<&windowQuitFn>("quit");

    ev::Value winObj = ev::getProperty(broP.get(), "window");
    if (ev::isObject(winObj)) {
        ev::Persistent winP(winObj);
        ev::bindNamespace(winP.get(), "bro.window")
            .prop<&stateGet>("state")
            .prop<&borderlessGet, &borderlessSet>("borderless")
            .prop<&alwaysOnTopGet, &alwaysOnTopSet>("alwaysOnTop")
            .prop<&transparentGet>("transparent")
            .prop<&clickThroughGet, &clickThroughSet>("clickThrough")
            .prop<&titleGet, &titleSet>("title")
            .fn<&titleGet>("getTitle")
            .rawFn("setTitle", 1, &setTitleFn)
            .prop<&opacityGet, &opacitySet>("opacity")
            .fn<&opacityGet>("getOpacity")
            .rawFn("setOpacity", 1, &setOpacityFn)
            .prop<&fullscreenGet, &fullscreenSet>("fullscreen")
            .fn<&fullscreenGet>("getFullscreen")
            .rawFn("setFullscreen", 1, &setFullscreenFn)
            .fn<&toggleFullscreenFn>("toggleFullscreen")
            .prop<&focusedGet>("focused")
            .prop<&displayModeGet>("displayMode")
            .prop<&hotkeyRoutingGet>("hotkeyRouting")
            .fn<&minimizeFn>("minimize")
            .fn<&maximizeFn>("maximize")
            .fn<&restoreFn>("restore")
            .fn<&hideFn>("hide")
            .rawFn("show", 1, &showFn)
            .fn<&getPositionFn>("getPosition")
            .fn<&setPositionFn>("setPosition")
            .fn<&getMinSizeFn>("getMinSize")
            .fn<&setMinSizeFn>("setMinSize")
            .fn<&getMaxSizeFn>("getMaxSize")
            .fn<&setMaxSizeFn>("setMaxSize")
            .fn<&getDisplaysFn>("getDisplays")
            .fn<&moveToDisplayFn>("moveToDisplay")
            .fn<&getSizeFn>("getSize")
            .rawFn("setSize", 2, &setSizeFn);

        installWindowDesktopApi(winP.get());
    }

    ev::registerGlobal("resizeTo", ev::makeFunction(&resizeToGlobalFn, 2, "resizeTo"));
    ev::registerGlobal("resizeBy", ev::makeFunction(&resizeByGlobalFn, 2, "resizeBy"));
}

}  // namespace bro::bronze_host
