// URL-valued reflected attributes and HTMLHyperlinkElementUtils.
//
// `a.href`, `area.href`, `link.href`, `img.src`, a media element's `src` read
// as the attribute resolved against the element's document's base URL (HTML
// §2.6.1 "reflect" for USVString URL attributes; `base.href` against the
// document's own URL), "" without the attribute, the attribute itself when
// it does not resolve. An <a> or <area> also has the URL's parts —
// `protocol`, `username`, `password`, `host`, `hostname`, `port`,
// `pathname`, `search`, `hash`, `origin` — readable and writable (a write
// rewrites href), the parts parsed by the realm's URL class.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_url_reflect.h"
#include "bronze_host/host_values.h"

#include "dom/document.h"
#include "dom/element.h"
#include "util/remote_asset.h"

#include <cctype>
#include <span>
#include <string>

namespace bro::bronze_host {

namespace {

std::string lowerTag(const dom::Element* el) {
    std::string t = el->tagName();
    for (char& c : t) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t;
}

// A URL object for `href` (the realm's URL class), or undefined when it does
// not parse.
Value urlObject(const std::string& href, const std::string& base = {}) {
    ev::GlobalValue ctor = ev::globalValue("URL");
    if (!ctor.found || !ev::isFunction(ctor.value)) return ev::undefined();
    const ev::Persistent ctorP(ctor.value);
    const ev::Persistent arg(ev::fromUtf8(href));
    const ev::Persistent baseArg(ev::fromUtf8(base));
    const Value a[2] = {arg.get(), baseArg.get()};
    ev::CallResult r = ev::construct(ctorP.get(), std::span<const Value>(a, base.empty() ? 1 : 2));
    return r.thrown ? ev::undefined() : r.value;
}

// Whether `s` begins with a URL scheme. A drive letter ("D:/app") is a path,
// which an app's own document may be named by.
bool hasUrlScheme(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && (std::isalnum(static_cast<unsigned char>(s[i])) || s[i] == '+' || s[i] == '-' || s[i] == '.')) ++i;
    return i > 1 && i < s.size() && s[i] == ':';
}

std::string againstBase(const std::string& base, const std::string& text) {
    // "C:/x.png" is a path, not a URL of the scheme "c", which would be
    // spelled in lower case and with its spaces escaped.
    if (text.size() > 2 && std::isalpha(static_cast<unsigned char>(text[0])) && text[1] == ':' &&
        (text[2] == '/' || text[2] == '\\'))
        return text;
    if (!hasUrlScheme(base)) return util::resolveUrl(base, text);
    const ev::Persistent url(urlObject(text, base));
    return ev::isObject(url.get()) ? ev::toUtf8(ev::getProperty(url.get(), "href")) : text;
}

constexpr const char* kParts[] = {"protocol", "username", "password", "host", "hostname",
                                  "port", "pathname", "search", "hash", "origin"};

// The attribute a link's URL is in.
const char* linkAttr(const dom::Element* el) {
    const bool old = el->ns() == dom::Element::Namespace::SVG && !el->hasAttribute("href") && el->hasAttribute("xlink:href");
    return old ? "xlink:href" : "href";
}

}  // namespace

std::string reflectedUrl(const dom::Element* el, const char* attr) {
    if (!el) return {};
    dom::Document* doc = el->document();
    // A <base> resolves against the document's own URL, and without an href
    // is that URL.
    const bool isBase = lowerTag(el) == "base";
    if (!el->hasAttribute(attr)) return isBase ? documentUrl(doc) : std::string();
    return againstBase(isBase ? documentUrl(doc) : documentBaseUrl(doc), el->getAttribute(attr));
}

std::string resolvedUrl(const dom::Element* el, const std::string& text) {
    if (!el || text.empty()) return {};
    return againstBase(documentBaseUrl(el->document()), text);
}

void decorateHyperlinkProto(ObjectBuilder& b) {
    decorateUrlParts(b);
    b.def("toString", 0, [](Value self, std::span<const Value>) -> Value {
        HostNodeState* st = hostNodeStateOfValue(self);
        const std::string tag = st && st->el ? lowerTag(st->el) : std::string();
        if (tag != "a" && tag != "area") return ev::throwTypeError("Illegal invocation");
        return ev::fromUtf8(reflectedUrl(st->el, "href"));
    });
}

void decorateUrlParts(ObjectBuilder& b) {
    for (const char* part : kParts) {
        const std::string name = part;
        b.accessor(
            part,
            [name](Value self, std::span<const Value>) -> Value {
                HostNodeState* st = hostNodeStateOfValue(self);
                if (!st || !st->el) return ev::undefined();
                const std::string href = reflectedUrl(st->el, linkAttr(st->el));
                if (href.empty()) return ev::fromUtf8(name == "origin" ? "null" : "");
                const ev::Persistent url(urlObject(href));
                if (!ev::isObject(url.get())) return ev::fromUtf8(name == "origin" ? "null" : "");
                return ev::getProperty(url.get(), name.c_str());
            },
            [name](Value self, std::span<const Value> a) -> Value {
                const ev::Persistent receiver(self);
                const ev::Persistent value(argAt(a, 0));
                HostNodeState* st = hostNodeStateOfValue(receiver.get());
                if (!st || !st->el || name == "origin") return ev::undefined();
                const ev::Persistent url(urlObject(reflectedUrl(st->el, linkAttr(st->el))));
                if (!ev::isObject(url.get())) return ev::undefined();
                // Through Reflect.set, so URL's own setter runs (a host
                // setProperty would define a data property instead).
                ev::GlobalValue reflect = ev::globalValue("Reflect");
                if (!reflect.found) return ev::undefined();
                const ev::Persistent reflectP(reflect.value);
                const ev::Persistent set(ev::getProperty(reflectP.get(), "set"));
                const ev::Persistent key(ev::fromUtf8(name));
                Value args[3] = {url.get(), key.get(), value.get()};
                ev::call(set.get(), reflectP.get(), std::span<const Value>(args, 3));
                const std::string href = ev::toUtf8(ev::getProperty(url.get(), "href"));
                if (HostNodeState* again = hostNodeStateOfValue(receiver.get()); again && again->el) {
                    again->el->setAttribute(linkAttr(again->el), href);
                }
                return ev::undefined();
            });
    }
}

}  // namespace bro::bronze_host
