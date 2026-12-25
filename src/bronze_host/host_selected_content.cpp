#include "bronze_host/host_selected_content.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_custom_elements.h"
#include "bronze_host/host_node.h"
#include "bronze_host/host_runtime.h"

#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/node_handle.h"
#include "dom/selected_content.h"
#include "dom/shadow_root.h"
#include "engine/engine.h"

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

// What the microtask has to look at: selects that lost an option, and
// <selectedcontent>s that were moved.
struct Waiting {
    std::vector<dom::ElementHandle> selects;
    std::vector<dom::ElementHandle> moved;
    bool queued = false;
};
Waiting& waiting() {
    static Waiting w;
    return w;
}

// Set while the copies go in, which is no news of its own.
bool s_copying = false;

dom::Element* asElement(dom::Node* n) {
    return n && n->nodeType() == dom::NodeType::Element ? static_cast<dom::Element*>(n) : nullptr;
}

// What a copy goes without.
bool isLeftOut(dom::Node* n) {
    const dom::Element* el = asElement(n);
    if (!el) return false;
    for (const char* tag : {"SCRIPT", "FRAME", "IFRAME", "EMBED", "OBJECT"})
        if (dom::isHtmlTag(el, tag)) return true;
    return el->ns() == dom::Element::Namespace::SVG && (el->tagName() == "script" || el->tagName() == "SCRIPT");
}

void prune(dom::Document* doc, dom::Node* under) {
    const std::vector<dom::Node*> kids = under->childNodes();
    for (dom::Node* k : kids) {
        if (isLeftOut(k)) {
            under->removeChild(k);
            doc->freeUnlessRetained(k);
            continue;
        }
        prune(doc, k);
        if (dom::Element* el = asElement(k); el && el->shadowRoot()) prune(doc, el->shadowRoot());
    }
}

dom::Element* selectedOptionOf(dom::Element* select) {
    const int at = dom::selectedIndexOf(select);
    if (at < 0) return nullptr;
    const std::vector<dom::Element*> options = dom::optionsOf(select);
    return static_cast<size_t>(at) < options.size() ? options[static_cast<size_t>(at)] : nullptr;
}

bool isStale(dom::Element* select) {
    const dom::Element* option = selectedOptionOf(select);
    return select->ensureControlState().contentOption != (option ? option->nodeId() : 0u);
}

// Every child of `content` replaced by a copy of the option's, as one change.
void copyInto(dom::Element* content, dom::Element* option) {
    dom::Document* doc = content->document();
    if (!doc) return;
    dom::Node* copy = doc->createDocumentFragment();
    if (option) {
        const std::vector<dom::Node*> kids = option->childNodes();
        for (dom::Node* k : kids) {
            if (isLeftOut(k)) continue;
            if (dom::Node* made = doc->cloneNode(k, true)) copy->appendChild(made);
        }
        prune(doc, copy);
        onCustomElementCloned(copy);
    }
    hostReplaceChildren(content, copy);
    if (copy->childNodes().empty()) doc->freeUnlessRetained(copy);
}

void update(dom::Element* select, const std::vector<dom::Element*>& contents) {
    dom::Element* option = selectedOptionOf(select);
    select->ensureControlState().contentOption = option ? option->nodeId() : 0u;
    const dom::ElementHandle from(option ? option->document() : nullptr, option);
    std::vector<dom::ElementHandle> targets;
    for (dom::Element* c : contents) {
        targets.emplace_back(c->document(), c);
        std::erase_if(waiting().moved, [c](const dom::ElementHandle& h) { return h.get() == c; });
    }
    JoinedCustomReactions reactions;
    {
        struct Copying {
            bool was = std::exchange(s_copying, true);
            ~Copying() { s_copying = was; }
        } copying;
        for (const dom::ElementHandle& h : targets)
            if (dom::Element* c = h.get(); c && dom::selectShownBy(c)) copyInto(c, from.get());
    }
    reactions.finish();
}

// All of the select's, when it has any and shows one option.
void updateAll(dom::Element* select, bool onlyStale) {
    if (!select || select->hasAttribute("multiple")) return;
    const std::vector<dom::Element*> contents = dom::selectedContentsOf(select);
    if (contents.empty() || (onlyStale && !isStale(select))) return;
    update(select, contents);
}

