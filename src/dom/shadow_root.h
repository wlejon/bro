#pragma once
#include "dom/event_target.h"
#include "dom/node.h"
#include <memory>
#include <string>
#include <vector>
#include <unordered_map>

namespace bro::dom {

class Element;
class Document;

class ShadowRoot : public Node {
public:
    enum class Mode { Open, Closed };

    explicit ShadowRoot(Element* host, Mode mode);
    ~ShadowRoot() override = default;

    NodeType nodeType() const override { return NodeType::DocumentFragment; }
    std::string nodeName() const override { return "#shadow-root"; }

    Element* host() const { return host_; }
    void setHost(Element* host) { host_ = host; }
    Mode mode() const { return mode_; }
    std::string modeString() const { return mode_ == Mode::Open ? "open" : "closed"; }

    // What attachShadow's init or the declaring <template> asked for.
    // `declarative`: made from markup, and not claimed by attachShadow since.
    struct Options {
        bool delegatesFocus = false, clonable = false, serializable = false, declarative = false;
    };
    Options& options() { return options_; }
    const Options& options() const { return options_; }

    // Unique scope ID for CSS encapsulation
    std::string scopeId() const { return "s" + std::to_string(nodeId()); }

    // Shadow-scoped queries (only search within shadow tree)
    Element* getElementById(const std::string& id);
    Element* querySelector(const std::string& selector);
    std::vector<Element*> querySelectorAll(const std::string& selector);

    // innerHTML for shadow root
    std::string innerHTML() const;
    void setInnerHTML(const std::string& html, Document* doc);

    // Style encapsulation
    void addStyleSheet(const std::string& cssText);
    const std::vector<std::string>& styleSheets() const { return styleSheets_; }

    // Put every <style> child that has not been registered yet into this
    // scope's sheet list AND into the document cascade, keyed on this shadow
    // root so `Cascade` only matches it against elements in this tree.
    //
    // Called from the tree itself (notifyChildListChanged in element.cpp)
    // rather than from a binding, because a shadow <style> reaches the cascade
    // exactly when it is inserted — however it was inserted. Element::
    // styleSheetAdded() is what makes a repeat call free: an element already
    // registered is skipped, so the walk can run on every child-list change.
    void registerStyleElements(Document* doc);

    // Slot distribution
    struct SlotAssignment {
        Element* slot = nullptr;
        std::vector<Node*> assignedNodes;
    };

    // Recompute slot assignments from light DOM children
    void distributeSlots();

    // Get nodes assigned to a specific slot element
    std::vector<Node*> assignedNodes(Element* slot) const;

    // Get the slot element a light DOM node is assigned to
    Element* assignedSlot(Node* node) const;

    // Get all slot elements in shadow tree
    std::vector<Element*> findSlots() const;

    // Build the composed (flattened) child list for rendering:
    // shadow tree structure with <slot> elements replaced by their assigned content
    std::vector<Node*> composedChildren() const;

    // Mark that slot distribution needs recalculating, and tell the slot
    // change hook (once until takeSlotChanges): a slot's assigned nodes may
    // have changed, which fires `slotchange` at it (DOM "signal a slot
    // change"; the host queues it as a microtask).
    void invalidateSlots();
    bool slotsValid() const { return slotsValid_; }
    using SlotChangeHook = void (*)(ShadowRoot*);
    static void setSlotChangeHook(SlotChangeHook hook);

    // The slots whose assigned nodes differ from what the last call saw
    // (the first call compares with nothing assigned), in tree order.
    std::vector<Element*> takeSlotChanges();

    // A shadow root is an event target on the composed path (C++ half; the
    // JS bindings register through it too, as for Element).
    ListenerHandle addEventListener(const std::string& type, EventCallback cb, ListenerOptions opts = {});
    bool removeEventListener(ListenerHandle handle);
    NativeListenerList* nativeListeners() const { return nativeListeners_.get(); }

private:
    void collectSlots(Node* node, std::vector<Element*>& slots) const;
    void collectElements(Node* node, const std::string& selector,
                         std::vector<Element*>& out) const;
    std::vector<Node*> composeNodes(const std::vector<Node*>& nodes) const;

    Element* host_;
    Mode mode_;
    Options options_;
    std::vector<std::string> styleSheets_;

    // Slot distribution cache
    mutable bool slotsValid_ = false;
    mutable std::vector<SlotAssignment> slotAssignments_;
    mutable std::unordered_map<Node*, Element*> nodeToSlot_;
    // What takeSlotChanges last reported, per slot; whether the hook has been
    // told since.
    std::vector<SlotAssignment> signalled_;
    bool slotChangeQueued_ = false;
    std::unique_ptr<NativeListenerList> nativeListeners_;
};

} // namespace bro::dom
