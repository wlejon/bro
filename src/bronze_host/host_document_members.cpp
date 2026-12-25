// What a document says of its page (HTML 3.1): documentElement, body, head,
// title and dir, the colours <body> had before CSS, lastModified, and the
// collections, each the same object at every read.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_reflect.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "api/fs_async.h"  // brokit::api::fileTimeToUnixMs

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node_handle.h"
#include "engine/engine.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

using Wanted = bool (*)(const dom::Element*);

void collect(dom::Element* at, Wanted wanted, std::vector<dom::Element*>& out) {
    if (wanted(at)) out.push_back(at);
    for (dom::Element* child : at->children()) collect(child, wanted, out);
}

Value setBody(dom::Document* doc, Value given) {
    dom::Element* el = hostElementOf(given);
    const bool none = ev::isNull(given) || ev::isUndefined(given);
    if (!none && (!el || el->ns() != dom::Element::Namespace::HTML))
        return ev::throwTypeError("document.body: the value is not an HTMLElement");
    if (!dom::isHtmlTag(el, "BODY") && !dom::isHtmlTag(el, "FRAMESET"))
        return ev::throwValue(
            hostMakeDomError("HierarchyRequestError", "document.body: the element is not a <body> or a <frameset>"));
    if (!doc) return ev::undefined();
    dom::Element* was = doc->body();
    if (el == was) return ev::undefined();
    dom::Element* root = doc->documentElement();
    if (!root) return ev::throwValue(hostMakeDomError("HierarchyRequestError", "document.body: the document has no root"));
    const dom::ElementHandle old(doc, was);
    hostInsertNode(root, el, was);
    if (dom::Element* still = old.get()) hostRemoveNode(still);
    return ev::undefined();
}

// "MM/DD/YYYY hh:mm:ss", local time: the page's file's, or now for a page no
// file was read for.
std::string lastModified(dom::Document* doc) {
    double ms = std::chrono::duration<double, std::milli>(std::chrono::system_clock::now().time_since_epoch()).count();
    const auto* engine = hostEngine();
    if (engine && doc && !isParsedDocument(doc)) {
        const std::string file = engine->pathForAppUrl(documentUrl(doc));
        std::error_code ec;
        const std::filesystem::path path(std::u8string(file.begin(), file.end()));
        if (!file.empty() && std::filesystem::is_regular_file(path, ec)) {
            const auto written = std::filesystem::last_write_time(path, ec);
            if (!ec) ms = brokit::api::fileTimeToUnixMs(written);
        }
    }
    const auto at = static_cast<std::time_t>(std::floor(ms / 1000.0));
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &at);
#else
    localtime_r(&at, &t);
#endif
    char out[64];
    std::snprintf(out, sizeof out, "%02d/%02d/%04d %02d:%02d:%02d", t.tm_mon + 1, t.tm_mday, t.tm_year + 1900,
                  t.tm_hour, t.tm_min, t.tm_sec);
    return out;
}

dom::Element* htmlRoot(dom::Document* doc) {
    dom::Element* root = doc ? doc->documentElement() : nullptr;
    return dom::isHtmlTag(root, "HTML") ? root : nullptr;
}

}  // namespace

