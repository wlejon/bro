// Emulation: the viewport, and what media queries are told. Overlay: a box
// drawn over an element, the inspector's own.

#include "cdp/cdp_host.h"

#include "dom/document.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "engine/iframe.h"
#include "engine/inspector.h"
#include "platform/window.h"

#include <functional>
#include <map>
#include <utility>

namespace bro::cdp {

namespace {

struct Emulated {
    bool viewport = false;       // overridden now
    int width = 0, height = 0;   // what it was before
    bool scaled = false;
    std::string mediaType;                        // "": the page's own
    std::map<std::string, std::string> features;  // prefers-*, forced-colors
} g_emulated;

void resize(engine::Engine& e, int w, int h) {
    if (e.displayMode() == engine::DisplayMode::Headless) return e.handleResize(w, h);
    if (platform::Window* win = e.window()) win->setWindowSize(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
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

std::string featureOf(const char* name) {
    const auto it = g_emulated.features.find(name);
    return it == g_emulated.features.end() ? std::string() : it->second;
}

void applyTo(engine::Engine& e, dom::Document& doc) {
    doc.setMediaType(g_emulated.mediaType.empty() ? "screen" : g_emulated.mediaType);
    if (const std::string v = featureOf("prefers-color-scheme"); v == "dark" || v == "light")
        doc.setMediaColorScheme(v);
    dom::ViewerPrefs prefs = e.viewerPrefs();
    if (const std::string v = featureOf("prefers-reduced-motion"); !v.empty()) prefs.reducedMotion = v == "reduce";
    if (const std::string v = featureOf("prefers-contrast"); !v.empty()) prefs.contrast = v;
    if (const std::string v = featureOf("forced-colors"); !v.empty()) prefs.forcedColors = v == "active";
    if (const std::string v = featureOf("prefers-reduced-transparency"); !v.empty())
        prefs.reducedTransparency = v == "reduce";
    doc.setViewerPrefs(prefs);
}

void setMedia(Host& h, const CallPtr& c) {
    static const char* const known[] = {"prefers-color-scheme", "prefers-reduced-motion", "prefers-contrast",
                                        "forced-colors", "prefers-reduced-transparency"};
    if (c->has("media")) {
        const std::string media = c->str("media");
        if (!media.empty() && media != "screen" && media != "print")
            return h.fail(c, kInvalidParams, "Unsupported media: " + media);
        g_emulated.mediaType = media;
    }
    if (c->has("features")) {
        g_emulated.features.clear();
        for (const JsonValue& f : c->param("features").array) {
            const std::string name = f.get("name").string, value = f.get("value").string;
            for (const char* k : known)
                if (name == k && !value.empty()) g_emulated.features[name] = value;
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
    std::erase_if(h.newDocumentScripts, [&](const auto& s) { return s.id == kId; });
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
        h.newDocumentScripts.push_back(s);
        for (const Frame& f : h.frames()) h.tellAgent(f.comp, "runScript", source, "<user agent>");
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
    if (e.document()) applyTo(e, *e.document());
    for (const auto& d : e.iframes().docs())
        if (d && d->document) applyTo(e, *d->document);
    e.deliverMediaQueryChangesAllRealms();
    e.requestPresent();
}

void resetEmulation(Host& h) {
    if (!h.hasEngine()) return;
    clearMetrics(h);
    h.engine().inspector().setHighlight(nullptr);
    if (g_emulated.mediaType.empty() && g_emulated.features.empty()) return;
    g_emulated.mediaType.clear();
    g_emulated.features.clear();
    h.engine().applyColorScheme();
    h.engine().applyViewerPrefs();
    applyMediaEmulation(h);
}

void registerEmulationMethods(Host& h) {
    h.on("Emulation.setDeviceMetricsOverride", setMetrics);
    h.on("Emulation.clearDeviceMetricsOverride", [](Host& h, const CallPtr& c) {
        clearMetrics(h);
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
    acceptOnly(h, "Emulation.setLocaleOverride", "locale", empty, "bro does not override the locale");
    // Touch goes in whether or not the page was told of it, focus is what the
    // window has, and there is no other thread to hold a page's scripts on.
    h.accept({"Emulation.setTouchEmulationEnabled", "Emulation.setFocusEmulationEnabled",
              "Emulation.setEmitTouchEventsForMouse", "Emulation.setDefaultBackgroundColorOverride",
              "Emulation.setAutoDarkModeOverride", "Emulation.clearGeolocationOverride"});

    for (const char* name : {"Overlay.enable", "Overlay.disable"}) h.accept({name});
    h.accept({"Overlay.setInspectMode", "Overlay.setShowViewportSizeOnResize", "Overlay.setPausedInDebuggerMessage"});
    h.on("Overlay.highlightNode", highlight);
    h.on("DOM.highlightNode", highlight);
    h.on("Overlay.hideHighlight", hideHighlight);
    h.on("DOM.hideHighlight", hideHighlight);
}

}  // namespace bro::cdp
