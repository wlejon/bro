// Pages beside the app's: each secondary window, opened by a client
// (Target.createTarget) or by the app (window.open), is a target of its own
// with its frames, contexts and sessions. The engine makes and drops their
// documents between frames, so what a client asks for is answered once it is
// there.

#include "cdp/cdp_host.h"

#include "bronze_host/host_compartment.h"
#include "dom/document.h"
#include "engine/engine.h"
#include "engine/window_host.h"

#include <algorithm>

namespace bro::cdp {

namespace {

void createTarget(Host& h, const CallPtr& c) {
    engine::Engine& e = h.engine();
    std::string url = c->str("url"), context = c->str("browserContextId");
    engine::WindowHostOptions options;
    if (context == h.browserContext()) context.clear();
    if (!context.empty()) {
        const std::string* folder = contextFolder(context);
        if (!folder) return h.fail(c, kInvalidParams, "Failed to find browser context with id " + context);
        options.storageFolder = *folder;
    }
    if (url.empty()) url = "about:blank";
    if (const char* why = windowPageUrl(h, url))
        return h.fail(c, kServerError, std::string("bro opens pages of the app only: ") + why);
    if (url.rfind("about:blank", 0) == 0) {
        options.src = "about:blank";
    } else if (url.rfind("data:", 0) == 0) {
        options.src = url;
        options.dataPages = true;
    } else {
        const size_t rest = url.find_first_of("?#");
        options.src = e.pathForAppUrl(url) + (rest == std::string::npos ? std::string() : url.substr(rest));
    }
    const auto size = [&](const char* name, int fallback) {
        const double v = c->num(name, fallback);
        return v >= 1 && v <= 16384 ? static_cast<int>(v) : fallback;
    };
    options.width = size("width", options.width);
    options.height = size("height", options.height);
    options.provided.width = options.provided.height = true;

    const uint64_t window = e.windowHosts().open(options);
    if (window == 0) return h.fail(c, kServerError, "bro has no window to open another beside");
    WindowPage w;
    w.id = Host::newId();
    w.tab = Host::newId();
    w.window = window;
    w.context = context;
    w.asked = c;
    h.windows().push_back(std::move(w));
    settleWindows(h);
}

}  // namespace

void Host::windowReady(const bronze_host::Compartment& c) {
    WindowPage* w = nullptr;
    for (WindowPage& o : windows_)
        if (o.window == c.windowHostId) w = &o;
    if (!w) {
        windows_.emplace_back();
        w = &windows_.back();
        w->id = newId();
        w->tab = newId();
        w->window = c.windowHostId;
    }
    const bool fresh = w->comp == 0;
    w->comp = c.id;
    w->url = c.document && !c.document->url().empty() ? c.document->url() : std::string("about:blank");
    w->title = c.document ? c.document->title() : std::string();
    const WindowPage now = *w;  // an attach below may open another
    if (fresh) windowAnnounce(now);
    else targetChanged(now.id);
}

void Host::pollWindows() {
    if (!engine_) return;
    std::vector<std::string> gone;
    for (const WindowPage& w : windows_)
        if (!engine_->windowHosts().byId(w.window)) gone.push_back(w.id);
    for (const std::string& id : gone) windowForget(id);
    sweepContexts(*this);
}

void registerWindowMethods(Host& h) { h.on("Target.createTarget", createTarget); }

}  // namespace bro::cdp