void decorateDocumentMembers(ObjectBuilder& b, dom::Document* fixed) {
    const auto element = [&b, fixed](const char* name, dom::Element* (dom::Document::*get)() const) {
        b.accessor(name,
                   [get, fixed](Value, std::span<const Value>) -> Value {
                       dom::Document* doc = documentFor(fixed);
                       return doc ? hostElementValue((doc->*get)()) : ev::null();
                   },
                   nullptr);
    };
    element("documentElement", &dom::Document::documentElement);
    element("head", &dom::Document::head);
    // The element whose scrollTop/scrollLeft scroll the viewport: in a
    // standards-mode document (compatMode is always CSS1Compat) that is the
    // root element (CSSOM View), whose scroll offsets bro maps to the
    // viewport's (host_element_geometry.cpp).
    element("scrollingElement", &dom::Document::documentElement);
    b.accessor("body",
               [fixed](Value, std::span<const Value>) -> Value {
                   dom::Document* doc = documentFor(fixed);
                   return doc ? hostElementValue(doc->body()) : ev::null();
               },
               [fixed](Value, std::span<const Value> a) -> Value { return setBody(documentFor(fixed), argAt(a, 0)); });

    // One object for the names given, made at the first read.
    const auto list = [&b, fixed](std::initializer_list<const char*> names,
                                  std::function<void(dom::Element*, std::vector<dom::Element*>&)> fill) {
        auto made = std::make_shared<ev::Persistent>();
        for (const char* name : names) {
            b.accessor(name,
                       [made, fill, fixed](Value, std::span<const Value>) -> Value {
                           if (!ev::isObject(made->get()))
                               made->set(makeLiveCollection([fill, fixed]() {
                                   std::vector<dom::Element*> out;
                                   dom::Document* doc = documentFor(fixed);
                                   if (doc && doc->documentElement()) fill(doc->documentElement(), out);
                                   return out;
                               }));
                           return made->get();
                       },
                       nullptr);
        }
    };
    const auto all = [&list](std::initializer_list<const char*> names, Wanted wanted) {
        list(names, [wanted](dom::Element* root, std::vector<dom::Element*>& out) { collect(root, wanted, out); });
    };
    list({"children"}, [](dom::Element* root, std::vector<dom::Element*>& out) { out.push_back(root); });
    all({"forms"}, [](const dom::Element* e) { return dom::isHtmlTag(e, "FORM"); });
    all({"images"}, [](const dom::Element* e) { return dom::isHtmlTag(e, "IMG"); });
    all({"embeds", "plugins"}, [](const dom::Element* e) { return dom::isHtmlTag(e, "EMBED"); });
    all({"scripts"}, [](const dom::Element* e) { return dom::isHtmlTag(e, "SCRIPT"); });
    all({"links"}, [](const dom::Element* e) {
        return (dom::isHtmlTag(e, "A") || dom::isHtmlTag(e, "AREA")) && e->hasAttribute("href");
    });
    all({"anchors"}, [](const dom::Element* e) { return dom::isHtmlTag(e, "A") && e->hasAttribute("name"); });
    list({"applets"}, [](dom::Element*, std::vector<dom::Element*>&) {});

    b.accessor("title",
               [fixed](Value, std::span<const Value>) -> Value {
                   dom::Document* doc = documentFor(fixed);
                   return ev::fromUtf8(doc ? doc->title() : std::string());
               },
               [fixed](Value, std::span<const Value> a) -> Value {
                   const std::string title = hostDomString(argAt(a, 0));
                   if (dom::Document* doc = documentFor(fixed)) doc->setTitle(title);
                   return ev::undefined();
               });
    b.accessor("dir",
               [fixed](Value, std::span<const Value>) -> Value {
                   const dom::Element* root = htmlRoot(documentFor(fixed));
                   std::string dir = root ? root->getAttribute("dir") : std::string();
                   for (char& c : dir)
                       if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                   return ev::fromUtf8(dir == "ltr" || dir == "rtl" || dir == "auto" ? dir : std::string());
               },
               [fixed](Value, std::span<const Value> a) -> Value {
                   const std::string dir = hostDomString(argAt(a, 0));
                   if (dom::Element* root = htmlRoot(documentFor(fixed))) writeReflected(root, "dir", dir);
                   return ev::undefined();
               });
    static constexpr struct { const char* idl; const char* attr; } kColors[] = {
        {"fgColor", "text"}, {"bgColor", "bgcolor"}, {"linkColor", "link"}, {"vlinkColor", "vlink"}, {"alinkColor", "alink"},
    };
    for (const auto& color : kColors) {
        const char* attr = color.attr;
        b.accessor(color.idl,
                   [fixed, attr](Value, std::span<const Value>) -> Value {
                       dom::Document* doc = documentFor(fixed);
                       const dom::Element* body = doc ? doc->body() : nullptr;
                       return ev::fromUtf8(body ? std::string(body->getAttribute(attr)) : std::string());
                   },
                   [fixed, attr](Value, std::span<const Value> a) -> Value {
                       const Value given = argAt(a, 0);
                       const std::string text = ev::isNull(given) ? std::string() : hostDomString(given);
                       dom::Document* doc = documentFor(fixed);
                       if (dom::Element* body = doc ? doc->body() : nullptr) writeReflected(body, attr, text);
                       return ev::undefined();
                   });
    }
    b.accessor("customElementRegistry",
               [fixed](Value, std::span<const Value>) -> Value {
                   const dom::Document* doc = documentFor(fixed);
                   return doc ? customRegistryValue(dom::registryOf(doc), doc) : ev::null();
               },
               nullptr);
    b.accessor("lastModified",
               [fixed](Value, std::span<const Value>) -> Value { return ev::fromUtf8(lastModified(documentFor(fixed))); },
               nullptr);
}

}  // namespace bro::bronze_host
