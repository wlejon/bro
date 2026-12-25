#include "dom/declarative_shadow.h"

#include "dom/custom_registry.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/shadow_root.h"

#include <algorithm>
#include <iterator>
#include <optional>
#include <string_view>
#include <vector>

namespace bro::dom {

namespace {

std::string lowerAscii(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}

std::optional<ShadowRoot::Mode> declaredMode(const Element* el) {
    if (el->tagName() != "TEMPLATE" || el->ns() != Element::Namespace::HTML) return std::nullopt;
    const std::string mode = lowerAscii(el->getAttribute("shadowrootmode"));
    if (mode == "open") return ShadowRoot::Mode::Open;
    if (mode == "closed") return ShadowRoot::Mode::Closed;
    return std::nullopt;
}

bool (*g_hostAllowed)(Element*) = nullptr;

void walk(Node* parent, Element* host);

void convert(Element* host, Element* tmpl, ShadowRoot::Mode mode) {
    ShadowRoot* sr = host->attachShadow(mode);
    if (!sr) return;
    ShadowRoot::Options& o = sr->options();
    o.delegatesFocus = tmpl->hasAttribute("shadowrootdelegatesfocus");
    o.clonable = tmpl->hasAttribute("shadowrootclonable");
    o.serializable = tmpl->hasAttribute("shadowrootserializable");
    o.manualSlots = lowerAscii(tmpl->getAttribute("shadowrootslotassignment")) == "manual";
    o.declarative = true;
    Document* doc = host->document();
    // Its registry is its document's, or none for as long as script has not
    // said which; what it holds was parsed as a template's and has its.
    o.keepNullRegistry = tmpl->hasAttribute("shadowrootcustomelementregistry");
    const RegistryId registry = o.keepNullRegistry ? kNullRegistry : documentRegistry(doc);
    if (registry != kWindowRegistry) setRegistry(sr, registry);
    if (Element* content = tmpl->templateContent()) {
        const std::vector<Node*> kids = content->childNodes();
        for (Node* child : kids) sr->appendChild(child);
    }
    inheritRegistryWithin(sr);
    sr->registerStyleElements(doc);
    host->removeChild(tmpl);
    doc->freeNode(tmpl);
    walk(sr, nullptr);
}

// `host`: `parent` as an element whose template children may give it a shadow
// root, or null where they may not.
void walk(Node* parent, Element* host) {
    const std::vector<Node*> kids = parent->childNodes();
    for (Node* child : kids) {
        if (child->nodeType() != NodeType::Element) continue;
        auto* el = static_cast<Element*>(child);
        const auto mode = declaredMode(el);
        // The first one wins; a second for the same host stays a template.
        if (mode && host && !host->shadowRoot() && (!g_hostAllowed || g_hostAllowed(host))) {
            convert(host, el, *mode);
            continue;
        }
        if (Element* content = el->templateContent()) walk(content, nullptr);
        walk(el, isValidShadowHost(el) ? el : nullptr);
    }
}

}  // namespace

bool isValidShadowHost(const Element* el) {
    if (!el || el->ns() != Element::Namespace::HTML) return false;
    const std::string name = lowerAscii(el->tagName());
    static constexpr std::string_view kHosts[] = {"article", "aside", "blockquote", "body", "div", "footer",
                                                  "h1", "h2", "h3", "h4", "h5", "h6", "header", "main",
                                                  "nav", "p", "section", "span"};
    if (std::find(std::begin(kHosts), std::end(kHosts), name) != std::end(kHosts)) return true;
    static constexpr std::string_view kReserved[] = {"annotation-xml", "color-profile", "font-face",
                                                     "font-face-src", "font-face-uri", "font-face-format",
                                                     "font-face-name", "missing-glyph"};
    return !name.empty() && name[0] >= 'a' && name[0] <= 'z' && name.find('-') != std::string::npos &&
           std::find(std::begin(kReserved), std::end(kReserved), name) == std::end(kReserved);
}

void setShadowHostQuery(bool (*allowed)(Element* el)) { g_hostAllowed = allowed; }

void attachDeclarativeShadowRoots(Node* root) {
    if (root) walk(root, nullptr);
}

void attachDeclarativeShadowRoots(Document* doc) {
    if (doc) attachDeclarativeShadowRoots(static_cast<Node*>(doc->documentElement()));
}

void setHtmlUnsafe(Element* el, const std::string& html) {
    Document* doc = el->document();
    if (!doc) {
        el->setInnerHTML(html);
        return;
    }
    Element* into = el;
    if (el->tagName() == "TEMPLATE" && !el->isTemplateContent()) {
        if (!el->templateContent()) el->setTemplateContent(doc->createElement("#DOCUMENT-FRAGMENT"));
        into = el->templateContent();
    }
    if (html.empty() && into->childNodes().empty()) return;
    // Inside the replacement, so an observer is told of the finished children
    // and not of a template that came and went.
    doc->replaceAllChildren(into, [&] {
        doc->parseInnerHTML(into, html);
        attachDeclarativeShadowRoots(static_cast<Node*>(into));
    });
}

void setHtmlUnsafe(ShadowRoot* root, const std::string& html, Document* doc) {
    root->setInnerHTML(html, doc);
    attachDeclarativeShadowRoots(static_cast<Node*>(root));
}

void cloneShadowRootInto(const Element* src, Element* clone) {
    ShadowRoot* from = src->shadowRoot();
    if (!from || !from->options().clonable) return;
    ShadowRoot* to = clone->attachShadow(from->mode());
    if (!to) return;
    to->options() = from->options();
    to->options().declarative = false;
    Document* doc = clone->document();
    if (to->options().registry != kWindowRegistry) setRegistry(to, to->options().registry);
    const ImportRegistryPause ownRegistry;
    for (Node* child : from->childNodes())
        if (Node* copy = doc->cloneNode(child, true)) to->appendChild(copy);
    to->registerStyleElements(doc);
}

} // namespace bro::dom
