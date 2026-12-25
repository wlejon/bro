// Page: the frame tree, lifecycle events, navigating within the app,
// new-document scripts and isolated worlds.

#include "cdp/cdp_host.h"

#include "dom/document.h"
#include "engine/engine.h"
#include "engine/iframe.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_document_write.h"
#include "platform/window.h"
#include "util/asset_path.h"
#include "util/string_utils.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

namespace bro::cdp {

namespace {

std::string frameTree(Host& h, const Frame& f, bool resources) {
    std::string children;
    for (const Frame& c : h.frames()) {
        if (c.parent != f.id) continue;
        children += (children.empty() ? "" : ",") + frameTree(h, c, resources);
    }
    std::string out = "{\"frame\":" + h.frameJson(f);
    if (!children.empty()) out += ",\"childFrames\":[" + children + "]";
    if (resources) out += ",\"resources\":[]";
    return out + "}";
}

void getFrameTree(Host& h, const CallPtr& c) {
    if (h.frames().empty()) return h.fail(c, kServerError, "There is no page");
    h.reply(c, "{\"frameTree\":" + frameTree(h, h.frames().front(), c->method == "Page.getResourceTree") + "}");
}

std::string withoutHash(const std::string& url) { return url.substr(0, url.find('#')); }

// A page of the app: a URL of its own, or a path, taken against where the
// page is.
void navigate(Host& h, const CallPtr& c) {
    engine::Engine& e = h.engine();
    const std::string frameId = c->str("frameId", h.pageTarget());
    Frame* f = h.frameById(frameId);
    if (!f) return h.fail(c, kInvalidParams, "No frame with given id found");
    std::string url = c->str("url");
    const auto refuse = [&](const char* why) {
        h.reply(c, object([&](JsonOut& j) { j.key("frameId").string(frameId).key("errorText").string(why); }));
    };
    if (url.empty()) return h.fail(c, kInvalidParams, "Cannot navigate to invalid URL");
    // The engine would open these in the system's browser.
    if (url.rfind("http:", 0) == 0 || url.rfind("https:", 0) == 0) return refuse("net::ERR_BLOCKED_BY_CLIENT");
    std::error_code ec;
    if (const std::string file = util::pathForFileUrl(url); !file.empty()) {
        if (!std::filesystem::exists(std::filesystem::path(std::u8string(file.begin(), file.end())), ec))
            return refuse("net::ERR_FILE_NOT_FOUND");
        // What the app may do is granted to its folder: a page outside it is
        // another app's.
        const std::string own = e.appUrlForPath(file);
        if (own.empty()) return refuse("net::ERR_ACCESS_DENIED");
        const size_t rest = url.find_first_of("?#");
        url = own + (rest == std::string::npos ? std::string() : url.substr(rest));
    }
    const std::string path = e.pathForAppUrl(url);
    if (path.empty() || !std::filesystem::exists(std::filesystem::path(std::u8string(path.begin(), path.end())), ec))
        return refuse("net::ERR_FILE_NOT_FOUND");

    dom::Document* doc = bronze_host::compartmentDocument(f->comp);
    if (!doc) return refuse("net::ERR_ABORTED");
    if (url.find('#') != std::string::npos && withoutHash(url) == withoutHash(f->url)) {
        // The same document: no load, and no loaderId in the answer.
        h.tellAgent(f->comp, "runScript", "location.hash = " + JsonOut::quoted(url.substr(url.find('#'))), "<navigate>");
        return h.reply(c, "{\"frameId\":" + JsonOut::quoted(frameId) + "}");
    }
    const std::string loader = h.nextLoader(*f);  // before: `f` may move once it loads
    const bool page = f->comp == 0;
    if (!e.navigateDocument(doc, url)) return refuse("net::ERR_ABORTED");
    if (page) h.pageLeaving();
    h.reply(c, object([&](JsonOut& j) { j.key("frameId").string(frameId).key("loaderId").string(loader); }));
}

void addScript(Host& h, const CallPtr& c) {
    Host::NewDocumentScript s;
    s.id = std::to_string(h.nextScriptId++);
    s.source = c->str("source", c->str("scriptSource"));
    s.world = c->str("worldName");
    s.conn = c->conn;
    s.session = c->session;
    h.newDocumentScripts.push_back(s);
    if (!s.world.empty()) {
        std::vector<uint64_t> comps;
        for (const Frame& f : h.frames()) comps.push_back(f.comp);
        for (uint64_t comp : comps) h.addContext(comp, s.world);
    }
    if (c->flag("runImmediately") && !s.source.empty())
        for (const Frame& f : h.frames()) h.tellAgent(f.comp, "runScript", s.source, "<new document script>");
    h.reply(c, "{\"identifier\":" + JsonOut::quoted(s.id) + "}");
}

void getLayoutMetrics(Host& h, const CallPtr& c) {
    engine::Engine& e = h.engine();
    if (e.document()) e.flushLayoutForRead(e.document());
    const int w = e.contentWidth(), t = e.contentHeight();
    const double y = e.viewportScrollY(), page = e.viewportMaxScrollY() + t;
    const auto layout = [&](JsonOut& j) {
        j.beginObject().key("pageX").integer(0).key("pageY").raw(number(y));
        j.key("clientWidth").integer(w).key("clientHeight").integer(t).endObject();
    };
    const auto visual = [&](JsonOut& j) {
        j.beginObject().key("offsetX").integer(0).key("offsetY").integer(0).key("pageX").integer(0);
        j.key("pageY").raw(number(y)).key("clientWidth").integer(w).key("clientHeight").integer(t);
        j.key("scale").integer(1).key("zoom").integer(1).endObject();
    };
    const auto content = [&](JsonOut& j) {
        j.beginObject().key("x").integer(0).key("y").integer(0).key("width").integer(w);
        j.key("height").raw(number(page)).endObject();
    };
    h.reply(c, object([&](JsonOut& j) {
        layout(j.key("layoutViewport"));
        visual(j.key("visualViewport"));
        content(j.key("contentSize"));
        layout(j.key("cssLayoutViewport"));
        visual(j.key("cssVisualViewport"));
        content(j.key("cssContentSize"));
    }));
}

// What a document's or a loaded file's text is.
void getResourceContent(Host& h, const CallPtr& c) {
    const std::string path = h.engine().pathForAppUrl(c->str("url"));
    std::ifstream in(std::filesystem::path(std::u8string(path.begin(), path.end())), std::ios::binary);
    if (path.empty() || !in) return h.fail(c, kServerError, "No resource with given URL found");
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const std::string mime = mimeOf(path);
    const bool text = mime.rfind("text/", 0) == 0 || mime == "application/json" || mime == "image/svg+xml";
    h.reply(c, object([&](JsonOut& j) {
        j.key("content").string(text ? bytes
                                     : util::base64Encode(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()));
        j.key("base64Encoded").boolean(!text);
    }));
}

}  // namespace

void registerPageMethods(Host& h) {
    h.on("Page.enable", [](Host& h, const CallPtr& c) {
        h.sessionOf(c)->domains.insert("Page");
        h.reply(c);
    });
    h.on("Page.disable", [](Host& h, const CallPtr& c) {
        h.sessionOf(c)->domains.erase("Page");
        h.reply(c);
    });
    h.accept({"Page.setBypassCSP", "Page.setAdBlockingEnabled",
              "Page.setFontFamilies", "Page.stopLoading", "Page.setPrerenderingAllowed",
              "Security.enable", "Security.disable", "Security.setIgnoreCertificateErrors",
              "Inspector.enable", "Inspector.disable", "ServiceWorker.enable", "ServiceWorker.disable"});
    h.on("Page.getFrameTree", getFrameTree);
    h.on("Page.getResourceTree", getFrameTree);
    h.on("Page.setLifecycleEventsEnabled", [](Host& h, const CallPtr& c) {
        Session* s = h.sessionOf(c);
        const bool was = s->lifecycle;
        s->lifecycle = c->flag("enabled");
        h.reply(c);
        if (s->lifecycle && !was) h.replayLifecycle(*s);
    });
    h.on("Page.navigate", navigate);
    h.on("Page.reload", [](Host& h, const CallPtr& c) {
        h.engine().requestAppReload();
        h.pageLeaving();
        h.reply(c);
    });
    h.on("Page.setDocumentContent", [](Host& h, const CallPtr& c) {
        const Frame* f = h.frameById(c->str("frameId"));
        dom::Document* doc = f ? bronze_host::compartmentDocument(f->comp) : nullptr;
        if (!doc) return h.fail(c, kInvalidParams, "No frame for given id found");
        {
            const bronze_host::CompartmentScope realm(doc);
            bronze_host::rewriteDocument(doc, c->str("html"));
        }
        h.reply(c);
    });
    h.on("Page.bringToFront", [](Host& h, const CallPtr& c) {
        if (platform::Window* w = h.engine().window()) w->raise();
        h.reply(c);
    });
    h.on("Page.addScriptToEvaluateOnNewDocument", addScript);
    h.on("Page.addScriptToEvaluateOnLoad", addScript);
    h.on("Page.removeScriptToEvaluateOnNewDocument", [](Host& h, const CallPtr& c) {
        const std::string id = c->str("identifier");
        if (std::erase_if(h.newDocumentScripts, [&](const auto& s) { return s.id == id; }) == 0)
            return h.fail(c, kInvalidParams, "Script not found");
        h.reply(c);
    });
    // Another name for the frame's realm: there is no second global object.
    h.on("Page.createIsolatedWorld", [](Host& h, const CallPtr& c) {
        const Frame* f = h.frameById(c->str("frameId"));
        if (!f) return h.fail(c, kInvalidParams, "No frame for given id found");
        const std::string name = c->str("worldName");
        const int id = h.addContext(f->comp, name.empty() ? "isolated" : name);
        h.reply(c, "{\"executionContextId\":" + std::to_string(id) + "}");
    });
    h.on("Page.getLayoutMetrics", getLayoutMetrics);
    h.on("Page.getResourceContent", getResourceContent);
    h.on("Page.getNavigationHistory", [](Host& h, const CallPtr& c) {
        const std::string url = h.frames().empty() ? std::string("bro://app/") : h.frames().front().url;
        const std::string title = h.engine().document() ? h.engine().document()->title() : std::string();
        h.reply(c, object([&](JsonOut& j) {
            j.key("currentIndex").integer(0).key("entries").beginArray().beginObject();
            j.key("id").integer(1).key("url").string(url).key("userTypedURL").string(url).key("title").string(title);
            j.key("transitionType").string("typed").endObject().endArray();
        }));
    });
}

}  // namespace bro::cdp
