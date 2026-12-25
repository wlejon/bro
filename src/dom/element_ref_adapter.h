#pragma once

#include "css/container_query.h"
#include "css/selector.h"
#include "dom/animated_class.h"
#include "dom/base_select.h"
#include "dom/control_state.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/element_state.h"
#include "dom/forced_state.h"
#include "dom/namespaced_attributes.h"
#include "dom/node.h"
#include "dom/node_handle.h"
#include "dom/scroll_controls.h"
#include "dom/shadow_root.h"
#include "dom/view_transition.h"
#include <string>
#include <string_view>
#include <span>
#include <vector>
#include <unordered_map>

namespace bro::dom {

// Adapts bro::dom::Element to htmlayout::css::ElementRef for selector matching
// and style resolution. Adapters are lightweight wrappers created on demand.
class ElementRefAdapter : public htmlayout::css::ElementRef {
public:
    explicit ElementRefAdapter(dom::Element* elem) : elem_(elem) {}

    dom::Element* element() const { return elem_; }

    std::string_view tagName() const override {
        return elem_ ? std::string_view{elem_->tagName()} : std::string_view{};
    }

    bool isMathML() const override { return elem_ && elem_->ns() == dom::Element::Namespace::MathML; }

    std::string_view id() const override {
        return elem_ ? std::string_view{elem_->id()} : std::string_view{};
    }

    std::string_view className() const override {
        if (!elem_) return {};
        if (!inDomQuery_ && animatedClassCount.load(std::memory_order_relaxed) > 0)
            if (const std::string* animated = animatedClassOf(elem_)) return *animated;
        return elem_->className();
    }

    // Element::getAttribute / hasAttribute, without building a std::string
    // for the name: "style" lives in the StyleProxy, every other attribute in
    // the element's flat map, which a view can search directly.
    std::string_view getAttribute(std::string_view name) const override {
        if (!elem_) return {};
        if (name == "style") return std::string_view{elem_->getAttribute("style")};
        const auto& attrs = elem_->attributes();
        auto it = attrs.findView(name);
        return it != attrs.end() ? std::string_view{it->second} : std::string_view{};
    }

    bool hasAttribute(std::string_view name) const override {
        if (!elem_) return false;
        if (name == "style") return elem_->hasAttribute("style");
        const auto& attrs = elem_->attributes();
        return attrs.findView(name) != attrs.end();
    }

    // The attributes in the element's map (never "style", which the cascade
    // takes as inline style).
    bool forEachAttribute(AttributeVisitor fn, void* ctx) const override {
        if (!elem_) return true;
        for (const auto& [k, v] : elem_->attributes()) fn(ctx, k, v);
        return true;
    }

    ElementRef* parent() const override {
        if (!elem_) return nullptr;
        auto* p = elem_->parentElement();
        if (!p) {
            // If the parent is a ShadowRoot (not an Element), cross to the shadow host.
            // This allows :host(...) descendant selectors to walk up to the host.
            // A plain DocumentFragment (template content, createDocumentFragment)
            // shares the node type, so the cast has to be checked. A DOM query
            // (ScopingRootGuard) stays inside its own tree, as the selector
            // APIs specify; only the cascade crosses to the host.
            auto* parentNode = elem_->parentNode();
            if ((!inDomQuery_ || queryCrossesHost_) && parentNode &&
                parentNode->nodeType() == dom::NodeType::DocumentFragment) {
                auto* sr = dynamic_cast<dom::ShadowRoot*>(parentNode);
                if (sr && sr->host()) return getOrCreate(sr->host());
            }
            return nullptr;
        }
        return getOrCreate(p);
    }

    std::span<ElementRef* const> children() const override {
        childrenView_.clear();
        if (!elem_) return {};
        for (auto* child : elem_->children()) {
            childrenView_.push_back(getOrCreate(child));
        }
        return std::span<ElementRef* const>{childrenView_.data(), childrenView_.size()};
    }

