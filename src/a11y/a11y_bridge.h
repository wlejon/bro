#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <broa11y/broa11y.h>
#include <cstdint>
#include <unordered_set>

namespace bro::dom {
class Document;
class Element;
class Node;
}

namespace bro::a11y {

class AccessibilityBridge {
public:
    AccessibilityBridge();
    ~AccessibilityBridge();

    AccessibilityBridge(const AccessibilityBridge&) = delete;
    AccessibilityBridge& operator=(const AccessibilityBridge&) = delete;

    /// Initialize accessibility subsystem with a document root and optional native window handle
    bool initialize(dom::Document* document, void* nativeWindow = nullptr);
    void shutdown();

    /// Synchronize the DOM accessibility tree with broa11y, now.
    void updateTree();

    /// The document's layout changed: the tree is behind it. Any thread.
    void markStale() { stale_.store(true, std::memory_order_relaxed); }

    /// On the UI thread, once a frame: bring a stale tree up to date, but only
    /// while an assistive technology listens, at most twice a second and
    /// spaced so the syncs take at most a fiftieth of the thread (a sync walks the whole document, and on
    /// Windows each node that came or went is an event to every UI Automation
    /// client). A script's read of the tree (bro.a11y) syncs it first, whatever
    /// the spacing.
    void tick(double nowMs);

    /// Rebuild the accessibility tree from the DOM
    void rebuild();

    /// Notify that an element has gained input focus
    void onFocusChanged(dom::Element* focusedElement);

    /// Notify that an element's text, attributes or label changed
    void onElementChanged(dom::Element* element);

    /// Post an accessible announcement (screen reader speech)
    void announce(std::string_view message, bool assertive = false);

    /// Process outgoing accessibility events (e.g. AT-SPI2 / UIA / NSAccessibility)
    void processEvents();

    bool isRunning() const { return initialized_; }

    broa11y::Tree* tree() const { return tree_.get(); }
    broa11y::Bridge* platformBridge() const { return bridge_.get(); }
    broa11y::NodeId nodeIdForElement(const dom::Element* el) const {
        auto it = elementMap_.find(el);
        return it != elementMap_.end() ? it->second.a11yId : broa11y::kInvalidNodeId;
    }
    broa11y::Node* nodeForElement(const dom::Element* el) const {
        if (!tree_) return nullptr;
        auto it = elementMap_.find(el);
        return it != elementMap_.end() ? tree_->get_node(it->second.a11yId) : nullptr;
    }

private:
    struct MappedNode {
        uint32_t domId = 0;
        broa11y::NodeId a11yId = broa11y::kInvalidNodeId;
    };
    broa11y::Role mapElementRole(const dom::Element* el) const;
    void syncElementSubtree(dom::Element* el, broa11y::NodeId parentId,
                            std::unordered_set<broa11y::NodeId>& visited);
    std::string computeAccessibleName(const dom::Element* el) const;
    void updateElementState(dom::Element* el, broa11y::Node* a11yNode);

    std::shared_ptr<broa11y::Tree> tree_;
    std::shared_ptr<broa11y::Bridge> bridge_;
    std::unordered_map<const dom::Element*, MappedNode> elementMap_;
    dom::Document* document_ = nullptr;
    bool initialized_ = false;
    std::atomic<bool> stale_{false};
    double nextSyncMs_ = 0.0;  // tick's earliest next sync
};

} // namespace bro::a11y
