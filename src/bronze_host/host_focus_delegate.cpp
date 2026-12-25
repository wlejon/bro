#include "bronze_host/host_focus_delegate.h"

#include "bronze_host/host_runtime.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/node_handle.h"
#include "dom/shadow_root.h"
#include "engine/engine.h"
#include "layout/form_control.h"
#include "layout/svg_common.h"
#include "util/string_utils.h"

#include <cstdlib>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

bool styleIs(const dom::Element* el, const char* property, const char* value) {
    const auto it = el->computedStyle().find(property);
    return it != el->computedStyle().end() && it->second == value;
}

// The slot it is shown in, else the parent, else the host of its shadow tree.
const dom::Element* shownIn(const dom::Element* el) {
    if (const dom::Element* parent = el->parentElement()) {
        if (dom::ShadowRoot* root = parent->shadowRoot())
            if (const dom::Element* slot = root->assignedSlot(const_cast<dom::Element*>(el))) return slot;
        return parent;
    }
    const auto* root = dynamic_cast<const dom::ShadowRoot*>(el->parentNode());
    return root ? root->host() : nullptr;
}

bool isShown(const dom::Element* el) {
    if (!dom::isConnected(el) || styleIs(el, "visibility", "hidden")) return false;
    if (el->ns() == dom::Element::Namespace::SVG && layout::svgcommon::notRendered(el)) return false;
    for (; el; el = shownIn(el))
        if (styleIs(el, "display", "none") || styleIs(el, "-x-flow-collapse", "collapse")) return false;
    return true;
}

// Whether `el` can take focus, or with `byTab` whether Tab stops at it too.
bool canTakeFocus(dom::Element* el, bool byTab) {
    if (delegatesFocus(el) || (dom::canBeDisabled(el) && dom::isDisabledControl(el))) return false;
    if (dom::isHtmlTag(el, "INPUT") && util::toLower(el->getAttribute("type")) == "hidden") return false;
    const std::string& index = el->getAttribute("tabindex");
    char* end = nullptr;
    std::strtol(index.c_str(), &end, 10);
    const bool indexed = end != index.c_str();
    if (!indexed) {
        const bool editable = el->hasAttribute("contenteditable") &&
                              util::toLower(el->getAttribute("contenteditable")) != "false";
        if (!editable && layout::tabIndex(el) < 0) return false;
        // Their own controls are nothing focus can go to.
        if (dom::isHtmlTag(el, "AUDIO") || dom::isHtmlTag(el, "VIDEO")) return false;
    } else if (byTab && layout::tabIndex(el) < 0) {
        return false;
    }
    return isShown(el) && !el->document()->isInert(el);
}

// The elements in `el`, or in its shadow tree when that delegates focus, in
// tree order. A shadow tree further in is its host's to look through.
std::vector<dom::Element*> lookedThrough(dom::Element* el) {
    std::vector<dom::Element*> out;
    dom::Node* top = el;
    if (dom::ShadowRoot* root = el->shadowRoot()) {
        if (!root->options().delegatesFocus) return out;
        top = root;
    }
    std::vector<dom::Node*> stack;
    const auto push = [&](dom::Node* n) {
        const auto& kids = n->childNodes();
        for (size_t i = kids.size(); i-- > 0;)
            if (kids[i]->nodeType() == dom::NodeType::Element) stack.push_back(kids[i]);
    };
    push(top);
    while (!stack.empty()) {
        dom::Node* n = stack.back();
        stack.pop_back();
        out.push_back(static_cast<dom::Element*>(n));
        push(n);
    }
    return out;
}

dom::Element* delegateIn(dom::Element* el);

dom::Element* autofocusIn(const std::vector<dom::Element*>& inside) {
    for (dom::Element* d : inside) {
        if (!d->hasAttribute("autofocus")) continue;
        if (canTakeFocus(d, false)) return d;
        if (delegatesFocus(d))
            if (dom::Element* further = delegateIn(d)) return further;
    }
    return nullptr;
}

dom::Element* delegateIn(dom::Element* el) {
    const std::vector<dom::Element*> inside = lookedThrough(el);
    if (dom::Element* wanted = autofocusIn(inside)) return wanted;
    const bool byTab = dom::isHtmlTag(el, "DIALOG");
    for (dom::Element* d : inside) {
        if (canTakeFocus(d, byTab)) return d;
        if (delegatesFocus(d))
            if (dom::Element* further = delegateIn(d)) return further;
    }
    return nullptr;
}

void bringUpToDate(dom::Document* doc) {
    if (engine::Engine* eng = hostEngine(); eng && doc) eng->flushLayoutForRead(doc);
}

}  // namespace

bool delegatesFocus(const dom::Element* el) {
    const dom::ShadowRoot* root = el ? el->shadowRoot() : nullptr;
    return root && root->options().delegatesFocus;
}

dom::Element* autofocusDelegateOf(dom::Element* el) {
    if (!el) return nullptr;
    bringUpToDate(el->document());
    return autofocusIn(lookedThrough(el));
}

dom::Element* focusDelegateOf(dom::Element* el) {
    if (!el) return nullptr;
    bringUpToDate(el->document());
    return delegateIn(el);
}

bool holdsFocusOf(const dom::Element* outer, const dom::Element* inner) {
    for (; inner; inner = shownIn(inner))
        if (inner == outer) return true;
    return false;
}

void queueFocusFixup(dom::Document* doc) {
    if (!doc) return;
    const dom::ElementHandle root(doc, doc->documentElement());
    postHostTask([root] {
        dom::Element* top = root.get();
        dom::Document* in = top ? top->document() : nullptr;
        dom::Element* active = in ? in->activeElement() : nullptr;
        if (!active || active == in->body() || active == top) return;
        bringUpToDate(in);
        if (isShown(active) && !in->isInert(active)) return;
        if (engine::Engine* eng = hostEngine()) eng->handleProgrammaticFocus(in, active, nullptr);
        in->setActiveElement(nullptr);
    });
}

}  // namespace bro::bronze_host