    // The elements under its parent node, be that a shadow root (whose host is
    // what parent() answers) or a fragment.
    std::span<ElementRef* const> siblings() const override {
        siblingsView_.clear();
        if (!elem_ || !elem_->parentNode()) return {};
        appendElements(elem_->parentNode(), siblingsView_);
        return std::span<ElementRef* const>{siblingsView_.data(), siblingsView_.size()};
    }
    std::span<ElementRef* const> shadowChildren() const override {
        shadowView_.clear();
        if (!elem_ || !elem_->shadowRoot()) return {};
        appendElements(elem_->shadowRoot(), shadowView_);
        return std::span<ElementRef* const>{shadowView_.data(), shadowView_.size()};
    }

    bool inNamespace(std::string_view uri) const override {
        if (!elem_) return false;
        if (elem_->ns() == dom::Element::Namespace::HTML) return uri == dom::Element::kHtmlNamespace;
        return elem_->namespaceURI() == uri;
    }
    bool attributeInNamespace(std::string_view uri, std::string_view name, std::string& value) const override {
        if (!elem_) return false;
        for (AttributeEntry& a : allAttributes(elem_)) {
            if (a.ns != uri || attributeLocalName(a.ns, a.name) != name) continue;
            value = std::move(a.value);
            return true;
        }
        return false;
    }

    // What :empty asks. A text node with no data does not count (Selectors:
    // "texts with data of zero length do not affect emptiness").
    bool hasTextChildren() const override {
        if (!elem_) return false;
        for (auto* node : elem_->childNodes()) {
            if (node->nodeType() == dom::NodeType::Text &&
                !static_cast<const dom::TextNode*>(node)->data().empty())
                return true;
        }
        return false;
    }

    int childIndex() const override {
        if (!elem_ || !elem_->parentNode()) return 0;
        auto& siblings = elem_->parentNode()->childNodes();
        int idx = 0;
        for (auto* sib : siblings) {
            if (sib->nodeType() != dom::NodeType::Element) continue;
            if (sib == elem_) return idx;
            idx++;
        }
        return 0;
    }

    int childIndexOfType() const override {
        if (!elem_ || !elem_->parentNode()) return 0;
        auto& siblings = elem_->parentNode()->childNodes();
        int idx = 0;
        for (auto* sib : siblings) {
            if (sib->nodeType() != dom::NodeType::Element) continue;
            auto* sibEl = static_cast<dom::Element*>(sib);
            if (sibEl == elem_) return idx;
            if (sibEl->tagName() == elem_->tagName()) idx++;
        }
        return 0;
    }

    int siblingCount() const override {
        if (!elem_ || !elem_->parentNode()) return 1;
        int count = 0;
        for (auto* sib : elem_->parentNode()->childNodes()) {
            if (sib->nodeType() == dom::NodeType::Element) count++;
        }
        return count;
    }

    int siblingCountOfType() const override {
        if (!elem_ || !elem_->parentNode()) return 1;
        int count = 0;
        for (auto* sib : elem_->parentNode()->childNodes()) {
            if (sib->nodeType() != dom::NodeType::Element) continue;
            if (static_cast<dom::Element*>(sib)->tagName() == elem_->tagName()) count++;
        }
        return count;
    }

    static dom::Node* composedParentNode(dom::Node* node) {
        if (!node) return nullptr;
        if (node->nodeType() == dom::NodeType::DocumentFragment) {
            if (auto* sr = dynamic_cast<dom::ShadowRoot*>(node)) return sr->host();
        }
        return node->parentNode();
    }

    // Made to match by a DevTools client (forced_state.h).
    bool forced(ForcedState state) const { return elem_ && isForced(elem_, elem_->nodeId(), state); }

    bool isHovered() const override {
        if (forced(kForcedHover)) return true;
        dom::Element* hovered = hoveredElement_.get();
        if (!elem_ || !hovered) return false;
        for (dom::Node* node = hovered; node; node = composedParentNode(node)) {
            if (node == elem_) return true;
        }
        return false;
    }
    // The focused element, and the hosts of the shadow trees it is in.
    bool isFocused() const override {
        if (!elem_) return false;
        if (forced(kForcedFocus)) return true;
        const dom::Element* active = focusedIn(elem_->document());
        if (!active || elem_ == active) return active != nullptr;
        if (!elem_->hasShadow()) return false;
        for (const dom::ShadowRoot* root = active->containingShadowRoot(); root && root->host();
             root = root->host()->containingShadowRoot()) {
            if (root->host() == elem_) return true;
        }
        return false;
    }
    bool isActive() const override { return elem_ && (elem_ == activeElement_.get() || forced(kForcedActive)); }

