// ShadowRoot's slots: which <slot> takes which child of the host, what a slot
// shows, and which slots are told that this changed (DOM 4.2.2).

#include "dom/shadow_root.h"

#include "dom/document.h"
#include "dom/element.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace bro::dom {

namespace {

ShadowRoot::SlotSignalHook g_slotSignalHook = nullptr;

void signal(Element* slot) {
    if (g_slotSignalHook && slot) g_slotSignalHook(slot);
}

// What may be assigned to a slot.
bool isSlottable(const Node* n) {
    return n->nodeType() == NodeType::Element || n->nodeType() == NodeType::Text;
}

std::string slotNameOf(const Node* child) {
    return child->nodeType() == NodeType::Element ? static_cast<const Element*>(child)->getAttribute("slot") : std::string();
}

void flattenInto(const std::vector<Node*>& nodes, std::vector<Node*>& out) {
    for (Node* n : nodes) {
        if (!isSlottable(n)) continue;
        if (ShadowRoot::isSlot(n) && static_cast<Element*>(n)->containingShadowRoot()) {
            const std::vector<Node*> shown = ShadowRoot::flattenedNodes(static_cast<Element*>(n));
            out.insert(out.end(), shown.begin(), shown.end());
        } else {
            out.push_back(n);
        }
    }
}

}  // namespace

void ShadowRoot::setSlotSignalHook(SlotSignalHook hook) { g_slotSignalHook = hook; }

bool ShadowRoot::isSlot(const Node* node) {
    if (!node || node->nodeType() != NodeType::Element) return false;
    const auto* el = static_cast<const Element*>(node);
    return el->tagName() == "SLOT" && el->ns() == Element::Namespace::HTML;
}

bool ShadowRoot::containsSlot(const Node* node) {
    if (isSlot(node)) return true;
    if (!node || node->nodeType() != NodeType::Element) return false;
    const auto& kids = node->childNodes();
    return std::any_of(kids.begin(), kids.end(), [](const Node* k) { return containsSlot(k); });
}

void ShadowRoot::collectSlots(Node* node, std::vector<Element*>& slots) const {
    if (!node || node->nodeType() != NodeType::Element) return;
    if (isSlot(node)) slots.push_back(static_cast<Element*>(node));
    // A nested host's light children are still in this tree (its own shadow
    // root is not among them).
    for (Node* child : node->childNodes()) collectSlots(child, slots);
}

std::vector<Element*> ShadowRoot::findSlots() const {
    std::vector<Element*> slots;
    for (Node* child : children_) collectSlots(child, slots);
    return slots;
}

void ShadowRoot::refreshSlotList() {
    if (slotListValid_) return;
    slots_ = findSlots();
    slotByName_.clear();
    for (size_t i = 0; i < slots_.size(); ++i) slotByName_.emplace(slots_[i]->getAttribute("name"), i);
    slotListValid_ = true;
}

Element* ShadowRoot::slotNamed(const std::string& name) {
    refreshSlotList();
    const auto it = slotByName_.find(name);
    return it != slotByName_.end() ? slots_[it->second] : nullptr;
}

void ShadowRoot::distributeSlots() {
    if (slotsValid_) return;
    refreshSlotList();
    slotAssignments_.clear();
    nodeToSlot_.clear();
    slotsValid_ = true;
    slotAssignments_.reserve(slots_.size());
    for (Element* slot : slots_) slotAssignments_.push_back({slot, {}, slot->nodeId()});
    if (!host_ || slots_.empty()) return;

    if (options_.ownTree()) {
        if (slots_.size() != 2) return;
        bool found = false;
        for (Node* child : host_->childNodes()) {
            if (!isSlottable(child)) continue;
            const bool element = child->nodeType() == NodeType::Element;
            const bool first = !found && element &&
                               static_cast<const Element*>(child)->tagName() == (options_.selectTree ? "BUTTON" : "SUMMARY");
            // (Of a <select>, only its first element is asked.)
            if (first || (options_.selectTree && element)) found = true;
            slotAssignments_[first ? 0 : 1].assignedNodes.push_back(child);
            nodeToSlot_[child] = slots_[first ? 0 : 1];
        }
        return;
    }
    if (!options_.manualSlots) {
        for (Node* child : host_->childNodes()) {
            if (!isSlottable(child)) continue;
            const auto it = slotByName_.find(slotNameOf(child));
            if (it == slotByName_.end()) continue;
            slotAssignments_[it->second].assignedNodes.push_back(child);
            nodeToSlot_[child] = slots_[it->second];
        }
        return;
    }
    if (std::none_of(slots_.begin(), slots_.end(), [](const Element* s) { return s->hasManualSlotted(); })) return;
    std::unordered_map<uint32_t, Node*> children;
    for (Node* child : host_->childNodes())
        if (isSlottable(child)) children.emplace(child->nodeId(), child);
    for (SlotAssignment& sa : slotAssignments_) {
        if (!sa.slot->hasManualSlotted()) continue;
        for (const uint32_t id : sa.slot->manualSlotted()) {
            const auto it = children.find(id);
            if (it == children.end() || !nodeToSlot_.emplace(it->second, sa.slot).second) continue;
            sa.assignedNodes.push_back(it->second);
        }
    }
}

