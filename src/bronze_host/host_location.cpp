// `location`: the document's URL (dom::Document::url, a `bro://app/` URL of
// the app folder's page) read and written through the web's object. Each realm
// has its own, and every member answers for that realm's document whichever
// realm calls it (compartmentDocument): `frame.contentWindow.location` is the
// frame's.
//
// Its URL members read the document's URL; writing them, assign() and
// replace() navigate (host_history.cpp): to a fragment of the same page in
// place, to another page of the app through the engine
// (Engine::navigateDocument, which loads it in the document's place), to an
// http(s) page in the system browser.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_history.h"
#include "bronze_host/host_navigation.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_web_globals.h"
#include "bronze_host/host_window_open.h"

#include "dom/document.h"
#include "engine/engine.h"
#include "util/object_url.h"
#include "util/remote_asset.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

std::string documentUrl(dom::Document* doc) {
    if (doc && !doc->url().empty()) return doc->url();
    return std::string(kAppOrigin) + "/";
}

namespace {

struct UrlParts {
    std::string protocol, host, pathname, search, hash;
    // A blob:, about:blank or about:srcdoc page (a frame's or window's), which
    // has no host and is of the app's origin.
    bool opaque = false;

    std::string origin() const { return opaque ? std::string(kAppOrigin) : protocol + "//" + host; }
    std::string href() const { return protocol + (opaque ? "" : "//") + host + pathname + search + hash; }
};

UrlParts splitUrl(const std::string& url) {
    UrlParts u;
    size_t pos = 0;
    u.opaque = util::isObjectURL(url) || hasNoAddress(url);
    const size_t scheme = u.opaque ? std::string::npos : url.find("://");
    if (u.opaque) {
        pos = url.find(':') + 1;
        u.protocol = url.substr(0, pos);
    } else if (scheme != std::string::npos) {
        u.protocol = url.substr(0, scheme + 1);
        pos = scheme + 3;
        const size_t pathStart = url.find_first_of("/?#", pos);
        u.host = url.substr(pos, pathStart == std::string::npos ? std::string::npos : pathStart - pos);
        pos = pathStart == std::string::npos ? url.size() : pathStart;
    }
    const size_t hashAt = url.find('#', pos);
    const size_t searchAt = url.find('?', pos);
    const size_t pathEnd = std::min(hashAt, searchAt);
    u.pathname = url.substr(pos, pathEnd == std::string::npos ? std::string::npos : pathEnd - pos);
    if (u.pathname.empty()) u.pathname = "/";
    if (searchAt != std::string::npos && searchAt < hashAt) {
        u.search = url.substr(searchAt, hashAt == std::string::npos ? std::string::npos : hashAt - searchAt);
    }
    if (hashAt != std::string::npos) u.hash = url.substr(hashAt);
    // An empty query or fragment reads as "", as the URL standard's getters do.
    if (u.search == "?") u.search.clear();
    if (u.hash == "#") u.hash.clear();
    return u;
}

Value navigate(dom::Document* doc, const std::string& href, bool replace) {
    navigateDocumentTo(doc, href, replace);
    return ev::undefined();
}

// The URL `href` with one part replaced: what the location setters navigate to.
std::string withPart(const std::string& href, const char* part, std::string value) {
    UrlParts u = splitUrl(href);
    const std::string p = part;
    if (p == "hash") {
        if (!value.empty() && value[0] == '#') value.erase(0, 1);
        u.hash = "#" + value;
    } else if (p == "search") {
        if (!value.empty() && value[0] == '?') value.erase(0, 1);
        u.search = value.empty() ? std::string() : "?" + value;
    } else if (p == "pathname") {
        u.pathname = !value.empty() && value[0] == '/' ? value : "/" + value;
    }
    return u.href();
}

using PartOf = std::string (*)(const UrlParts&);

void urlAccessor(ObjectBuilder& b, uint64_t home, const char* name, PartOf part, const char* settable) {
    std::string setPart = settable ? settable : "";
    b.accessor(
        name,
        [home, part](Value, std::span<const Value>) -> Value {
            return ev::fromUtf8(part(splitUrl(documentUrl(compartmentDocument(home)))));
        },
        [home, setPart](Value, std::span<const Value> a) -> Value {
            if (setPart.empty()) return ev::undefined();
            dom::Document* doc = compartmentDocument(home);
            std::string value = ev::toUtf8(argAt(a, 0));
            if (setPart == "href") return navigate(doc, value, false);
            return navigate(doc, withPart(documentUrl(doc), setPart.c_str(), value), false);
        });
}

Value makeLocation(uint64_t home) {
    ObjectBuilder loc;
    urlAccessor(loc, home, "href", [](const UrlParts& u) { return u.href(); }, "href");
    urlAccessor(loc, home, "protocol", [](const UrlParts& u) { return u.protocol; }, nullptr);
    urlAccessor(loc, home, "host", [](const UrlParts& u) { return u.host; }, nullptr);
    urlAccessor(loc, home, "hostname", [](const UrlParts& u) { return u.host; }, nullptr);
    urlAccessor(loc, home, "port", [](const UrlParts&) { return std::string(); }, nullptr);
    urlAccessor(loc, home, "origin", [](const UrlParts& u) { return u.origin(); }, nullptr);
    urlAccessor(loc, home, "pathname", [](const UrlParts& u) { return u.pathname; }, "pathname");
    urlAccessor(loc, home, "search", [](const UrlParts& u) { return u.search; }, "search");
    urlAccessor(loc, home, "hash", [](const UrlParts& u) { return u.hash; }, "hash");
    loc.def("toString", 0, [home](Value, std::span<const Value>) -> Value {
        return ev::fromUtf8(documentUrl(compartmentDocument(home)));
    });
    loc.def("assign", 1, [home](Value, std::span<const Value> a) -> Value {
        return navigate(compartmentDocument(home), ev::toUtf8(argAt(a, 0)), false);
    });
    loc.def("replace", 1, [home](Value, std::span<const Value> a) -> Value {
        return navigate(compartmentDocument(home), ev::toUtf8(argAt(a, 0)), true);
    });
    loc.def("reload", 0, [home](Value, std::span<const Value>) -> Value {
        reloadFromScript(compartmentDocument(home));
        return ev::undefined();
    });
    return loc.get();
}

}  // namespace