    bool isLink() const override {
        if (!elem_) return false;
        std::string tag = elem_->tagName();
        return (tag == "A" || tag == "a" || tag == "AREA" || tag == "area") &&
               elem_->hasAttribute("href");
    }
    bool isVisited() const override { return false; } // no visit tracking

    bool isFocusWithin() const override {
        if (!elem_ || !elem_->document()) return false;
        if (forced(kForcedFocusWithin)) return true;
        auto* active = focusedIn(elem_->document());
        if (!active) return false;
        dom::Node* node = active;
        while (node) {
            if (node == elem_) return true;
            node = composedParentNode(node);
        }
        return false;
    }
    bool isFocusVisible() const override {
        return forced(kForcedFocusVisible) || (isFocused() && elem_->document()->focusVisible());
    }

    // Container queries — type/name come from the element's computed style,
    // sizes from its last layout box. Style resolution runs before layout, so
    // the consumer must re-resolve styles once after layout when container
    // queries are in use (the sizes here are one layout pass behind).
    std::string_view containerType() const override {
        if (!elem_) return "none";
        const auto& cs = elem_->computedStyle();
        auto it = cs.find("container-type");
        if (it == cs.end() || it->second.empty()) return "none";
        return it->second;
    }
    std::string_view containerName() const override {
        if (!elem_) return "";
        const auto& cs = elem_->computedStyle();
        auto it = cs.find("container-name");
        if (it == cs.end() || it->second == "none") return "";
        return it->second;
    }
    float containerInlineSize() const override {
        return elem_ ? elem_->layoutBox().contentRect.width : 0.0f;
    }
    float containerBlockSize() const override {
        return elem_ ? elem_->layoutBox().contentRect.height : 0.0f;
    }
    // style() container queries against a container other than the parent
    // (a named one, or one further up): its computed value, which the cascade
    // has already resolved because ancestors resolve first. A custom property
    // is read as the container sees it, its own or inherited.
    bool computedStyleValue(std::string_view property, std::string& out) const override {
        out.clear();
        if (!elem_) return false;
        if (property.starts_with(htmlayout::css::kScrollStatePrefix)) {
            out = scrollStateOf(elem_, property.substr(htmlayout::css::kScrollStatePrefix.size()));
            return true;
        }
        const auto& cs = elem_->computedStyle();
        const std::string* v = nullptr;
        if (htmlayout::css::ComputedStyle::isCustom(property)) {
            v = cs.customProperty(property);
        } else if (auto it = cs.find(property); it != cs.end()) {
            v = &it->second;
        }
        if (v) out = *v;
        return true;
    }

    bool isChecked() const override {
        if (isHtmlTag(elem_, "OPTION")) return isSelected(elem_);
        if (!isHtmlTag(elem_, "INPUT")) return false;
        const InputKind kind = inputKindOf(elem_);
        return (kind == InputKind::Checkbox || kind == InputKind::Radio) && dom::isChecked(elem_);
    }
    // A ::scroll-button() is an element, which matches :disabled by its
    // attribute; a ::scroll-marker, or a link in a scroll-target-group, may
    // be the one scrolled to.
    bool isInState(std::string_view name) const override { return inScrollTargetState(elem_, name); }
    bool isDisabled() const override {
        if (isScrollControl(elem_)) return elem_->hasAttribute("disabled");
        if (!canBeDisabled(elem_)) return false;
        if (elem_->hasAttribute("disabled")) return true;
        if (isHtmlTag(elem_, "OPTION")) return isOptionDisabled(elem_);
        // A control in a <fieldset disabled>.
        return !isHtmlTag(elem_, "OPTGROUP") && isDisabledControl(elem_);
    }
    bool isEnabled() const override { return (isScrollControl(elem_) || canBeDisabled(elem_)) && !isDisabled(); }

