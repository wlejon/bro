#include "bronze_host/bronze_host.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_cookies.h"
#include "bronze_host/host_fullscreen.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_list_iteration.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/eval.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_document_write.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_qualified_name.h"
#include "bronze_host/host_range.h"
#include "bronze_host/host_selection.h"
#include "bronze_host/host_shadow_dom.h"
#include "bronze_host/host_matchmedia.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_web_animations.h"
#include "bronze_host/host_web_globals.h"

#include "engine/app_loader.h"
#include "engine/engine.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/event.h"
#include "embed/embed_events.h"
#include "platform/window.h"

#include "canvas/canvas_scene.h"
#include "layout/form_control.h"
#include "util/log.h"

#include <cctype>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#include "dom/node.h"
#include "dom/range.h"
#include "dom/shadow_root.h"

namespace bro::bronze_host {

void fireElementCloned(dom::Document* doc, dom::Element* src, dom::Element* clone) {
    if (!doc || !src || !clone) return;
    if (const CustomElementState* custom = customStateIfAny(src); custom && !custom->is.empty())
        customStateFor(clone).is = custom->is;

    auto* srcScene = static_cast<canvas::CanvasScene*>(src->canvasScene());
    if (srcScene) {
        int w = srcScene->width(), h = srcScene->height();
        if (w > 0 && h > 0) {
            auto pixels = srcScene->getImageData(0, 0, w, h);
            if (!pixels.empty()) {
                if (auto* eng = hostEngine()) {
                    auto* dstScene = eng->createCanvasContext(clone);
                    if (dstScene) {
                        dstScene->putImageData(pixels.data(), w, h, 0, 0);
                    }
                }
            }
        }
    }
}

// The document a `document` object acts on: the one it was made for, or, for
// the app's (made with none), whatever the engine is showing (a reload swaps
// it). Every compartment's `document` is its own object over its own
// document, so nothing here follows the running code.
dom::Document* documentFor(dom::Document* fixed) {
    if (fixed) {
        if (!dom::Document::isLiveDocument(fixed)) return nullptr;
        hostSweepTouchDocument(fixed);
    }
    dom::Document* doc = fixed ? fixed : (hostEngine() ? hostEngine()->document() : nullptr);
    if (doc) doc->setElementClonedCallback(&fireElementCloned);
    return doc;
}

// The running code's document: its compartment's (host_compartment.h).
dom::Document* currentHostDocument() {
    Compartment* c = currentCompartment();
    if (c && c->document) return c->document;
    return hostEngine() ? hostEngine()->document() : nullptr;
}

namespace {

Value wrapElement(dom::Element* el) {
    return hostElementValue(el);
}

Value createElementImpl(dom::Document* fixed, std::span<const Value> a,
                        size_t tagIndex) {
    Value tagV = argAt(a, tagIndex);
    if (ev::isObject(tagV)) return ev::throwTypeError("createElement: tag must be a string");
    std::string tag = ev::toUtf8(tagV);
    // createElementNS(ns, qualifiedName): the namespace is argument 0 (null /
    // undefined / "" are the null namespace) and a `prefix:` is dropped from
    // the local name the element is made with.
    //
    // Only createElement lower-cases (it makes HTML elements in an HTML
    // document). createElementNS keeps the qualified name EXACTLY as given —
    // `linearGradient` stays camelCase in tagName and localName, as the SVG
    // paint path and every SVG library expect — while the engine's internal
    // key (dom::Element::tagName) is still the case-folded local name.
    const bool withNs = tagIndex == 1;
    std::string nsUri;
    const std::string qualifiedName = tag;
    if (withNs) {
        Value nsV = argAt(a, 0);
        if (!ev::isNull(nsV) && !ev::isUndefined(nsV)) nsUri = ev::toUtf8(nsV);
        tag = validateQualifiedName(nsUri, tag, NameContext::Element).local;
    } else if (!isValidElementLocalName(tag)) {
        return ev::throwValue(
            hostMakeDomError("InvalidCharacterError", "createElement: '" + tag + "' is not a valid element name"));
    }
    // ElementCreationOptions' `is`; a string there is an older API's, ignored.
    std::string is;
    std::optional<dom::RegistryId> given;
    if (ev::isObject(argAt(a, tagIndex + 1))) {
        const ev::Persistent options(argAt(a, tagIndex + 1));
        given = customRegistryOption(options.get(), documentFor(fixed));
        const Value v = ev::getProperty(options.get(), "is");
        if (!ev::isUndefined(v)) is = hostDomString(v);
    }
    const std::string givenLocal = tag;
    for (char& ch : tag) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    dom::Document* doc = documentFor(fixed);
    if (!doc) return ev::throwError("bronze host: engine has no document");
    const dom::RegistryId registry = given ? *given : dom::documentRegistry(doc);
    const bool html = withNs         ? nsUri == dom::Element::kHtmlNamespace
                      : doc->isXml() ? doc->contentType() == "application/xhtml+xml"
                                     : true;
    // (The case a namespace call or an XML document was given is kept, and no
    // custom element has a capital in its name.)
    if (html && customElementsInUse() && (tag == givenLocal || (!withNs && !doc->isXml()))) {
        const ev::Persistent made(createCustomElement(doc, tag, is, registry));
        if (dom::Element* custom = hostElementOf(made.get())) {
            if (withNs) custom->setQualifiedName(qualifiedName);
            return made.get();
        }
    }
    dom::Element* el = doc->createElement(tag);
    if (!el) return ev::throwError("bronze host: createElement failed");
    if (registry != dom::kWindowRegistry) dom::setRegistry(el, registry);
    if (withNs) {
        el->setNamespaceURI(nsUri);
        el->setQualifiedName(qualifiedName);
    } else if (doc->isXml()) {
        // An XML document's createElement keeps the name as given, in the
        // null namespace (application/xhtml+xml's in XHTML's).
        el->setNamespaceURI(doc->contentType() == "application/xhtml+xml" ? dom::Element::kHtmlNamespace : "");
        el->setQualifiedName(qualifiedName);
    }
    if (html && !is.empty()) customStateFor(el).is = is;  // it may be defined later
    return hostElementValue(el);
}

bool elementMatchesSelector(dom::Element* el, const std::string& selector) {
    if (!el) return false;
    if (selector.empty()) return false;
    if (selector == "*") return true;
    if (selector.rfind("name:", 0) == 0) {
        std::string name = selector.substr(5);
        return el->ns() == dom::Element::Namespace::HTML && el->hasAttribute("name") && el->getAttribute("name") == name;
    }
    if (selector[0] == '.') {
        std::string cls = selector.substr(1);
        std::istringstream iss(cls);
        std::string tok;
        const std::string& s = el->className();
        bool any = false;
        while (iss >> tok) {
            any = true;
            size_t pos = 0;
            bool found = false;
            while ((pos = s.find(tok, pos)) != std::string::npos) {
                bool startOk = (pos == 0 || std::isspace(static_cast<unsigned char>(s[pos - 1])));
                bool endOk = (pos + tok.size() == s.size() || std::isspace(static_cast<unsigned char>(s[pos + tok.size()])));
                if (startOk && endOk) { found = true; break; }
                pos += tok.size();
            }
            if (!found) return false;
        }
        return any;
    }
    // getElementsByTagName's qualified name (DOM §4.2.6.1): an HTML element
    // matches it lower-cased, any other (SVG, an XML document's) exactly.
    const std::string qname = el->qualifiedName();
    if (el->ns() != dom::Element::Namespace::HTML) return qname == selector;
    if (qname.size() != selector.size()) return false;
    for (size_t i = 0; i < qname.size(); ++i) {
        if (qname[i] != std::tolower(static_cast<unsigned char>(selector[i]))) return false;
    }
    return true;
}

void collectMatching(dom::Element* cur, const std::string& selector, std::vector<dom::Element*>& out) {
    if (!cur) return;
    if (elementMatchesSelector(cur, selector)) {
        out.push_back(cur);
    }
    for (dom::Element* child : cur->children()) {
        collectMatching(child, selector, out);
    }
}

std::vector<dom::Element*> runCollectionQuery(dom::Element* root, dom::Document* fixed, const std::string& selector) {
    std::vector<dom::Element*> results;
    if (root) {
        for (dom::Element* child : root->children()) {
            collectMatching(child, selector, results);
        }
    } else {
        dom::Document* doc = documentFor(fixed);
        if (doc && doc->documentElement()) {
            collectMatching(doc->documentElement(), selector, results);
        }
    }
    return results;
}

}  // namespace

Value makeLiveHTMLCollection(dom::Element* root, dom::Document* fixed, std::string selector) {
    return makeLiveCollection([root, fixed, selector]() { return runCollectionQuery(root, fixed, selector); });
}

Value makeLiveCollectionNS(dom::Element* root, dom::Document* fixed, std::span<const Value> args) {
    const Value nsV = argAt(args, 0);
    const std::string ns = ev::isNull(nsV) || ev::isUndefined(nsV) ? "" : ev::toUtf8(nsV);
    const std::string name = ev::toUtf8(argAt(args, 1));
    return makeLiveCollection([root, fixed, ns, name]() {
        std::vector<dom::Element*> found = runCollectionQuery(root, fixed, "*");
        std::erase_if(found, [&](const dom::Element* el) {
            return (ns != "*" && el->namespaceURI() != ns) || (name != "*" && el->localName() != name);
        });
        return found;
    });
}

namespace {

// The interface document.createEvent makes for a name (DOM's table, the name
// lowercased), or null for one it does not take.
const char* createEventInterface(const std::string& lower) {
    static constexpr struct { const char* name; const char* iface; } kNames[] = {
        {"event", "Event"}, {"events", "Event"}, {"htmlevents", "Event"}, {"svgevents", "Event"},
        {"customevent", "CustomEvent"}, {"uievent", "UIEvent"}, {"uievents", "UIEvent"},
        {"mouseevent", "MouseEvent"}, {"mouseevents", "MouseEvent"}, {"dragevent", "DragEvent"},
        {"keyboardevent", "KeyboardEvent"}, {"focusevent", "FocusEvent"}, {"touchevent", "TouchEvent"},
        {"compositionevent", "CompositionEvent"}, {"textevent", "TextEvent"}, {"messageevent", "MessageEvent"},
        {"storageevent", "StorageEvent"}, {"hashchangeevent", "HashChangeEvent"},
        {"beforeunloadevent", "BeforeUnloadEvent"}, {"devicemotionevent", "DeviceMotionEvent"},
        {"deviceorientationevent", "DeviceOrientationEvent"},
    };
    for (const auto& n : kNames)
        if (lower == n.name) return n.iface;
    return nullptr;
}

// An event of `iface`, with an empty type, that dispatchEvent refuses until it
// is initialized.
Value createUninitializedEvent(const char* iface) {
    ev::Persistent ctor(ev::globalValue(iface).value);
    if (!ev::isFunction(ctor.get())) return ev::throwError(std::string(iface) + " is not installed");
    const std::string_view name = iface;
    if (name == "TextEvent" || name == "BeforeUnloadEvent") {
        // Their constructors are not a page's to call.
        ObjectBuilder b(ev::makeEvent(ev::getProperty(ctor.get(), "prototype"), "", ev::EventFlag::Uninitialized));
        if (name == "TextEvent") {
            b.set("view", ev::null());
            b.set("detail", ev::fromDouble(0));
            b.set("data", ev::fromUtf8(""));
        }
        return b.get();
    }
    const Value type = ev::fromUtf8("");
    ev::CallResult made = ev::construct(ctor.get(), std::span<const Value>(&type, 1));
    if (made.thrown) return ev::throwValue(made.value);
    if (ev::isEvent(made.value)) ev::setEventFlags(made.value, ev::EventFlag::Uninitialized, true);
    return made.value;
}

// The page's classic <script>s, per document, as its classic scripts
// started: a script element, HTML or SVG, whose type is classic JavaScript,
// with a src (SVG: href) or a body — the AppLoader manifest's classic scripts,
// one for one, in document order.
std::unordered_map<dom::Document*, std::vector<dom::Element*>>& classicScriptSnapshots() {
    static std::unordered_map<dom::Document*, std::vector<dom::Element*>> snapshots;
    return snapshots;
}

std::vector<dom::Element*> classicScriptElements(dom::Document* doc) {
    std::vector<dom::Element*> out;
    for (dom::Element* el : doc->querySelectorAll("script")) {
        const bool svg = el->ns() == dom::Element::Namespace::SVG;
        if (!svg && el->ns() != dom::Element::Namespace::HTML) continue;
        if (el->hasAttribute("nomodule")) continue;
        std::string type = el->getAttribute("type");
        for (char& c : type) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const size_t b = type.find_first_not_of(" \t\r\n");
        type = b == std::string::npos ? std::string() : type.substr(b, type.find_last_not_of(" \t\r\n") - b + 1);
        if (!engine::AppLoader::isClassicScriptType(type)) continue;
        const bool linked = svg ? el->hasAttribute("href") || (doc->isXml() && el->hasAttribute("xlink:href"))
                                : el->hasAttribute("src");
        if (!linked && el->textContent().empty()) continue;
        out.push_back(el);
    }
    return out;
}

// document.currentScript: the classic script running now, else null. The
// snapshot's element is handed out only while it is still a script of the
// document, so a removed (and maybe freed) one is never touched.
Value currentScriptValue(dom::Document* doc) {
    const int k = currentClassicScript();
    if (!doc || k < 0) return ev::null();
    auto it = classicScriptSnapshots().find(doc);
    if (it == classicScriptSnapshots().end() || static_cast<size_t>(k) >= it->second.size()) return ev::null();
    dom::Element* el = it->second[static_cast<size_t>(k)];
    for (dom::Element* now : doc->querySelectorAll("script"))
        if (now == el) return hostElementValue(el);
    return ev::null();
}

std::string locationHref() {
    ev::GlobalValue loc = ev::globalValue("location");
    if (loc.found && ev::isObject(loc.value)) {
        Value href = ev::getProperty(loc.value, "href");
        if (ev::isString(href)) return ev::toUtf8(href);
    }
    return "bro://app/";
}

// hidden / visibilityState / location / URL / documentURI / implementation /
// createEvent / compatMode / characterSet / contentType: the document
// identity and lifecycle surface. Visibility follows the engine's page
// visibility (Engine::pageVisible, driven by focus and minimize, headless
// always visible) for every document the engine hosts, sub-documents
// included, since they share the window.
void decorateDocumentExtras(ObjectBuilder& b, dom::Document* fixed) {
    b.accessor("hidden", [fixed](Value, std::span<const Value>) {
        auto* e = hostEngine();
        dom::Document* doc = documentFor(fixed);
        return ev::fromBool(e ? !e->documentPageVisible(doc) : false);
    }, nullptr);
    b.accessor("visibilityState", [fixed](Value, std::span<const Value>) {
        auto* e = hostEngine();
        dom::Document* doc = documentFor(fixed);
        return ev::fromUtf8(e && !e->documentPageVisible(doc) ? "hidden" : "visible");
    }, nullptr);
    // A document a script made (DOMParser, DOMImplementation, cloneNode) has
    // no browsing context: no location, no defaultView; its URL is its own
    // (about:blank for a created one), else the creator's.
    b.accessor("location", [fixed](Value, std::span<const Value>) {
        if (fixed && isParsedDocument(fixed)) return ev::null();
        ev::GlobalValue loc = ev::globalValue("location");
        return loc.found ? loc.value : ev::null();
    }, nullptr);
    b.accessor("URL", [fixed](Value, std::span<const Value>) {
        if (fixed && isParsedDocument(fixed) && !fixed->url().empty()) return ev::fromUtf8(fixed->url());
        return ev::fromUtf8(locationHref());
    }, nullptr);
    b.accessor("currentScript", [fixed](Value, std::span<const Value>) {
        return currentScriptValue(documentFor(fixed));
    }, nullptr);
    b.accessor("documentURI", [fixed](Value, std::span<const Value>) {
        if (fixed && isParsedDocument(fixed) && !fixed->url().empty()) return ev::fromUtf8(fixed->url());
        return ev::fromUtf8(locationHref());
    }, nullptr);
    b.set("compatMode", ev::fromUtf8("CSS1Compat"));
    b.set("characterSet", ev::fromUtf8("UTF-8"));
    b.set("charset", ev::fromUtf8("UTF-8"));
    b.def("createEvent", 1, [](Value, std::span<const Value> a) -> Value {
        const std::string name = hostDomString(argAt(a, 0));
        std::string lower = name;
        for (char& c : lower)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        const char* iface = createEventInterface(lower);
        if (!iface) {
            return ev::throwValue(hostMakeDomError(
                "NotSupportedError", "document.createEvent: '" + name + "' is no event interface it makes"));
        }
        return createUninitializedEvent(iface);
    });
}

}  // namespace

void decorateDocumentProto(ObjectBuilder& b) {
    b.def("elementFromPoint", 2, [](Value, std::span<const Value> a) -> Value {
        return elementFromPointIn(documentFor(nullptr), nullptr, a);
    });
    b.def("elementsFromPoint", 2, [](Value, std::span<const Value> a) -> Value {
        return elementsFromPointIn(documentFor(nullptr), nullptr, a);
    });
}

Value makeDocumentValue(dom::Document* fixed) {
    ObjectBuilder b;
    b.set("nodeType", ev::fromDouble(9));
    b.def("createElement", 1, [fixed](Value, std::span<const Value> a) {
        return createElementImpl(fixed, a, 0);
    });
    b.def("createElementNS", 2, [fixed](Value, std::span<const Value> a) {
        return createElementImpl(fixed, a, 1);
    });
    b.def("createTextNode", 1, [fixed](Value, std::span<const Value> a) {
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::throwError("bronze host: engine has no document");
        Value v = argAt(a, 0);
        std::string text =
            (ev::isObject(v) || ev::isUndefined(v)) ? "" : ev::toUtf8(v);
        return hostNodeValue(doc->createTextNode(text));
    });
    b.def("createComment", 1, [fixed](Value, std::span<const Value> a) {
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::throwError("bronze host: engine has no document");
        Value v = argAt(a, 0);
        std::string text =
            (ev::isObject(v) || ev::isUndefined(v)) ? "" : ev::toUtf8(v);
        return hostNodeValue(doc->createComment(text));
    });
    b.def("createDocumentFragment", 0, [fixed](Value, std::span<const Value>) {
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::throwError("bronze host: engine has no document");
        return hostNodeValue(doc->createDocumentFragment());
    });
    b.def("createRange", 0, [fixed](Value, std::span<const Value>) {
        dom::Document* doc = documentFor(fixed);
        auto* r = new bro::dom::Range();
        if (doc) {
            r->setDocument(doc);
            r->setStart(doc->documentNode(), 0);
        }
        return wrapOwnedRange(r);
    });
    b.def("getSelection", 0, [fixed](Value, std::span<const Value>) {
        dom::Document* doc = documentFor(fixed);
        if (!doc || !doc->hasWindow()) return ev::null();
        return wrapSelection(doc->selection());
    });
    b.def("execCommand", 3, [](Value, std::span<const Value> a) {
        auto* e = hostEngine();
        if (!e || a.empty()) return ev::fromBool(false);
        std::string name = ev::toUtf8(a[0]);
        bool showUI = a.size() > 1 && ev::toBool(a[1]);
        std::string val = (a.size() > 2 && !ev::isObject(a[2]) && !ev::isUndefined(a[2]) && !ev::isNull(a[2]))
                              ? ev::toUtf8(a[2]) : "";
        return ev::fromBool(e->execCommand(name, showUI, val));
    });
    b.def("queryCommandEnabled", 1, [](Value, std::span<const Value> a) {
        auto* e = hostEngine();
        if (!e || a.empty()) return ev::fromBool(false);
        return ev::fromBool(e->queryCommandEnabled(ev::toUtf8(a[0])));
    });
    b.def("queryCommandSupported", 1, [](Value, std::span<const Value> a) {
        auto* e = hostEngine();
        if (!e || a.empty()) return ev::fromBool(false);
        return ev::fromBool(e->queryCommandSupported(ev::toUtf8(a[0])));
    });
    b.def("queryCommandState", 1, [](Value, std::span<const Value> a) {
        auto* e = hostEngine();
        if (!e || a.empty()) return ev::fromBool(false);
        return ev::fromBool(e->queryCommandState(ev::toUtf8(a[0])));
    });
    b.def("queryCommandIndeterm", 1, [](Value, std::span<const Value> a) {
        auto* e = hostEngine();
        if (!e || a.empty()) return ev::fromBool(false);
        return ev::fromBool(e->queryCommandIndeterm(ev::toUtf8(a[0])));
    });
    b.def("queryCommandValue", 1, [](Value, std::span<const Value> a) {
        auto* e = hostEngine();
        if (!e || a.empty()) return ev::fromUtf8("");
        return ev::fromUtf8(e->queryCommandValue(ev::toUtf8(a[0])));
    });
    b.def("getElementById", 1, [fixed](Value, std::span<const Value> a) {
        Value idV = argAt(a, 0);
        if (ev::isObject(idV) || ev::isUndefined(idV)) return ev::null();
        std::string id = ev::toUtf8(idV);
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::null();
        dom::Element* el = doc->getElementById(id);
        return wrapElement(el);
    });
    b.def("querySelector", 1, [fixed](Value, std::span<const Value> a) {
        Value selV = argAt(a, 0);
        if (ev::isObject(selV) || ev::isUndefined(selV)) return ev::null();
        std::string sel = ev::toUtf8(selV);
        if (!dom::Element::isValidSelector(sel)) {
            return ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
        }
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::null();
        dom::Element* el = doc->querySelector(sel);
        return wrapElement(el);
    });
    b.def("querySelectorAll", 1, [fixed](Value, std::span<const Value> a) {
        Value selV = argAt(a, 0);
        if (ev::isObject(selV) || ev::isUndefined(selV)) return makeStaticNodeList({});
        std::string sel = ev::toUtf8(selV);
        if (!dom::Element::isValidSelector(sel)) {
            return ev::throwValue(hostMakeDomError("SyntaxError", "'" + sel + "' is not a valid selector"));
        }
        dom::Document* doc = documentFor(fixed);
        if (!doc) return makeStaticNodeList({});
        return makeStaticNodeList(doc->querySelectorAll(sel));
    });
    b.def("getElementsByTagName", 1, [fixed](Value, std::span<const Value> a) {
        std::string tag = !a.empty() && !ev::isUndefined(a[0]) && !ev::isObject(a[0]) ? ev::toUtf8(a[0]) : "*";
        return makeLiveHTMLCollection(nullptr, fixed, tag);
    });
    b.def("getElementsByTagNameNS", 2,
          [fixed](Value, std::span<const Value> a) { return makeLiveCollectionNS(nullptr, fixed, a); });
    b.def("getElementsByClassName", 1, [fixed](Value, std::span<const Value> a) {
        return makeLiveHTMLCollection(nullptr, fixed, "." + hostDomString(argAt(a, 0)));
    });
    b.def("getElementsByName", 1, [fixed](Value, std::span<const Value> a) {
        const std::string name = hostDomString(argAt(a, 0));
        // getElementsByName is a live NodeList (HTML §3.1.5), not a collection.
        return makeLiveNodeList([fixed, name]() {
            std::vector<dom::Element*> els = runCollectionQuery(nullptr, fixed, "name:" + name);
            return std::vector<dom::Node*>(els.begin(), els.end());
        });
    });
    b.def("importNode", 2, [fixed](Value, std::span<const Value> a) {
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::throwError("bronze host: engine has no document");
        if (a.empty()) return ev::null();
        dom::Node* node = hostNodeOf(a[0]);
        if (!node && ev::isObject(a[0]) && ev::toDouble(ev::getProperty(a[0], "nodeType")) == 9.0) {
            return ev::throwValue(hostMakeDomError("NotSupportedError", "Failed to execute 'importNode' on 'Document': The node provided is a document, which may not be imported."));
        }
        if (!node) return ev::null();
        if (dynamic_cast<dom::ShadowRoot*>(node)) {
            return ev::throwValue(hostMakeDomError("NotSupportedError", "Failed to execute 'importNode' on 'Document': The node provided is a shadow root, which may not be imported."));
        }
        // A boolean for "deep", or { selfOnly, customElementRegistry }: the
        // registry of what has none.
        bool deep = a.size() > 1 && ev::toBool(a[1]);
        dom::RegistryId registry = dom::documentRegistry(doc);
        if (a.size() > 1 && ev::isObject(a[1])) {
            const ev::Persistent source(a[0]);
            const ev::Persistent options(a[1]);
            if (const auto given = customRegistryOption(options.get(), doc)) {
                if (*given == dom::kNullRegistry)
                    return ev::throwTypeError("Failed to execute 'importNode' on 'Document': customElementRegistry is null");
                registry = *given;
            }
            deep = !ev::toBool(ev::getProperty(options.get(), "selfOnly"));
            node = hostNodeOf(source.get());
            if (!node) return ev::null();
        }
        dom::Node* cloned = nullptr;
        {
            const dom::ImportRegistry importing(node, registry);
            cloned = doc->cloneNode(node, deep);
        }
        const ev::Persistent made(hostNodeValue(cloned));
        onCustomElementCloned(cloned);
        return made.get();
    });
    b.def("adoptNode", 1, [fixed](Value, std::span<const Value> a) {
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::throwError("bronze host: engine has no document");
        if (a.empty()) return ev::null();
        dom::Node* node = hostNodeOf(a[0]);
        if (!node && ev::isObject(a[0]) && ev::toDouble(ev::getProperty(a[0], "nodeType")) == 9.0) {
            return ev::throwValue(hostMakeDomError("NotSupportedError", "Failed to execute 'adoptNode' on 'Document': The node provided is a document, which may not be adopted."));
        }
        if (!node) return ev::null();
        if (dynamic_cast<dom::ShadowRoot*>(node)) {
            return ev::throwValue(hostMakeDomError("HierarchyRequestError", "Failed to execute 'adoptNode' on 'Document': The node provided is a shadow root, which may not be adopted."));
        }
        JoinedCustomReactions reactions;
        dom::Document* from = node->document();
        hostRemoveNode(node);
        const ev::Persistent adopted(hostNodeValue(doc->adoptNode(node)));
        onCustomElementAdopted(node, from, doc);
        reactions.finish();
        return adopted.get();
    });
    b.def("elementFromPoint", 2, [fixed](Value, std::span<const Value> a) {
        return elementFromPointIn(documentFor(fixed), nullptr, a);
    });
    b.def("elementsFromPoint", 2, [fixed](Value, std::span<const Value> a) {
        return elementsFromPointIn(documentFor(fixed), nullptr, a);
    });
    b.accessor("defaultView", [fixed](Value, std::span<const Value>) {
        if (fixed && isParsedDocument(fixed)) return ev::null();
        ev::GlobalValue g = ev::globalValue("window");
        if (g.found) return g.value;
        g = ev::globalValue("globalThis");
        return g.found ? g.value : ev::null();
    }, nullptr);

    decorateDocumentMembers(b, fixed);
    // (A document no window shows has no cookies.)
    b.accessor("cookie",
               [fixed](Value, std::span<const Value>) -> Value {
                   if (fixed && isParsedDocument(fixed)) return ev::fromUtf8("");
                   return ev::fromUtf8(documentCookies(documentUrl(documentFor(fixed))));
               },
               [fixed](Value, std::span<const Value> a) -> Value {
                   if (a.empty() || (fixed && isParsedDocument(fixed))) return ev::undefined();
                   setDocumentCookie(documentUrl(documentFor(fixed)), ev::toUtf8(a[0]));
                   return ev::undefined();
               });
    b.accessor("readyState",
               [fixed](Value, std::span<const Value>) {
                   dom::Document* doc = documentFor(fixed);
                   return ev::fromUtf8(doc ? doc->readyState() : std::string("complete"));
               },
               nullptr);
    b.accessor("activeElement",
               [fixed](Value, std::span<const Value>) {
                   return activeElementIn(documentFor(fixed), nullptr);
               },
               nullptr);
    b.accessor("pointerLockElement",
               [fixed](Value, std::span<const Value>) {
                   if (fixed) return ev::null();
                   auto* e = hostEngine();
                   if (!e) return ev::null();
                   return hostElementValue(e->pointerLockElement());
               },
               nullptr);
    b.def("exitPointerLock", 0, [fixed](Value, std::span<const Value>) {
        if (!fixed) {
            if (auto* e = hostEngine()) {
                e->exitPointerLock();
            }
        }
        return ev::undefined();
    });
    b.accessor("fullscreenElement",
               [fixed](Value, std::span<const Value>) {
                   dom::Document* doc = documentFor(fixed);
                   dom::Element* el = doc ? doc->fullscreenElement() : nullptr;
                   return el ? hostElementValue(el) : ev::null();
               },
               nullptr);
    b.accessor("fullscreenEnabled",
               [fixed](Value, std::span<const Value>) {
                   return ev::fromBool(fullscreenEnabled(documentFor(fixed)));
               },
               nullptr);
    b.def("exitFullscreen", 0,
          [fixed](Value, std::span<const Value>) { return exitFullscreen(documentFor(fixed)); });

    decorateDocumentExtras(b, fixed);
    decorateDocumentNode(b, fixed);
    decorateDocumentWrite(b, fixed);

    installEventTarget(
        b,
        [fixed](Value) {
            EventTargetRef target;
            target.doc = documentFor(fixed);
            return target;
        },
        "document");
    installDocumentEventHandlers(b, [fixed]() -> dom::Document* { return documentFor(fixed); });
    {
        // Made at the first read: the module it comes from (js/font_face.js)
        // is entered after the document exists.
        auto made = std::make_shared<ev::Persistent>();
        b.accessor("fonts",
                   [fixed, made](Value, std::span<const Value>) {
                       if (!ev::isObject(made->get()))
                           *made = ev::Persistent(makeFontFaceSet([fixed]() { return documentFor(fixed); }));
                       return made->get();
                   },
                   nullptr);
    }
    decorateDocumentWebAnimations(b, fixed);
    // setPrototype allocates (the receiver goes to dictionary mode); the
    // value handed back is the post-call address, the one we return.
    return ev::setPrototype(b.get(), documentInterfaceProto(documentFor(fixed)));
}

namespace {
std::unordered_map<dom::Document*, std::unique_ptr<ev::Persistent>>& docWrappers() {
    static auto* m = new std::unordered_map<dom::Document*, std::unique_ptr<ev::Persistent>>();
    return *m;
}

// The app's document object (it follows the engine's document), as
// registered in the app's realm.
ev::Persistent& appDocumentValue() {
    static auto* p = new ev::Persistent();
    return *p;
}
}  // namespace

void setAppDocumentValue(Value v) { appDocumentValue().set(v); }

ev::Persistent* hostDocumentWrapperSlot(dom::Document* doc) {
    if (!doc) return nullptr;
    auto& dw = docWrappers();
    auto it = dw.find(doc);
    if (it == dw.end() || !it->second) return nullptr;
    return it->second.get();
}

dom::Document* hostDocumentOfValue(Value v) {
    if (!ev::isObject(v)) return nullptr;
    const uint64_t bits = v.rawBits();
    if (appDocumentValue().get().rawBits() == bits) return documentFor(nullptr);
    for (const auto& [doc, slot] : docWrappers())
        if (slot && slot->get().rawBits() == bits) return dom::Document::isLiveDocument(doc) ? doc : nullptr;
    return nullptr;
}

dom::Node* hostAnyNodeOf(Value v) {
    if (dom::Node* n = hostNodeOf(v)) return n;
    dom::Document* doc = hostDocumentOfValue(v);
    return doc ? doc->documentNode() : nullptr;
}

Value hostDocumentValue(dom::Document* doc) {
    if (!doc || !dom::Document::isLiveDocument(doc)) return ev::null();
    // Only to the code of the compartment that owns it: a document object's
    // methods act on its document whoever holds them, so another
    // compartment's is never handed out (null, as a cross-origin frame's
    // contentDocument is), save the page of another of the same app, which is
    // the object its own scripts have (a node of a frame, asked for its
    // ownerDocument by the page the frame is in).
    if (Compartment* owner = compartmentForDocument(doc); owner != currentCompartment()) {
        const bool page = owner && owner->realm && sameApp(owner, currentCompartment()) &&
                          compartmentDocument(owner->id) == doc;
        if (!page) return ev::null();
        ev::Persistent global(ev::getRealmGlobal(owner->realm));
        return ev::getProperty(global.get(), "document");
    }
    if (hostEngine() && doc == hostEngine()->document()) {
        if (ev::isObject(appDocumentValue().get())) return appDocumentValue().get();
        ev::GlobalValue g = ev::globalValue("document");
        if (g.found) return g.value;
    }
    hostSweepTouchDocument(doc);
    auto& slot = docWrappers()[doc];
    if (!slot) slot = std::make_unique<ev::Persistent>();
    if (!ev::isUndefined(slot->get())) {
        return slot->get();
    }
    Value v = makeDocumentValue(doc);
    slot->set(v);
    return v;
}

void clearHostDocument(dom::Document* doc) {
    if (!doc) return;
    clearHostSelection(doc->selection());
    hostSweepForgetDocument(doc);
    docWrappers().erase(doc);
    classicScriptSnapshots().erase(doc);
    removeHostMediaQueriesForDocument(doc);
}

void snapshotClassicScripts() {
    dom::Document* doc = currentHostDocument();
    if (doc) classicScriptSnapshots()[doc] = classicScriptElements(doc);
}

void installClassicScriptEvents() {
    registerHostGlobal("__broClassicScriptEvent", ev::makeFunction(
        [](Value, std::span<const Value> a) -> Value {
            if (a.empty() || !ev::isString(a[0])) return ev::undefined();
            const std::string type = ev::toUtf8(a[0]);
            dom::Document* doc = currentHostDocument();
            const int k = currentClassicScript();
            if (!doc || k < 0) return ev::undefined();
            auto it = classicScriptSnapshots().find(doc);
            if (it == classicScriptSnapshots().end() || static_cast<size_t>(k) >= it->second.size())
                return ev::undefined();
            dom::Element* el = it->second[static_cast<size_t>(k)];
            bool connected = false;
            for (dom::Element* now : doc->querySelectorAll("script")) connected = connected || now == el;
            if (!connected) return ev::undefined();
            dom::Event evt(type, false, false);
            evt.setIsTrusted(true);
            if (auto* eng = hostEngine()) eng->dispatchElementEvent(el, evt);
            return ev::undefined();
        }, 1, "__broClassicScriptEvent"));
}

}  // namespace bro::bronze_host