std::string documentBaseUrl(dom::Document* doc) {
    std::string url = documentUrl(doc);
    if (!doc) return url;
    // An about: page's is that of the page its frame is in (HTML's fallback
    // base URL).
    if (hasNoAddress(url)) {
        engine::Engine* eng = hostEngine();
        engine::IframeDoc* frame = eng ? eng->iframes().forDocument(doc) : nullptr;
        if (dom::Element* el = frame ? frame->element.get() : nullptr) url = documentBaseUrl(el->document());
    }
    for (dom::Element* base : doc->querySelectorAll("base")) {
        if (base->hasAttribute("href")) return util::resolveUrl(url, base->getAttribute("href"));
    }
    return url;
}

void hostFollowHyperlink(dom::Element* anchor) {
    if (!anchor) return;
    dom::Document* doc = anchor->document();
    std::string href = anchor->getAttribute("href");
    // A javascript: URL is script, and bro runs no script out of a URL: a
    // `href="javascript:void(0)"` link does nothing, which is what it is
    // written to do.
    std::string scheme = href.substr(0, href.find(':') == std::string::npos ? 0 : href.find(':'));
    for (char& c : scheme) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (scheme == "javascript") return;
    const std::string url = util::resolveUrl(documentBaseUrl(doc), href);
    std::string target = anchor->getAttribute("target");
    for (char& c : target) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // A new browsing context (_blank, or a name): window.open's.
    if (!target.empty() && target != "_self" && target != "_parent" && target != "_top") {
        ev::Persistent urlV(ev::fromUtf8(url));
        ev::Persistent targetV(ev::fromUtf8(target));
        const Value args[2] = {urlV.get(), targetV.get()};
        handleWindowOpen(std::span<const Value>(args, 2));
        return;
    }
    navigateDocumentTo(doc, url, false, anchor);
}

void installLocationAndHistory(ObjectBuilder& window) {
    const uint64_t home = currentCompartmentId();
    openFrameHistory(*currentCompartment());
    // location is [LegacyUnforgeable, PutForwards=href]: an accessor whose
    // write navigates as `location.href = v` does.
    auto loc = makeDeferredPersistent(makeLocation(home));
    registerHostGlobalAccessor(
        "location", [loc](Value, std::span<const Value>) { return loc->get(); },
        [home](Value, std::span<const Value> a) {
            dom::Document* doc = compartmentDocument(home);
            return navigate(doc, ev::toUtf8(argAt(a, 0)), false);
        },
        /*configurable=*/false);
    registerHostGlobal("history", makeHistory(home), ev::GlobalKind::Readonly);
    // window.origin, [Replaceable]: the page's origin, serialized.
    defineReplaceableAttribute(window, "origin", [home](Value, std::span<const Value>) {
        return ev::fromUtf8(splitUrl(documentUrl(compartmentDocument(home))).origin());
    });
}

}  // namespace bro::bronze_host
