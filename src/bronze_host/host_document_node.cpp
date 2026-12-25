// The document as a node, and the documents a page can make.
//
// A dom::Document is not a dom::Node: its children (the doctype, the document
// element, comments and processing instructions beside them) have no
// parentNode in the dom tree, but are in order under Document::documentNode().
// What Node.prototype does it does to that node; here is what a document
// answers of its own: childNodes, firstChild, lastChild, doctype, cloneNode,
// and the factories only it has.
//
// document.implementation is a DOMImplementation: createHTMLDocument(title),
// createDocument(namespace, qualifiedName, doctype) (an XMLDocument, its
// content type by namespace), createDocumentType, hasFeature. `new Document()`
// is an empty XML document; document.cloneNode(deep) a new document of the
// same kind with its doctype and element cloned.

#include "bronze_host/host_builder.h"
#include "bronze_host/host_document.h"
#include "bronze_host/host_dom_lists.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_events.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_html_interfaces.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_node_sweep.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"

#include "dom/custom_registry.h"
#include "dom/document.h"
#include "dom/document_type.h"
#include "dom/element.h"
#include "dom/insertion.h"
#include "dom/xml_nodes.h"
#include "engine/engine.h"

#include <memory>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

constexpr const char* kXhtmlNs = "http://www.w3.org/1999/xhtml";
constexpr const char* kSvgNs = "http://www.w3.org/2000/svg";

std::string optionalString(Value v) {
    return (ev::isUndefined(v) || ev::isNull(v)) ? std::string() : ev::toUtf8(v);
}

// `node`, moved out of wherever it was, as `doc`'s last child.
void attachToDocument(dom::Document* doc, dom::Node* node) {
    if (node) dom::insertUnder(doc->documentNode(), node, nullptr);
}

// An XML name, by what a processing instruction's target needs of one: ASCII
// punctuation other than : _ - . is out, and a digit, - or . does not begin it.
bool isName(const std::string& s) {
    if (s.empty()) return false;
    for (size_t i = 0; i < s.size(); ++i) {
        const auto c = static_cast<unsigned char>(s[i]);
        const bool starts = c >= 0x80 || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == ':' || c == '_';
        if (!starts && (i == 0 || !((c >= '0' && c <= '9') || c == '-' || c == '.'))) return false;
    }
    // U+00B7, U+00D7 and U+00F7: the first only after another, the rest never.
    return s.rfind("\xC2\xB7", 0) != 0 && s.find("\xC3\x97") == std::string::npos &&
           s.find("\xC3\xB7") == std::string::npos;
}

// A document of the given kind: an HTML document parsed from markup, or an
// empty XML one with `contentType`.
dom::Document* emptyXmlDocument(const std::string& contentType) {
    dom::Document* doc = newEmptyDocument();
    doc->setXml(true);
    doc->setContentType(contentType);
    doc->setUrl("about:blank");
    return doc;
}

Value createHTMLDocument(Value, std::span<const Value> a) {
    dom::Document* doc = parseIntoNewDocument("<!DOCTYPE html><html><head></head><body></body></html>");
    doc->setUrl("about:blank");
    Value titleV = argAt(a, 0);
    if (!ev::isUndefined(titleV)) {
        dom::Element* head = doc->querySelector("head");
        dom::Element* title = doc->createElement("title");
        title->appendChild(doc->createTextNode(ev::toUtf8(titleV)));
        if (head) head->appendChild(title);
    }
    return hostDocumentValue(doc);
}

Value implementationFor(dom::Document* fixed);

}  // namespace

Value hostDocumentObject(dom::Document* doc) {
    if (!doc) return ev::null();
    if (hostEngine() && doc == hostEngine()->document()) {
        ev::GlobalValue g = ev::globalValue("document");
        return g.found ? g.value : ev::null();
    }
    return hostDocumentValue(doc);
}

Value makeDocumentTypeValue(dom::Node* node) {
    HostNodeState* st = hostNodeStateFor(node);
    return documentTypeHostClass().make(st, stateHandleDtor(st));
}