    bool isRequired() const override { return canBeRequired() && elem_->hasAttribute("required"); }
    bool isOptional() const override {
        return (isHtmlTag(elem_, "INPUT") || isHtmlTag(elem_, "SELECT") || isHtmlTag(elem_, "TEXTAREA")) && !isRequired();
    }
    int validity() const override { return elem_ ? elem_->currentValidity().state : 0; }
    int range() const override { return elem_ ? elem_->currentValidity().range : 0; }
    bool userTouched() const override { return elem_ && elem_->userTouched(); }
    // (Two are bro's own, for the user agent style sheet: base_select.h.)
    bool hasCustomState(std::string_view name) const override {
        return name == "-x-base"        ? inBaseSelect(elem_)
               : name == "-x-base-list" ? inBaseListBox(elem_)
                                        : dom::hasCustomState(elem_, name);
    }
    bool isPickerOpen() const override { return dom::isPickerOpen(elem_); }

    // :defined: every element but one that names a custom element whose class
    // has not made it one.
    bool isDefined() const override {
        if (!elem_ || elem_->customDefined() || elem_->ns() != dom::Element::Namespace::HTML) return true;
        return elem_->tagName().find('-') == std::string::npos && !elem_->hasAttribute("is");
    }

    bool isReadOnly() const override { return elem_ && !dom::isReadWrite(elem_); }
    bool isReadWrite() const override { return dom::isReadWrite(elem_); }
    bool isPlaceholderShown() const override { return showsPlaceholder(elem_); }
    bool isIndeterminate() const override { return matchesIndeterminate(elem_); }

    bool isDefault() const override { return isDefaultControl(elem_); }
    bool hasSlotted() const override { return slotIsFilled(elem_); }
    bool isRightToLeft() const override { return dom::isRightToLeft(elem_); }
    uint64_t identity() const override { return elem_ ? elem_->nodeId() : 0; }

    bool isTarget() const override {
        return elem_ && elem_->document() && (elem_->document()->targetElement() == elem_ || forced(kForcedTarget));
    }

    // :modal — a top-layer entry that blocks the rest of the document (a
    // dialog opened with showModal()).
    bool isModal() const override {
        if (!elem_ || !elem_->document()) return false;
        for (const auto& e : elem_->document()->topLayer()) {
            if (e.element == elem_) return e.modal;
        }
        return false;
    }

    bool isPopoverOpen() const override {
        if (!elem_ || !elem_->document()) return false;
        for (const auto& e : elem_->document()->topLayer())
            if (e.element == elem_) return e.popover;
        return false;
    }

    bool isFullscreen() const override {
        return elem_ && elem_->document() && elem_->document()->isFullscreen(elem_);
    }

    // :active-view-transition and :active-view-transition-type() match the
    // document element (dom/view_transition.h).
    bool inActiveViewTransition() const override {
        return isDocumentElement() && dom::hasActiveViewTransition(elem_->document());
    }
    bool hasViewTransitionType(std::string_view type) const override {
        return isDocumentElement() && dom::activeViewTransitionHasType(elem_->document(), type);
    }

    void* scope() const override {
        if (!elem_) return nullptr;
        return static_cast<void*>(elem_->containingShadowRoot());
    }

    void* shadowRoot() const override {
        if (!elem_) return nullptr;
        return static_cast<void*>(elem_->shadowRoot());
    }

    ElementRef* assignedSlot() const override {
        if (!elem_) return nullptr;
        // An element is slotted if its parent is a shadow host
        auto* parent = elem_->parentElement();
        if (!parent || !parent->hasShadow()) return nullptr;
        auto* sr = parent->shadowRoot();
        if (!sr) return nullptr;
        auto* slot = sr->assignedSlot(elem_);
        if (!slot) return nullptr;
        return getOrCreate(slot);
    }

    std::string_view partName() const override {
        if (!elem_) return {};
        return std::string_view{elem_->getAttribute("part")};
    }

    // :scope. The cascade leaves it the root element (htmlayout's default);
    // querySelector / querySelectorAll / matches / closest name the element
    // they were called on for the duration of the match (ScopingRootGuard).
    bool isScopingRoot() const override {
        if (hasScopingRoot_) return scopingRoot_ != nullptr && elem_ == scopingRoot_;
        return ElementRef::isScopingRoot();
    }