void ShadowRoot::invalidateSlots() {
    slotListValid_ = false;
    slotsValid_ = false;
    if (!g_slotSignalHook || !host_ || options_.ownTree()) return;
    const std::vector<SlotAssignment> before = std::move(slotAssignments_);
    slotAssignments_.clear();
    distributeSlots();
    // (Compared by address and id: a slot of `before` may be gone.)
    const auto in = [](const std::vector<SlotAssignment>& list, const SlotAssignment& sa) {
        return std::find_if(list.begin(), list.end(), [&](const SlotAssignment& s) { return s.slotId == sa.slotId; });
    };
    std::vector<Element*> changed;
    for (const SlotAssignment& now : slotAssignments_) {
        const auto was = in(before, now);
        if (was != before.end() ? was->assignedNodes != now.assignedNodes : !now.assignedNodes.empty())
            changed.push_back(now.slot);
    }
    const Document* doc = host_->document();
    for (const SlotAssignment& was : before) {
        if (was.assignedNodes.empty() || in(slotAssignments_, was) != slotAssignments_.end()) continue;
        if (doc && doc->resolveNode(was.slot, was.slotId)) changed.push_back(was.slot);
    }
    for (Element* slot : changed) signal(slot);
}

void ShadowRoot::lightChildChanged(Node* child, bool added) {
    if (!child || !isSlottable(child)) return;
    if (options_.manualSlots) {
        // One that came back to its slot is there again without a word.
        if (added) slotsValid_ = false;
        else invalidateSlots();
        return;
    }
    slotsValid_ = false;
    if (g_slotSignalHook && !options_.ownTree()) signal(slotNamed(slotNameOf(child)));
}

void ShadowRoot::shadowChildChanged(Node* parent, Node* child, bool hadSlots) {
    // What a slot without assigned nodes shows is its own content.
    if (g_slotSignalHook && isSlot(parent) && assignedNodes(static_cast<Element*>(parent)).empty())
        signal(static_cast<Element*>(parent));
    if (child ? containsSlot(child) : hadSlots) invalidateSlots();
}

std::vector<Node*> ShadowRoot::assignedNodes(Element* slot) const {
    const_cast<ShadowRoot*>(this)->distributeSlots();
    for (const SlotAssignment& sa : slotAssignments_)
        if (sa.slot == slot) return sa.assignedNodes;
    return {};
}

Element* ShadowRoot::assignedSlot(Node* node) const {
    const_cast<ShadowRoot*>(this)->distributeSlots();
    const auto it = nodeToSlot_.find(node);
    return it != nodeToSlot_.end() ? it->second : nullptr;
}

std::vector<Node*> ShadowRoot::flattenedNodes(Element* slot) {
    std::vector<Node*> out;
    ShadowRoot* root = isSlot(slot) ? slot->containingShadowRoot() : nullptr;
    if (!root) return out;
    const std::vector<Node*> assigned = root->assignedNodes(slot);
    flattenInto(assigned.empty() ? slot->childNodes() : assigned, out);
    return out;
}

std::vector<Node*> ShadowRoot::composedChildren() const {
    std::vector<Node*> out;
    for (Node* n : children_) {
        if (!isSlot(n)) {
            out.push_back(n);
            continue;
        }
        const std::vector<Node*> shown = flattenedNodes(static_cast<Element*>(n));
        out.insert(out.end(), shown.begin(), shown.end());
    }
    return out;
}

void ShadowRoot::assignManually(Element* slot, const std::vector<Node*>& nodes) {
    std::vector<uint32_t> ids;
    std::unordered_set<uint32_t> named;
    std::vector<ShadowRoot*> roots;
    const auto affects = [&roots](ShadowRoot* root) {
        if (!root || std::find(roots.begin(), roots.end(), root) != roots.end()) return;
        root->distributeSlots();
        roots.push_back(root);
    };
    affects(slot->containingShadowRoot());
    for (Node* n : nodes) {
        if (named.insert(n->nodeId()).second) ids.push_back(n->nodeId());
        if (const Element* parent = n->parentElement()) affects(parent->shadowRoot());
    }
    // Each node leaves the slot that had it.
    for (ShadowRoot* root : roots) {
        for (Element* other : root->slots_) {
            if (other == slot || !other->hasManualSlotted()) continue;
            std::erase_if(other->manualSlotted(), [&named](uint32_t id) { return named.count(id) != 0; });
        }
    }
    if (!ids.empty() || slot->hasManualSlotted()) slot->manualSlotted() = std::move(ids);
    for (ShadowRoot* root : roots) {
        root->invalidateSlots();
        if (root->host()) root->host()->markStructureDirty();
    }
}

}  // namespace bro::dom
