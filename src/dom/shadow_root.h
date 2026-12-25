#pragma once
#include "dom/event_target.h"
#include "dom/node.h"
#include <cstdint>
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
        bool manualSlots = false;  // slotAssignment: "manual"
        // bro's own tree of a <details> (details_content.h): its first slot
        // takes the first <summary>, its second everything else.
        bool summarySlot = false;
        // bro's own tree of a <select> (base_select.h): its first slot takes
        // the first element when that is a <button>, its second everything
        // else. `selectInUse`: the select is laid out from it; `selectList`: as
        // a list box.
        bool selectTree = false, selectInUse = false, selectList = false;
        // bro's own tree of the boxes laid out beside its host, not in it
        // (scroll_controls.h). No element's shadowRoot() answers it.
        bool beside = false;
        bool ownTree() const { return summarySlot || selectTree || beside; }
        // Its custom element registry (custom_registry.h), and whether having
        // none is what its markup asked for, which adoption then keeps.
        bool keepNullRegistry = false;
        uint64_t registry = 0;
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

    // Slot distribution. An element of the host's children goes to the first
    // <slot> its `slot` names, a text node to the first without a name; with
    // manual slots each goes to the one whose assign() named it last.
    struct SlotAssignment {
        Element* slot = nullptr;
        std::vector<Node*> assignedNodes;
        uint32_t slotId = 0;
    };

    // Recompute slot assignments from light DOM children, if they are stale.
    void distributeSlots();

    // An HTML <slot>: one that takes part when it is in a shadow tree.
    static bool isSlot(const Node* node);
    // The nodes a slot shows (DOM "find flattened slottables"): its assigned
    // ones or its own content, with the slots among them replaced by theirs.
    static std::vector<Node*> flattenedNodes(Element* slot);
    // slot.assign(...nodes).
    static void assignManually(Element* slot, const std::vector<Node*>& nodes);

    // Get nodes assigned to a specific slot element
    std::vector<Node*> assignedNodes(Element* slot) const;

    // Get the slot element a light DOM node is assigned to
    Element* assignedSlot(Node* node) const;

    // Get all slot elements in shadow tree
    std::vector<Element*> findSlots() const;

    // Build the composed (flattened) child list for rendering:
    // shadow tree structure with <slot> elements replaced by their assigned content
    std::vector<Node*> composedChildren() const;

    // Slots came, went or were renamed, or the host's children were replaced:
    // assigns anew, and signals the slots whose nodes changed (DOM "assign
    // slottables for a tree").
    void invalidateSlots();
    // One child of the host came or went. Costs a lookup; the assignment is
    // worked out when read.
    void lightChildChanged(Node* child, bool added);
    // A change under `parent`, which is in this tree: `child` came or went, or
    // for null the children were replaced (`hadSlots`: slots among them).
    void shadowChildChanged(Node* parent, Node* child, bool hadSlots = false);
    static bool containsSlot(const Node* node);

    bool slotsValid() const { return slotsValid_; }
    // Told each slot that is signalled a change: the host fires `slotchange`
    // at it in a microtask.
    using SlotSignalHook = void (*)(Element* slot);
    static void setSlotSignalHook(SlotSignalHook hook);

    // A shadow root is an event target on the composed path (C++ half; the
    // JS bindings register through it too, as for Element).
    ListenerHandle addEventListener(const std::string& type, EventCallback cb, ListenerOptions opts = {});
    bool removeEventListener(ListenerHandle handle);
    NativeListenerList* nativeListeners() const { return nativeListeners_.get(); }

private:
    void collectSlots(Node* node, std::vector<Element*>& slots) const;
    void collectElements(Node* node, const std::string& selector,
                         std::vector<Element*>& out) const;

    Element* host_;
    Mode mode_;
    Options options_;
    std::vector<std::string> styleSheets_;

    // The slots in tree order and the first of each name (by its index), read
    // from the tree when slotListValid_ is down.
    void refreshSlotList();
    Element* slotNamed(const std::string& name);
    std::vector<Element*> slots_;
    std::unordered_map<std::string, size_t> slotByName_;
    bool slotListValid_ = false;

    // Slot distribution cache
    mutable bool slotsValid_ = false;
    mutable std::vector<SlotAssignment> slotAssignments_;
    mutable std::unordered_map<Node*, Element*> nodeToSlot_;
    std::unique_ptr<NativeListenerList> nativeListeners_;
};

} // namespace bro::dom