    // A DOM query (querySelector/All, matches, closest) for its duration:
    // names `el` as :scope (null: no element is, as for a shadow root or a
    // fragment), and keeps combinators inside the element's own tree rather
    // than walking from a shadow tree out to its host — `div span` inside a
    // shadow tree must not match through a <div> host. A selector naming
    // :host / :host-context still reaches the host, which is what those
    // pseudo-classes test (htmlayout matches :host on any shadow host).
    // Restores the previous state when destroyed (a matches() nested in
    // another query, say).
    class ScopingRootGuard {
    public:
        ScopingRootGuard(dom::Element* el, std::string_view selectorText)
            : prev_(scopingRoot_), prevInQuery_(inDomQuery_),
              prevHasRoot_(hasScopingRoot_), prevCrosses_(queryCrossesHost_) {
            scopingRoot_ = el;
            hasScopingRoot_ = true;
            inDomQuery_ = true;
            queryCrossesHost_ = selectorText.find(":host") != std::string_view::npos;
        }
        ~ScopingRootGuard() {
            scopingRoot_ = prev_;
            hasScopingRoot_ = prevHasRoot_;
            inDomQuery_ = prevInQuery_;
            queryCrossesHost_ = prevCrosses_;
        }
        ScopingRootGuard(const ScopingRootGuard&) = delete;
        ScopingRootGuard& operator=(const ScopingRootGuard&) = delete;
    private:
        dom::Element* prev_;
        bool prevInQuery_;
        bool prevHasRoot_;
        bool prevCrosses_;
    };

    // Global state setters (called by Engine before style resolution)
    static void setHoveredElement(dom::Element* el) { hoveredElement_.assign(el ? el->document() : nullptr, el); }
    static void setActiveElement(dom::Element* el) { activeElement_.assign(el ? el->document() : nullptr, el); }

    // Clear the adapter cache (call between frames or after DOM mutations)
    static void clearCache() { cache_.clear(); }

    // Get or create an adapter for an element
    static ElementRefAdapter* getOrCreate(dom::Element* elem) {
        auto it = cache_.find(elem);
        if (it != cache_.end()) return it->second.get();
        auto adapter = std::make_unique<ElementRefAdapter>(elem);
        auto* raw = adapter.get();
        cache_[elem] = std::move(adapter);
        return raw;
    }

private:
    static void appendElements(const dom::Node* parent, std::vector<ElementRef*>& out) {
        for (auto* node : parent->childNodes())
            if (node->nodeType() == dom::NodeType::Element) out.push_back(getOrCreate(static_cast<dom::Element*>(node)));
    }
    // What has the focus: the body only when it can take it, not where it
    // merely stands for nothing having it (document.activeElement).
    static dom::Element* focusedIn(const dom::Document* doc) {
        dom::Element* active = doc ? doc->activeElement() : nullptr;
        return active && active == doc->body() && !active->hasAttribute("tabindex") ? nullptr : active;
    }
    bool canBeRequired() const {
        return isHtmlTag(elem_, "SELECT") || isHtmlTag(elem_, "TEXTAREA") ||
               (isHtmlTag(elem_, "INPUT") && requiredApplies(inputKindOf(elem_)));
    }
    bool isDocumentElement() const {
        return elem_ && elem_->document() && elem_->document()->documentElement() == elem_;
    }

    dom::Element* elem_;
    mutable std::vector<ElementRef*> childrenView_, siblingsView_, shadowView_;

    static inline thread_local dom::ElementHandle hoveredElement_{};
    static inline thread_local dom::ElementHandle activeElement_{};
    static inline thread_local dom::Element* scopingRoot_ = nullptr;
    static inline thread_local bool hasScopingRoot_ = false;
    static inline thread_local bool inDomQuery_ = false;
    static inline thread_local bool queryCrossesHost_ = false;
    static inline thread_local std::unordered_map<dom::Element*, std::unique_ptr<ElementRefAdapter>> cache_;
};

} // namespace bro::dom