bool isWaiting(const dom::Element* content) {
    for (const dom::ElementHandle& h : waiting().moved)
        if (h.get() == content) return true;
    return false;
}

void runWaiting() {
    Waiting& w = waiting();
    w.queued = false;
    while (!w.moved.empty()) {
        dom::Element* content = w.moved.back().get();
        w.moved.pop_back();
        if (content) updateAll(dom::selectShownBy(content), false);
    }
    for (const dom::ElementHandle& h : std::exchange(w.selects, {})) updateAll(h.get(), true);
}

void queueWaiting() {
    if (waiting().queued || !hostEngine()) return;
    waiting().queued = true;
    queueHostMicrotask([] { runWaiting(); });
}

void noteLeft(dom::Element* select) {
    if (!select) return;
    for (const dom::ElementHandle& h : waiting().selects)
        if (h.get() == select) return queueWaiting();
    waiting().selects.emplace_back(select->document(), select);
    queueWaiting();
}

void onSelectedness(dom::Element* select, dom::SelectednessNews news) {
    if (s_copying) return;
    switch (news) {
        case dom::SelectednessNews::Changed: updateAll(select, true); break;
        case dom::SelectednessNews::Single:
        case dom::SelectednessNews::Parsed: updateAll(select, false); break;
        case dom::SelectednessNews::Left: noteLeft(select); break;
    }
}

bool isPart(const dom::Element* el) {
    return dom::isHtmlTag(el, "OPTION") || dom::isHtmlTag(el, "SELECTEDCONTENT");
}

void collectParts(dom::Node* under, bool contentsOnly, std::vector<dom::ElementHandle>& out) {
    for (dom::Node* n : under->childNodes()) {
        dom::Element* el = asElement(n);
        if (!el) continue;
        if (contentsOnly ? dom::isHtmlTag(el, "SELECTEDCONTENT") : isPart(el)) out.emplace_back(el->document(), el);
        collectParts(el, contentsOnly, out);
    }
}

}  // namespace

void installSelectedContent(engine::Engine& engine) {
    dom::setSelectednessHook(&onSelectedness);
    dom::fillSelectedContents(engine.document());
}

void selectedContentConnected(dom::Element* el) {
    if (s_copying || !el || !dom::isConnected(el)) return;
    if (!dom::isHtmlTag(el, "SELECTEDCONTENT")) {
        updateAll(dom::selectOf(el), true);
        return;
    }
    dom::Element* select = dom::selectShownBy(el);
    if (!select || select->hasAttribute("multiple")) return;
    if (isStale(select) || isWaiting(el)) updateAll(select, false);
    else update(select, {el});
}

std::vector<uint32_t> selectedContentIds(dom::Node* root) {
    std::vector<uint32_t> ids;
    if (!root || !dom::selectedContentInUse()) return ids;
    std::vector<dom::ElementHandle> contents;
    collectParts(root, true, contents);
    for (const dom::ElementHandle& h : contents)
        if (const dom::Element* c = h.get()) ids.push_back(c->nodeId());
    return ids;
}

void selectedContentParsed(dom::Node* root, const std::vector<uint32_t>& before) {
    if (s_copying || !root || !dom::selectedContentInUse() || !dom::isConnected(root)) return;
    std::vector<dom::ElementHandle> parts;
    collectParts(root, false, parts);
    for (const dom::ElementHandle& h : parts) {
        dom::Element* el = h.get();
        if (el && std::find(before.begin(), before.end(), el->nodeId()) == before.end()) selectedContentConnected(el);
    }
}

void selectedContentMoved(dom::Element* el) {
    if (!el || !dom::selectedContentInUse()) return;
    // A select that was moved whole shows what it did.
    dom::Element* select = nullptr;
    for (dom::Element* p = el->parentElement(); p && !select; p = p->parentElement())
        if (dom::isHtmlTag(p, "SELECT")) select = p;
    if (!select) return;
    std::vector<dom::ElementHandle> contents;
    if (dom::isHtmlTag(el, "SELECTEDCONTENT")) contents.emplace_back(el->document(), el);
    collectParts(el, true, contents);
    for (const dom::ElementHandle& h : contents) {
        dom::Element* c = h.get();
        if (c && dom::selectShownBy(c) == select && !isWaiting(c)) waiting().moved.push_back(h);
    }
    noteLeft(select);
}

}  // namespace bro::bronze_host
