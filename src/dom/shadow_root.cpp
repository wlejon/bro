#include "dom/shadow_root.h"
#include "dom/element.h"
#include "dom/document.h"
#include "dom/text_node.h"
#include "dom/comment_node.h"

#include <sstream>
#include <algorithm>
#include <cctype>

namespace bro::dom {

ShadowRoot::ShadowRoot(Element* host, Mode mode)
    : host_(host), mode_(mode) {}

// ---------------------------------------------------------------------------
// Shadow-scoped queries
// ---------------------------------------------------------------------------

static Element* findByIdSubtree(Node* node, const std::string& id) {
    if (!node || node->nodeType() != NodeType::Element) return nullptr;
    auto* elem = static_cast<Element*>(node);
    if (elem->id() == id) return elem;
    // Walk light-DOM children (same tree scope); never descends into elem->shadowRoot().
    for (Node* child : elem->childNodes()) {
        if (Element* hit = findByIdSubtree(child, id)) return hit;
    }
    return nullptr;
}

Element* ShadowRoot::getElementById(const std::string& id) {
    for (auto* child : children_) {
        if (Element* hit = findByIdSubtree(child, id)) return hit;
    }
    return nullptr;
}

Element* ShadowRoot::querySelector(const std::string& selector) {
    std::vector<Element*> results;
    Element::querySelectorAllUnder(this, selector, results, /*firstOnly=*/true);
    return results.empty() ? nullptr : results[0];
}

std::vector<Element*> ShadowRoot::querySelectorAll(const std::string& selector) {
    std::vector<Element*> results;
    Element::querySelectorAllUnder(this, selector, results);
    return results;
}

void ShadowRoot::collectElements(Node* node, const std::string& selector,
                                  std::vector<Element*>& out) const {
    if (!node || node->nodeType() != NodeType::Element) return;
    auto* elem = static_cast<Element*>(node);
    if (elem->matchesSimple(selector)) {
        out.push_back(elem);
    }
    // Walk light-DOM children in this tree scope (never crosses into nested shadowRoot()).
    for (auto* child : elem->childNodes()) {
        collectElements(child, selector, out);
    }
}

// ---------------------------------------------------------------------------
// innerHTML
// ---------------------------------------------------------------------------

std::string ShadowRoot::innerHTML() const {
    std::ostringstream oss;
    for (const auto* child : children_) {
        if (child->nodeType() == NodeType::Text) {
            auto* text = static_cast<const TextNode*>(child);
            oss << text->data();
        } else if (child->nodeType() == NodeType::Comment) {
            auto* comment = static_cast<const CommentNode*>(child);
            oss << "<!--" << comment->data() << "-->";
        } else if (child->nodeType() == NodeType::Element) {
            auto* elem = static_cast<const Element*>(child);
            oss << elem->outerHTML();
        }
    }
    return oss.str();
}

void ShadowRoot::setInnerHTML(const std::string& html, Document* doc) {
    // Clear existing children. The layout tree holds them until it is built
    // again, and the frame's drain frees what freeNode queued unless the
    // structure is dirty: so it is marked here, not left to the appends
    // below (an empty string appends nothing, and the layout read after it
    // walked freed boxes).
    const bool hadChildren = !children_.empty();
    if (doc) {
        doc->releaseChildrenPreservingElements(this);
    } else {
        for (auto* child : children_) child->setParent(nullptr);
        children_.edit().clear();
    }
    if (hadChildren && host_) host_->markStructureDirty();
    if (doc) doc->forgetShadowScope(this, /*keepAdopted=*/true);
    styleSheets_.clear();
    invalidateSlots();

    if (html.empty() || !doc) return;

    // Parse HTML via the document's parseInnerHTML mechanism.
    // We create a temporary element, parse into it, then steal its children.
    auto* temp = doc->createElement("div");
    doc->parseInnerHTML(temp, html);

    // Move children from temp to shadow root
    auto kids = temp->childNodes();
    for (auto* child : kids) {
        child->setParent(nullptr);
    }
    temp->takeChildren();

    for (auto* child : kids) {
        appendChild(child);
    }
    // <style> children are registered once, here — appendChild's own notice
    // (notifyChildListChanged) already called registerStyleElements for each
    // insertion, and the styleSheetAdded flag makes this last sweep a no-op
    // unless a <style> arrived with its text after the fact. Collecting the
    // text a second time here is what used to double every shadow sheet.
    registerStyleElements(doc);

    // Free the temp element
    doc->freeNode(temp);
}

// ---------------------------------------------------------------------------
// Style encapsulation — scope CSS selectors
// ---------------------------------------------------------------------------

void ShadowRoot::addStyleSheet(const std::string& cssText) {
    styleSheets_.push_back(cssText);
}

void ShadowRoot::registerStyleElements(Document* doc) {
    std::vector<Node*> stack(children_.rbegin(), children_.rend());
    while (!stack.empty()) {
        Node* node = stack.back();
        stack.pop_back();
        if (!node || node->nodeType() != NodeType::Element) continue;
        auto* elem = static_cast<Element*>(node);
        const std::string& tag = elem->tagName();
        if (tag == "STYLE" || tag == "style") {
            if (!elem->styleSheetAdded()) {
                std::string css = elem->textContent();
                if (!css.empty()) {
                    elem->setStyleSheetAdded(true);
                    styleSheets_.push_back(css);
                    if (doc) doc->addShadowStylesheet(this, css, elem);
                }
            }
            continue;
        }
        const auto& kids = elem->childNodes();
        for (auto it = kids.rbegin(); it != kids.rend(); ++it) stack.push_back(*it);
    }
}

// ---------------------------------------------------------------------------
// Slot distribution
// ---------------------------------------------------------------------------

void ShadowRoot::collectSlots(Node* node, std::vector<Element*>& slots) const {
    if (!node) return;
    if (node->nodeType() == NodeType::Element) {
        auto* elem = static_cast<Element*>(node);
        if (elem->tagName() == "SLOT") {
            slots.push_back(elem);
        }
        // A nested host's light children are still in this tree (its own
        // shadow root is not among them).
        for (auto* child : elem->childNodes()) {
            collectSlots(child, slots);
        }
    }
}

void ShadowRoot::distributeSlots() {
    if (slotsValid_) return;

    slotAssignments_.clear();
    nodeToSlot_.clear();

    // Find all <slot> elements in shadow tree
    std::vector<Element*> slots;
    for (auto* child : children_) {
        collectSlots(child, slots);
    }

    if (slots.empty()) {
        slotsValid_ = true;
        return;
    }

    // Create assignment entries
    for (auto* slot : slots) {
        SlotAssignment sa;
        sa.slot = slot;
        slotAssignments_.push_back(sa);
    }

    // Distribute host's light DOM children to slots
    if (!host_) {
        slotsValid_ = true;
        return;
    }

    Element* defaultSlot = nullptr;
    std::unordered_map<std::string, size_t> namedSlots;

    for (size_t i = 0; i < slotAssignments_.size(); i++) {
        auto* slot = slotAssignments_[i].slot;
        std::string slotName = slot->getAttribute("name");
        if (slotName.empty()) {
            if (!defaultSlot) defaultSlot = slot;
        } else {
            namedSlots.emplace(slotName, i);
        }
    }

    for (auto* child : host_->childNodes()) {
        std::string assignedName;
        if (child->nodeType() == NodeType::Element) {
            assignedName = static_cast<Element*>(child)->getAttribute("slot");
        }

        if (!assignedName.empty()) {
            // Named slot
            auto it = namedSlots.find(assignedName);
            if (it != namedSlots.end()) {
                slotAssignments_[it->second].assignedNodes.push_back(child);
                nodeToSlot_[child] = slotAssignments_[it->second].slot;
            }
        } else if (defaultSlot) {
            // Default slot
            for (auto& sa : slotAssignments_) {
                if (sa.slot == defaultSlot) {
                    sa.assignedNodes.push_back(child);
                    nodeToSlot_[child] = defaultSlot;
                    break;
                }
            }
        }
    }

    slotsValid_ = true;
}

namespace {
ShadowRoot::SlotChangeHook g_slotChangeHook = nullptr;
}

void ShadowRoot::setSlotChangeHook(SlotChangeHook hook) {
    g_slotChangeHook = hook;
}

void ShadowRoot::invalidateSlots() {
    slotsValid_ = false;
    if (slotChangeQueued_ || !g_slotChangeHook || !host_) return;
    slotChangeQueued_ = true;
    g_slotChangeHook(this);
}

std::vector<Element*> ShadowRoot::takeSlotChanges() {
    slotChangeQueued_ = false;
    distributeSlots();
    std::vector<Element*> changed;
    for (const SlotAssignment& now : slotAssignments_) {
        auto before = std::find_if(signalled_.begin(), signalled_.end(),
                                   [&](const SlotAssignment& s) { return s.slot == now.slot; });
        const bool same = before != signalled_.end() ? before->assignedNodes == now.assignedNodes
                                                     : now.assignedNodes.empty();
        if (!same) changed.push_back(now.slot);
    }
    signalled_ = slotAssignments_;
    return changed;
}

ListenerHandle ShadowRoot::addEventListener(const std::string& type, EventCallback cb, ListenerOptions opts) {
    if (!cb) return ListenerHandle{};
    if (!nativeListeners_) nativeListeners_ = std::make_unique<NativeListenerList>();
    return nativeListeners_->add(type, std::move(cb), opts);
}

bool ShadowRoot::removeEventListener(ListenerHandle handle) {
    return nativeListeners_ && nativeListeners_->remove(handle);
}

std::vector<Node*> ShadowRoot::assignedNodes(Element* slot) const {
    const_cast<ShadowRoot*>(this)->distributeSlots();
    for (auto& sa : slotAssignments_) {
        if (sa.slot == slot) return sa.assignedNodes;
    }
    return {};
}

Element* ShadowRoot::assignedSlot(Node* node) const {
    const_cast<ShadowRoot*>(this)->distributeSlots();
    auto it = nodeToSlot_.find(node);
    return (it != nodeToSlot_.end()) ? it->second : nullptr;
}

std::vector<Element*> ShadowRoot::findSlots() const {
    std::vector<Element*> slots;
    for (auto* child : children_) {
        collectSlots(child, slots);
    }
    return slots;
}

std::vector<Node*> ShadowRoot::composedChildren() const {
    // The composed tree is the shadow tree, but with <slot> elements
    // replaced by their assigned nodes (or fallback content if no assignments)
    const_cast<ShadowRoot*>(this)->distributeSlots();
    return composeNodes(children_.nodes());
}

std::vector<Node*> ShadowRoot::composeNodes(const std::vector<Node*>& nodes) const {
    std::vector<Node*> result;
    for (auto* node : nodes) {
        if (node->nodeType() == NodeType::Element) {
            auto* elem = static_cast<Element*>(node);
            if (elem->tagName() == "SLOT") {
                // Replace <slot> with assigned nodes, or fallback to slot's children
                auto assigned = assignedNodes(elem);
                if (!assigned.empty()) {
                    for (auto* n : assigned)
                        result.push_back(n);
                } else {
                    // Fallback: use slot's own children
                    for (auto* child : elem->childNodes())
                        result.push_back(child);
                }
                continue;
            }
        }
        result.push_back(node);
    }
    return result;
}

} // namespace bro::dom
