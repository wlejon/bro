// Emulation: the viewport, what media queries are told, and the language.
// Overlay: a box drawn over an element, the inspector's own, and the lines of
// grids and flex containers.

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "engine/iframe.h"
#include "engine/inspector.h"
#include "engine/locale_prefs.h"
#include "engine/window_host.h"
#include "platform/window.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <map>
#include <utility>

namespace bro::cdp {

namespace {

struct Emulated {
    bool viewport = false;       // overridden now
    int width = 0, height = 0;   // what it was before
    bool scaled = false;
} g_emulated;

void resize(engine::Engine& e, int w, int h) {
    if (e.displayMode() == engine::DisplayMode::Headless) return e.handleResize(w, h);
    if (platform::Window* win = e.window()) win->setWindowSize(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
}

// A secondary window's size, which its WindowPage keeps the first of.
bool resizeWindow(Host& h, WindowPage& page, int w, int t) {
    engine::Engine& e = h.engine();
    engine::WindowHost* host = e.windowHosts().byId(page.window);
    if (!host || !host->window) return false;
    if (page.width == 0) {
        page.width = host->width;
        page.height = host->height;
    }
    if (e.displayMode() == engine::DisplayMode::Headless) e.windowHosts().resized(host->windowId, w, t);
    else host->window->setWindowSize(static_cast<uint32_t>(w), static_cast<uint32_t>(t));
    return true;
}

void clearWindowMetrics(Host& h, WindowPage& page) {
    if (page.width > 0 && page.height > 0) resizeWindow(h, page, page.width, page.height);
    page.width = page.height = 0;
}

void clearMetrics(Host& h) {
    engine::Engine& e = h.engine();
    if (g_emulated.scaled) e.setDeviceScaleFactor(1.0f);
    if (g_emulated.viewport) resize(e, g_emulated.width, g_emulated.height);
    g_emulated.viewport = g_emulated.scaled = false;
}

void setMetrics(Host& h, const CallPtr& c) {
    engine::Engine& e = h.engine();
    const int w = static_cast<int>(c->num("width")), t = static_cast<int>(c->num("height"));
    const double scale = c->num("deviceScaleFactor");
    if (w < 0 || t < 0 || w > 16384 || t > 16384 || scale < 0)
        return h.fail(c, kInvalidParams, "Width and height values must be positive, not greater than 16384");
    if (WindowPage* own = h.windowOf(c)) {
        // Its scale is the display's, with a window or without.
        if (w > 0 && t > 0 && !resizeWindow(h, *own, w, t)) return h.fail(c, kServerError, "The window is closed");
        settleWindows(h);
        return h.reply(c);
    }
    if (w > 0 && t > 0) {
        if (!g_emulated.viewport) {
            g_emulated.width = e.viewportWidth();
            g_emulated.height = e.viewportHeight();
            g_emulated.viewport = true;
        }
        // The page is this big, beside whatever chrome of bro's there is.
        const int ww = w + e.viewportWidth() - e.contentWidth(), wt = t + e.viewportHeight() - e.contentHeight();
        if (ww != e.viewportWidth() || wt != e.viewportHeight()) resize(e, ww, wt);
    }
    // A window's scale is its display's; without a window it is the client's.
    if (scale > 0 && e.displayMode() == engine::DisplayMode::Headless) {
        e.setDeviceScaleFactor(static_cast<float>(scale));
        g_emulated.scaled = scale != 1;
    }
    h.reply(c);
}

// What media queries are told, by page target.
struct Media {
    std::string type;                             // "": the page's own
    std::map<std::string, std::string> features;  // prefers-*, forced-colors
};
std::map<std::string, Media> g_media;
bool g_locale = false;  // a client chose the language

void applyTo(Host& h, dom::Document& doc) {
    const bronze_host::Compartment* c = bronze_host::compartmentForDocument(&doc);
    if (!c) return;
    const auto it = g_media.find(h.targetOf(c->id));
    const Media media = it == g_media.end() ? Media{} : it->second;
    const auto feature = [&](const char* name) {
        const auto f = media.features.find(name);
        return f == media.features.end() ? std::string() : f->second;
    };
    doc.setMediaType(media.type.empty() ? "screen" : media.type);
    if (const std::string v = feature("prefers-color-scheme"); v == "dark" || v == "light")
        doc.setMediaColorScheme(v);
    dom::ViewerPrefs prefs = h.engine().viewerPrefs();
    if (const std::string v = feature("prefers-reduced-motion"); !v.empty()) prefs.reducedMotion = v == "reduce";
    if (const std::string v = feature("prefers-contrast"); !v.empty()) prefs.contrast = v;
    if (const std::string v = feature("forced-colors"); !v.empty()) prefs.forcedColors = v == "active";
    if (const std::string v = feature("prefers-reduced-transparency"); !v.empty())
        prefs.reducedTransparency = v == "reduce";
    doc.setViewerPrefs(prefs);
}

void setMedia(Host& h, const CallPtr& c) {
    static const char* const known[] = {"prefers-color-scheme", "prefers-reduced-motion", "prefers-contrast",
                                        "forced-colors", "prefers-reduced-transparency"};
    Media& set = g_media[h.pageOf(c)];
    if (c->has("media")) {
        const std::string media = c->str("media");
        if (!media.empty() && media != "screen" && media != "print")
            return h.fail(c, kInvalidParams, "Unsupported media: " + media);
        set.type = media;
    }
    if (c->has("features")) {
        set.features.clear();
        for (const JsonValue& f : c->param("features").array) {
            const std::string name = f.get("name").string, value = f.get("value").string;
            for (const char* k : known)
                if (name == k && !value.empty()) set.features[name] = value;
        }
    }
    h.engine().applyColorScheme();
    h.engine().applyViewerPrefs();
    applyMediaEmulation(h);
    h.reply(c);
}

// What the page reads as navigator.userAgent, in the documents there are and
// those to come. Requests keep bro's own.
void setUserAgent(Host& h, const CallPtr& c) {
    static const std::string kId = "user-agent";
    if (!c->param("userAgent").isString()) return h.fail(c, kInvalidParams, "Invalid parameters: userAgent is a string");
    const std::string page = h.pageOf(c);
    std::erase_if(h.newDocumentScripts, [&](const auto& s) { return s.id == kId && s.target == page; });
    // An empty one is no override: back to the object's own.
    const std::string agent = c->str("userAgent"), platform = c->str("platform");
    const auto define = [](const char* name, const std::string& value) {
        const std::string key = JsonOut::quoted(name);
        if (value.empty()) return std::string();
        return "Object.defineProperty(navigator, " + key + ", { value: " + JsonOut::quoted(value) +
               ", configurable: true, enumerable: true, writable: true });";
    };
    const std::string source = define("userAgent", agent) + define("platform", platform);
    if (!source.empty()) {
        Host::NewDocumentScript s;
        s.id = kId;
        s.source = source;
        s.conn = c->conn;
        s.session = c->session;
        s.target = page;
        h.newDocumentScripts.push_back(s);
        for (const Frame& f : h.frames())
            if (f.target == page) h.tellAgent(f.comp, "runScript", source, "<user agent>");
    }
    h.reply(c);
}

// These are asked for with the value that changes nothing, which bro can
// grant, and refused with any other.
void acceptOnly(Host& h, const char* method, const char* param, std::function<bool(const JsonValue&)> nothing,
                const char* why) {
    h.on(method, [param, nothing = std::move(nothing), why](Host& h, const CallPtr& c) {
        if (c->has(param) && !nothing(c->param(param))) return h.fail(c, kServerError, why);
        h.reply(c);
    });
}

void highlight(Host& h, const CallPtr& c) {
    dom::Element* el = h.elementOf(c);
    if (!el) return h.fail(c, kServerError, "Could not find node with given id");
    h.engine().inspector().setHighlight(el);
    h.engine().requestPresent();
    h.reply(c);
}

// The containers of `kind` ("grid", "flex") a panel's badges are on for: a
// list of { nodeId } in `list`.
void showLayouts(Host& h, const CallPtr& c, const std::string& kind, const char* list) {
    std::vector<dom::Element*> containers;
    for (const JsonValue& v : c->param(list).array) {
        if (!v.get("nodeId").isNumber()) return h.fail(c, kInvalidParams, "Invalid parameters: nodeId is a number");
        auto one = std::make_shared<Call>();
        one->conn = c->conn;
        one->session = c->session;
        one->text = "{\"params\":{\"nodeId\":" + number(v.get("nodeId").number) + "}}";
        std::string error;
        JsonValue message;
        if (util::parseJson(one->text, message, &error)) one->params = message.get("params");
        dom::Element* el = h.elementOf(one);
        if (!el) return h.fail(c, kServerError, "Could not find node with given id");
        containers.push_back(el);
    }
    h.engine().inspector().setLayoutOverlays(kind, containers);
    h.engine().requestPresent();
    h.reply(c);
}

// The language of everything bro formats: one for the whole process, so for
// every page of it.
void setLocale(Host& h, const CallPtr& c) {
    std::string tag = c->str("locale");
    std::replace(tag.begin(), tag.end(), '_', '-');  // ICU's way of writing one
    const auto letter = [](char ch) { return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z'); };
    const size_t first = std::min(tag.find('-'), tag.size());
    bool valid = tag.empty() || (first >= 2 && first <= 3 && std::all_of(tag.begin(), tag.begin() + static_cast<std::ptrdiff_t>(first), letter));
    for (const char ch : tag) valid = valid && (letter(ch) || ch == '-' || (ch >= '0' && ch <= '9'));
    if (!valid) return h.fail(c, kServerError, "Invalid locale name");
    engine::overrideLanguage(tag);
    h.engine().applyLocale(/*announce=*/true);
    g_locale = !tag.empty();
    h.reply(c);
}

void hideHighlight(Host& h, const CallPtr& c) {
    h.engine().inspector().setHighlight(nullptr);
    h.engine().requestPresent();
    h.reply(c);
}

}  // namespace

// After setMedia, and on a document that has just been made (which starts
// with the viewer's own preferences).
void applyMediaEmulation(Host& h) {
    if (!h.hasEngine()) return;
    engine::Engine& e = h.engine();
    if (e.document()) applyTo(h, *e.document());
    for (const auto& d : e.iframes().docs())
        if (d && d->document) applyTo(h, *d->document);
    for (const auto& w : e.windowHosts().all())
        if (w && w->document) applyTo(h, *w->document);
    e.deliverMediaQueryChangesAllRealms();
    e.requestPresent();
}

void resetEmulation(Host& h) {
    if (!h.hasEngine()) return;
    clearMetrics(h);
    for (WindowPage& w : h.windows()) clearWindowMetrics(h, w);
    h.engine().inspector().setHighlight(nullptr);
    for (const char* kind : {"grid", "flex"}) h.engine().inspector().setLayoutOverlays(kind, {});
    if (g_locale) {
        g_locale = false;
        engine::overrideLanguage({});
        h.engine().applyLocale(/*announce=*/true);
    }
    if (g_media.empty()) return;
    g_media.clear();
    h.engine().applyColorScheme();
    h.engine().applyViewerPrefs();
    applyMediaEmulation(h);
}

void emulationForget(const std::string& page) { g_media.erase(page); }

void registerEmulationMethods(Host& h) {
    h.on("Emulation.setDeviceMetricsOverride", setMetrics);
    h.on("Emulation.clearDeviceMetricsOverride", [](Host& h, const CallPtr& c) {
        if (WindowPage* own = h.windowOf(c)) {
            clearWindowMetrics(h, *own);
            settleWindows(h);
        } else {
            clearMetrics(h);
        }
        h.reply(c);
    });
    h.on("Emulation.setEmulatedMedia", setMedia);
    for (const char* name : {"Emulation.setUserAgentOverride", "Network.setUserAgentOverride"}) h.on(name, setUserAgent);
    const auto empty = [](const JsonValue& v) { return v.isString() && v.string.empty(); };
    acceptOnly(h, "Emulation.setCPUThrottlingRate", "rate",
               [](const JsonValue& v) { return v.isNumber() && v.number == 1; }, "bro cannot slow the page down");
    acceptOnly(h, "Emulation.setScriptExecutionDisabled", "value",
               [](const JsonValue& v) { return !v.boolean; }, "bro cannot run a page without its scripts");
    acceptOnly(h, "Emulation.setEmulatedVisionDeficiency", "type",
               [](const JsonValue& v) { return v.isString() && v.string == "none"; },
               "bro does not emulate vision deficiencies");
    acceptOnly(h, "Emulation.setTimezoneOverride", "timezoneId", empty, "bro does not override the time zone");
    h.on("Emulation.setLocaleOverride", setLocale);
    // Touch goes in whether or not the page was told of it, focus is what the
    // window has, and there is no other thread to hold a page's scripts on.
    h.accept({"Emulation.setTouchEmulationEnabled", "Emulation.setFocusEmulationEnabled",
              "Emulation.setEmitTouchEventsForMouse", "Emulation.setDefaultBackgroundColorOverride",
              "Emulation.setAutoDarkModeOverride"});

    for (const char* name : {"Overlay.enable", "Overlay.disable"}) h.accept({name});
    h.accept({"Overlay.setInspectMode", "Overlay.setShowViewportSizeOnResize", "Overlay.setPausedInDebuggerMessage"});
    h.on("Overlay.setShowGridOverlays",
         [](Host& h, const CallPtr& c) { showLayouts(h, c, "grid", "gridNodeHighlightConfigs"); });
    h.on("Overlay.setShowFlexOverlays",
         [](Host& h, const CallPtr& c) { showLayouts(h, c, "flex", "flexNodeHighlightConfigs"); });
    h.on("Overlay.highlightNode", highlight);
    h.on("DOM.highlightNode", highlight);
    h.on("Overlay.hideHighlight", hideHighlight);
    h.on("DOM.hideHighlight", hideHighlight);
}

}  // namespace bro::cdp
