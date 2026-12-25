#include "dom/details_group.h"

#include "dom/control_state.h"
#include "dom/element.h"

#include <atomic>
#include <string>
#include <vector>

namespace bro::dom {

namespace {

DetailsToggleHook s_hook = nullptr;

// Whether any <details> was ever given a name: while none was, an insertion
// looks for no groups.
std::atomic<bool> s_named{false};

template <typename Fn>
void eachDetails(Node* root, Fn&& fn) {
    std::vector<Node*> stack{root};
    while (!stack.empty()) {
        Node* n = stack.back();
        stack.pop_back();
        if (n->nodeType() == NodeType::Element && isHtmlTag(static_cast<Element*>(n), "DETAILS"))
            fn(static_cast<Element*>(n));
        const auto& kids = n->childNodes();
        for (size_t i = kids.size(); i-- > 0;) stack.push_back(kids[i]);
    }
}

// The other open ones of its group, in tree order.
std::vector<Element*> openOthers(Element* el) {
    std::vector<Element*> out;
    const std::string name = el->getAttribute("name");
    if (name.empty()) return out;
    eachDetails(const_cast<Node*>(treeRootOf(el)), [&](Element* other) {
        if (other != el && other->hasAttribute("open") && other->getAttribute("name") == name) out.push_back(other);
    });
    return out;
}

void closeIfAnotherIsOpen(Element* el) {
    if (el->hasAttribute("open") && !openOthers(el).empty()) el->removeAttribute("open");
}

}  // namespace

void setDetailsToggleHook(DetailsToggleHook hook) { s_hook = hook; }

void noteDetailsAttribute(Element* el, std::string_view name, bool had) {
    if (name == "name") {
        s_named.store(true, std::memory_order_relaxed);
        closeIfAnotherIsOpen(el);
        return;
    }
    if (name != "open") return;
    const bool open = el->hasAttribute("open");
    if (open == had) return;
    if (s_hook) s_hook(el, had);
    if (open)
        for (Element* other : openOthers(el)) other->removeAttribute("open");
}

void noteDetailsInserted(Node* node) {
    if (!s_named.load(std::memory_order_relaxed) || !node) return;
    std::vector<Element*> found;
    eachDetails(node, [&](Element* el) {
        if (el->hasAttribute("open") && el->hasAttribute("name")) found.push_back(el);
    });
    for (Element* el : found) closeIfAnotherIsOpen(el);
}

}  // namespace bro::dom