void decorateDocumentTypeProto(ObjectBuilder& b) {
    b.accessor("nodeType", [](Value, std::span<const Value>) { return ev::fromDouble(10); }, nullptr);
    installChildNodeMethods(b);
    auto field = [&b](const char* name, const std::string& (dom::DocumentType::*get)() const) {
        b.accessor(name, [get](Value self_, std::span<const Value>) {
            HostNodeState* st = hostNodeStateOfValue(self_);
            if (!st || !st->node || st->node->nodeType() != dom::NodeType::DocumentType) return ev::undefined();
            return ev::fromUtf8((static_cast<dom::DocumentType*>(st->node)->*get)());
        }, nullptr);
    };
    field("name", &dom::DocumentType::name);
    field("nodeName", &dom::DocumentType::name);
    field("publicId", &dom::DocumentType::publicId);
    field("systemId", &dom::DocumentType::systemId);
    b.accessor("textContent", [](Value, std::span<const Value>) { return ev::null(); },
               [](Value, std::span<const Value>) { return ev::undefined(); });
    b.accessor("nodeValue", [](Value, std::span<const Value>) { return ev::null(); },
               [](Value, std::span<const Value>) { return ev::undefined(); });
}

void decorateDocumentNode(ObjectBuilder& b, dom::Document* fixed) {
    b.set("nodeName", ev::fromUtf8("#document"));
    b.set("nodeValue", ev::null());
    b.accessor("textContent", [](Value, std::span<const Value>) { return ev::null(); },
               [](Value, std::span<const Value>) { return ev::undefined(); });
    for (const char* name : {"parentNode", "parentElement", "ownerDocument", "previousSibling", "nextSibling"}) {
        b.accessor(name, [](Value, std::span<const Value>) { return ev::null(); }, nullptr);
    }
    b.accessor("doctype", [fixed](Value, std::span<const Value>) {
        dom::Document* doc = documentFor(fixed);
        return doc ? hostNodeValue(doc->doctype()) : ev::null();
    }, nullptr);
    b.accessor("contentType", [fixed](Value, std::span<const Value>) {
        dom::Document* doc = documentFor(fixed);
        return ev::fromUtf8(doc ? doc->contentType() : std::string("text/html"));
    }, nullptr);
    // Appending, inserting, contains and the other questions of a node are
    // Node.prototype's, which take a document for its documentNode().
    installParentNodeMethods(b);
    installMoveBefore(b);
    b.def("hasFocus", 0, [fixed](Value, std::span<const Value>) {
        // Of the page in a focused window: a document made by a script is in none.
        engine::Engine* e = hostEngine();
        dom::Document* doc = documentFor(fixed);
        return ev::fromBool(e && doc && (doc == e->document() || !isParsedDocument(doc)) && e->isWindowFocused());
    });
    {
        auto made = std::make_shared<ev::Persistent>();
        b.accessor("childNodes", [fixed, made](Value, std::span<const Value>) {
            if (!ev::isObject(made->get())) {
                made->set(makeLiveNodeList([fixed]() {
                    dom::Document* doc = documentFor(fixed);
                    return doc ? doc->topLevelNodes() : std::vector<dom::Node*>();
                }));
            }
            return made->get();
        }, nullptr);
    }
    auto edge = [&b, fixed](const char* name, bool first) {
        b.accessor(name, [fixed, first](Value, std::span<const Value>) {
            dom::Document* doc = documentFor(fixed);
            if (!doc || doc->topLevelNodes().empty()) return ev::null();
            return hostNodeValue(first ? doc->topLevelNodes().front() : doc->topLevelNodes().back());
        }, nullptr);
    };
    edge("firstChild", true);
    edge("lastChild", false);
    for (const char* name : {"firstElementChild", "lastElementChild"}) {
        b.accessor(name, [fixed](Value, std::span<const Value>) {
            dom::Document* doc = documentFor(fixed);
            return hostElementValue(doc ? doc->documentElement() : nullptr);
        }, nullptr);
    }
    b.accessor("childElementCount", [fixed](Value, std::span<const Value>) {
        dom::Document* doc = documentFor(fixed);
        return ev::fromDouble(doc && doc->documentElement() ? 1 : 0);
    }, nullptr);

    b.def("createProcessingInstruction", 2, [fixed](Value, std::span<const Value> a) {
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::null();
        if (a.size() < 2)
            return ev::throwTypeError("Failed to execute 'createProcessingInstruction' on 'Document': 2 arguments required.");
        const std::string target = hostDomString(a[0]), data = hostDomString(a[1]);
        if (!isName(target) || data.find("?>") != std::string::npos) {
            return ev::throwValue(hostMakeDomError(
                "InvalidCharacterError", "Failed to execute 'createProcessingInstruction' on 'Document': the target "
                                         "('" + target + "') is not a name, or the data holds '?>'."));
        }
        return hostNodeValue(doc->createProcessingInstruction(target, data));
    });
    b.def("createCDATASection", 1, [fixed](Value, std::span<const Value> a) {
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::null();
        if (!doc->isXml()) {
            return ev::throwValue(hostMakeDomError("NotSupportedError", "Failed to execute 'createCDATASection' on "
                                                                        "'Document': this is an HTML document."));
        }
        const std::string data = hostDomString(argAt(a, 0));
        if (data.find("]]>") != std::string::npos) {
            return ev::throwValue(hostMakeDomError("InvalidCharacterError", "Failed to execute 'createCDATASection' on "
                                                                            "'Document': the data holds ']]>'."));
        }
        return hostNodeValue(doc->createCDataSection(data));
    });
    b.def("cloneNode", 1, [fixed](Value, std::span<const Value> a) {
        dom::Document* src = documentFor(fixed);
        if (!src) return ev::null();
        const bool deep = ev::toBool(argAt(a, 0));
        dom::Document* doc = newEmptyDocument();
        doc->setXml(src->isXml());
        doc->setContentType(src->contentType());
        doc->setUrl(isParsedDocument(src) ? src->url() : documentUrl(src));
        if (const dom::RegistryId id = dom::registryOf(src); dom::isScopedRegistry(id)) dom::setRegistry(doc, id);
        if (deep) {
            for (dom::Node* kid : src->topLevelNodes()) attachToDocument(doc, doc->cloneNode(kid, true));
        }
        return hostDocumentValue(doc);
    });
    b.set("implementation", implementationFor(fixed));
}

