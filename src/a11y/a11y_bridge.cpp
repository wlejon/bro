#include "a11y/a11y_bridge.h"
#include "dom/control_state.h"
#include "dom/document.h"
#include "dom/element.h"
#include "dom/element_internals.h"
#include "dom/element_geometry.h"
#include "dom/node.h"
#include "dom/accessibility.h"

#include <broa11y/api.h>

#include "util/time.h"

#include <algorithm>
#include <cctype>

namespace bro::a11y {

AccessibilityBridge::AccessibilityBridge() = default;

AccessibilityBridge::~AccessibilityBridge() {
    shutdown();
}

bool AccessibilityBridge::initialize(dom::Document* document, void* nativeWindow) {
    shutdown();
    if (!document) return false;
    document_ = document;

    tree_ = std::make_shared<broa11y::Tree>();
#if defined(__linux__)
    (void)nativeWindow;
    bridge_ = std::make_shared<broa11y::LinuxBridge>();
#elif defined(_WIN32)
    broa11y::WinBridgeConfig cfg;
    cfg.hwnd = nativeWindow;
    bridge_ = std::make_shared<broa11y::WinBridge>(cfg);
#elif defined(__APPLE__)
    (void)nativeWindow;
    bridge_ = std::make_shared<broa11y::MacBridge>();
#else
    (void)nativeWindow;
#endif
    if (bridge_) {
        bridge_->initialize(tree_.get());
    }
    broa11y::api::setTree(tree_);
    broa11y::api::setBridge(bridge_);
    // A script reading the tree sees the document as it is now.
    broa11y::api::setBeforeRead([this] {
        if (stale_.exchange(false, std::memory_order_relaxed)) updateTree();
    });
    initialized_ = true;
    updateTree();
    return true;
}

void AccessibilityBridge::tick(double nowMs) {
    if (!tree_ || !stale_.load(std::memory_order_relaxed) || nowMs < nextSyncMs_) return;
    if (!bridge_ || !bridge_->has_listeners()) return;
    stale_.store(false, std::memory_order_relaxed);
    const double t0 = util::currentTimeMs();
    updateTree();
    // At least 500 ms apart, and 50 times as long as this one took.
    nextSyncMs_ = nowMs + std::max(500.0, 50.0 * (util::currentTimeMs() - t0));
}

broa11y::NodeId AccessibilityBridge::nodeIdForElement(const dom::Element* el) const {
    if (!el) return broa11y::kInvalidNodeId;
    auto it = elementMap_.find(el);
    return (it != elementMap_.end() && it->second.domId == el->nodeId()) ? it->second.a11yId
                                                                         : broa11y::kInvalidNodeId;
}

broa11y::Node* AccessibilityBridge::nodeForElement(const dom::Element* el) const {
    if (!tree_ || !el) return nullptr;
    auto it = elementMap_.find(el);
    return (it != elementMap_.end() && it->second.domId == el->nodeId()) ? tree_->get_node(it->second.a11yId)
                                                                         : nullptr;
}

void AccessibilityBridge::shutdown() {
    if (initialized_ && bridge_ && broa11y::api::getBridge() == bridge_) {
        broa11y::api::setBeforeRead(nullptr);
    }
    if (bridge_ && broa11y::api::getBridge() == bridge_) {
        broa11y::api::setBridge(nullptr);
    }
    if (tree_ && broa11y::api::getTree() == tree_) {
        broa11y::api::setTree(nullptr);
    }
    if (bridge_) {
        bridge_->shutdown();
        bridge_.reset();
    }
    tree_.reset();
    elementMap_.clear();
    document_ = nullptr;
    initialized_ = false;
}

static std::string lowerTag(const dom::Element* el) {
    if (!el) return "";
    std::string tag = el->tagName();
    for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return tag;
}

broa11y::Role AccessibilityBridge::mapElementRole(const dom::Element* el) const {
    if (!el) return broa11y::Role::Unknown;
    // The ARIA role (dom/accessibility.h, shared with the agent view), in
    // broa11y's vocabulary.
    const std::string r = dom::accessibleRole(el);
    if (r.empty()) return broa11y::Role::Group;
    if (r == "textbox" || r == "searchbox" || r == "spinbutton") return broa11y::Role::TextInput;
    if (r == "radio") return broa11y::Role::RadioButton;
    if (r == "option") return broa11y::Role::MenuItem;
    if (r == "listitem") return broa11y::Role::ListItem;
    if (r == "img") return broa11y::Role::Image;
    if (r == "row") return broa11y::Role::TableRow;
    if (r == "cell" || r == "columnheader" || r == "rowheader") return broa11y::Role::TableCell;
    if (r == "navigation" || r == "complementary") return broa11y::Role::Panel;
    if (r == "main" || r == "region" || r == "banner" || r == "contentinfo") return broa11y::Role::Section;
    if (r == "progressbar" || r == "meter") return broa11y::Role::ProgressBar;
    if (r == "status") return broa11y::Role::StatusBar;
    if (r == "switch") return broa11y::Role::CheckBox;
    if (r == "menuitemcheckbox" || r == "menuitemradio") return broa11y::Role::MenuItem;
    auto role = broa11y::string_to_role(r);
    return role != broa11y::Role::Unknown ? role : broa11y::Role::Group;
}

std::string AccessibilityBridge::computeAccessibleName(const dom::Element* el) const {
    return dom::accessibleName(el, document_);
}

void AccessibilityBridge::updateElementState(dom::Element* el, broa11y::Node* a11yNode) {
    if (!el || !a11yNode) return;
    const std::string tag = lowerTag(el);
    const bool disabled =
        el->hasAttribute("disabled") || dom::ariaValue(el, "aria-disabled") == "true";
    a11yNode->set_state(broa11y::State::Disabled, disabled);

    const bool contentEditable =
        el->hasAttribute("contenteditable") && el->getAttribute("contenteditable") != "false";
    const bool focusable =
        !disabled &&
        (el->hasAttribute("tabindex") ||
         tag == "button" ||
         tag == "input" ||
         tag == "textarea" ||
         tag == "select" ||
         (tag == "a" && el->hasAttribute("href")) ||
         contentEditable);
    a11yNode->set_state(broa11y::State::Focusable, focusable);

    bool isFocused = false;
    if (tree_ && tree_->focused_node_id() == a11yNode->id()) {
        isFocused = true;
    } else if (document_ && document_->activeElement() == el &&
               tag != "body" && tag != "html") {
        isFocused = true;
    }
    a11yNode->set_state(broa11y::State::Focused, isFocused);

    bool checked = tag == "option" ? dom::isSelected(el) : tag == "input" && dom::isChecked(el);
    if (const std::string& aria = dom::ariaValue(el, "aria-checked"); !aria.empty()) checked = aria == "true";
    a11yNode->set_state(broa11y::State::Checked, checked);
}

void AccessibilityBridge::syncElementSubtree(dom::Element* el, broa11y::NodeId parentId,
                                             std::unordered_set<broa11y::NodeId>& visited) {
    if (!el) return;

    if (el->hasAttribute("hidden") || dom::ariaValue(el, "aria-hidden") == "true") return;

    const std::string tag = lowerTag(el);
    if (tag == "head" || tag == "script" || tag == "style" ||
        tag == "meta" || tag == "link" || tag == "template") {
        return;
    }

    // A formula is read by the name of its <math> (dom/math_text.h); what is
    // in it has a node only to be named, focused or followed by itself.
    if (el->ns() == dom::Element::Namespace::MathML && tag != "math" && dom::accessibleRole(el).empty() &&
        !el->hasAttribute("tabindex") && dom::ariaValue(el, "aria-label").empty()) {
        for (dom::Node* child : el->composedChildNodes())
            if (child && child->nodeType() == dom::NodeType::Element)
                syncElementSubtree(static_cast<dom::Element*>(child), parentId, visited);
        return;
    }

    auto role = mapElementRole(el);
    const uint32_t domId = el->nodeId();
    auto it = elementMap_.find(el);
    broa11y::NodeId nodeId = broa11y::kInvalidNodeId;
    if (it != elementMap_.end()) {
        if (it->second.domId == domId) {
            nodeId = it->second.a11yId;
        } else {
            tree_->remove_node(it->second.a11yId);
            elementMap_.erase(it);
        }
    }
    if (nodeId == broa11y::kInvalidNodeId) {
        nodeId = tree_->allocate_id();
        elementMap_[el] = MappedNode{domId, nodeId};
    }
    visited.insert(nodeId);

    broa11y::Node* node = tree_->get_node(nodeId);
    if (!node) {
        node = tree_->create_node_with_role(role, nodeId);
    } else {
        node->set_role(role);
    }

    if (node) {
        node->set_name(computeAccessibleName(el));
        auto box = dom::absoluteBorderBox(el);
        node->set_bounds(broa11y::RectF{box.x, box.y, box.width, box.height});
        updateElementState(el, node);

        if (parentId != broa11y::kInvalidNodeId) {
            tree_->reparent_node(nodeId, parentId);
        }
    }

    for (dom::Node* child : el->composedChildNodes()) {
        if (child && child->nodeType() == dom::NodeType::Element) {
            syncElementSubtree(static_cast<dom::Element*>(child), nodeId, visited);
        }
    }
}

void AccessibilityBridge::updateTree() {
    if (!document_ || !tree_) return;
    stale_.store(false, std::memory_order_relaxed);
    tree_->begin_transaction();

    std::unordered_set<broa11y::NodeId> visited;
    auto* rootEl = document_->documentElement();
    if (rootEl) {
        syncElementSubtree(rootEl, broa11y::kInvalidNodeId, visited);
        auto it = elementMap_.find(rootEl);
        if (it != elementMap_.end() && it->second.domId == rootEl->nodeId()) {
            tree_->set_root_id(it->second.a11yId);
        }
    }

    for (auto it = elementMap_.begin(); it != elementMap_.end(); ) {
        if (visited.find(it->second.a11yId) == visited.end()) {
            tree_->remove_node(it->second.a11yId);
            it = elementMap_.erase(it);
        } else {
            ++it;
        }
    }

    tree_->commit_transaction();
    if (bridge_) bridge_->process_events();
}

void AccessibilityBridge::rebuild() {
    if (tree_) {
        tree_->begin_transaction();
        for (const auto& [el, mapped] : elementMap_) {
            (void)el;
            tree_->remove_node(mapped.a11yId);
        }
        elementMap_.clear();
        tree_->commit_transaction();
    } else {
        elementMap_.clear();
    }
    updateTree();
}

void AccessibilityBridge::onFocusChanged(dom::Element* focusedElement) {
    if (!tree_) return;
    if (focusedElement) {
        auto it = elementMap_.find(focusedElement);
        if (it == elementMap_.end() || it->second.domId != focusedElement->nodeId()) {
            // Dynamically inserted element focused before the next layout pass.
            updateTree();
            it = elementMap_.find(focusedElement);
        }
        if (it != elementMap_.end() && it->second.domId == focusedElement->nodeId()) {
            tree_->set_focus(it->second.a11yId);
        }
    } else {
        tree_->clear_focus();
    }
    if (bridge_) bridge_->process_events();
}

void AccessibilityBridge::onElementChanged(dom::Element* element) {
    if (!tree_ || !element) return;
    auto it = elementMap_.find(element);
    if (it != elementMap_.end() && it->second.domId == element->nodeId()) {
        broa11y::Node* node = tree_->get_node(it->second.a11yId);
        if (node) {
            node->set_name(computeAccessibleName(element));
            auto box = dom::absoluteBorderBox(element);
            node->set_bounds(broa11y::RectF{box.x, box.y, box.width, box.height});
            updateElementState(element, node);
        }
    }
    if (bridge_) bridge_->process_events();
}

void AccessibilityBridge::announce(std::string_view message, bool assertive) {
    if (!tree_) return;
    tree_->announce(message, assertive
        ? broa11y::AnnouncementPriority::Assertive
        : broa11y::AnnouncementPriority::Polite);
    if (bridge_) bridge_->process_events();
}

void AccessibilityBridge::processEvents() {
    if (bridge_) {
        bridge_->process_events();
    }
}

} // namespace bro::a11y