namespace {

Value implementationFor(dom::Document* fixed) {
    ObjectBuilder impl(ev::createObject());
    impl.def("createHTMLDocument", 0, createHTMLDocument);
    impl.def("hasFeature", 0, [](Value, std::span<const Value>) { return ev::fromBool(true); });
    impl.def("createDocumentType", 3, [fixed](Value, std::span<const Value> a) {
        dom::Document* doc = documentFor(fixed);
        if (!doc) return ev::null();
        if (a.size() < 3) return ev::throwTypeError("Failed to execute 'createDocumentType' on 'DOMImplementation': 3 arguments required.");
        const std::string name = hostDomString(argAt(a, 0)), publicId = hostDomString(argAt(a, 1)),
                          systemId = hostDomString(argAt(a, 2));
        // DOM's "valid doctype name": any without white space, NUL or '>'.
        for (const char c : name) {
            if (c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r' || c == '\0' || c == '>')
                return ev::throwValue(
                    hostMakeDomError("InvalidCharacterError", "'" + name + "' is not a valid doctype name."));
        }
        return hostNodeValue(doc->createDocumentType(name, publicId, systemId));
    });
    impl.def("createDocument", 2, [](Value, std::span<const Value> a) {
        const std::string ns = optionalString(argAt(a, 0));
        const std::string qname = optionalString(argAt(a, 1));
        dom::Node* dt = hostNodeOf(argAt(a, 2));
        if (dt && dt->nodeType() != dom::NodeType::DocumentType) {
            return ev::throwTypeError("Failed to execute 'createDocument' on 'DOMImplementation': parameter 3 is not of type 'DocumentType'.");
        }
        const char* type = ns == kXhtmlNs ? "application/xhtml+xml" : ns == kSvgNs ? "image/svg+xml" : "application/xml";
        dom::Document* doc = emptyXmlDocument(type);
        const ev::Persistent docV(hostDocumentValue(doc));
        if (dt) attachToDocument(doc, dt);
        if (!qname.empty()) {
            const ev::Persistent create(ev::getProperty(docV.get(), "createElementNS"));
            const ev::Persistent nsV(ns.empty() ? ev::null() : ev::fromUtf8(ns));
            const ev::Persistent qV(ev::fromUtf8(qname));
            Value args[2] = {nsV.get(), qV.get()};
            ev::CallResult r = ev::call(create.get(), docV.get(), std::span<const Value>(args, 2));
            if (r.thrown) return ev::throwValue(r.value);
            if (dom::Node* el = hostNodeOf(r.value)) attachToDocument(doc, el);
        }
        return docV.get();
    });
    return ev::setPrototype(impl.get(), domImplementationHostClass().prototype());
}

}  // namespace

// `new Document()`: an empty XML document whose interface is Document itself.
Value documentConstructor(Value, std::span<const Value>) {
    dom::Document* doc = emptyXmlDocument("application/xml");
    const ev::Persistent v(hostDocumentValue(doc));
    return ev::setPrototype(v.get(), documentHostClass().prototype());
}

}  // namespace bro::bronze_host
