#pragma once
#include "dom/node.h"
#include "dom/event_target.h"
#include "dom/image_choice.h"
#include "dom/shadow_root.h"
#include "dom/style_proxy.h"
#include "dom/string_flat_map.h"
#include "dom/style_share.h"
#include "dom/replaced_control.h"
#include "css/cascade.h"
#include "layout/box.h"
#include "dom/paint_geometry.h"
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <cstdint>

namespace bro::render {
    class ImageRequest;
}

namespace bro::layout {
    class ElInput;
    class ElTextarea;
    class ElSelect;
    class ElSvg;
    class ElVideo;
    class ElTerminal;
    class ElRemoteView;
}

namespace bro::dom {

class Document;
class TextNode;
struct ElementInternalsData;  // dom/element_internals.h
struct ControlState;          // dom/control_state.h
struct NamespacedAttributes;  // dom/namespaced_attributes.h

// ---------------------------------------------------------------------------
// Debug-only use-after-free tripwire for Element storage.
//
// isAlive() cannot be used to VALIDATE a pointer: magic_ is stamped 0xDEAD by
// ~Element, so any code that reads it to find out whether an Element is still
// there has already read freed memory. Such a read is silent in practice (the
// freed page usually still holds 0xDEAD, so the probe even returns the "right"
// answer) which is exactly what let this class of bug hide.
//
// In Debug builds every ~Element records its address here and every Element
// constructor removes its own address again — so the set is precisely "storage
// that was an Element and has since been destroyed, and has not been reused by
// a newer Element". Call sites that must never see a freed Element assert on
// it via BRO_ASSERT_ELEMENT_NOT_FREED, which reports and exits rather than
// letting the read pass unnoticed.
//
// JS-thread only, like all Element construction/destruction.
#ifndef NDEBUG
#define BRO_DOM_FREED_ELEMENT_GUARD 1
bool wasElementFreed(const void* p);
// Reports and terminates. `what` names the call site.
[[noreturn]] void reportFreedElementAccess(const void* p, const char* what);
#define BRO_ASSERT_ELEMENT_NOT_FREED(p, what)                                  \
    do {                                                                       \
        if ((p) && ::bro::dom::wasElementFreed(p))                             \
            ::bro::dom::reportFreedElementAccess((p), (what));                 \
    } while (0)
#else
#define BRO_ASSERT_ELEMENT_NOT_FREED(p, what) ((void)0)
#endif

class Element : public Node {
public:
    explicit Element(const std::string& tag);
    ~Element() override;

    NodeType nodeType() const override {
        if (tag_ == "#DOCUMENT-FRAGMENT" || isTemplateContent_) return NodeType::DocumentFragment;
        return NodeType::Element;
    }
    std::string nodeName() const override {
        if (tag_ == "#DOCUMENT-FRAGMENT" || isTemplateContent_) return "#document-fragment";
        return tag_;
    }

    // Tag and identity. tagName() is bro's internal key — upper-cased, no
    // prefix — which every matcher in the engine compares against. What the
    // PAGE reads (Element.tagName / localName / prefix, DOM §4.9) is below:
    // the name as created, case kept, so an SVG element is `linearGradient`
    // and an HTML one reads upper-cased only because it is HTML.
    const std::string& tagName() const { return tag_; }
    // The qualified name as created: createElementNS's argument verbatim, or
    // the parser's (SVG names in their proper case). Unset means the
    // lower-cased tag, which is what every HTML element is.
    void setQualifiedName(const std::string& qualifiedName);
    std::string qualifiedName() const;
    std::string localName() const;   // the qualified name after any `prefix:`
    std::string prefix() const;      // "" for none
    // DOM's `tagName`: the qualified name, upper-cased for an element in the
    // HTML namespace (bro's documents are all HTML documents).
    std::string domTagName() const;
    const std::string& id() const;
    void setId(const std::string& val);
    const std::string& className() const;
    void setClassName(const std::string& val);

    // Attributes
    const std::string& getAttribute(const std::string& name) const;
    bool hasAttribute(const std::string& name) const;
    void setAttribute(const std::string& name, const std::string& val);
    void removeAttribute(const std::string& name);
    const StringFlatMap& attributes() const { return attributes_; }
    // Those in a namespace their name does not say, kept apart; null for none.
    NamespacedAttributes* namespacedAttributes() const { return rare_ ? rare_->nsAttributes.get() : nullptr; }
    void setNamespacedAttributes(std::shared_ptr<NamespacedAttributes> a) { ensureRare().nsAttributes = std::move(a); }
    // An upgraded custom element (`:defined`): the hook hears of every
    // attribute write to it, `old` or `now` null for no attribute.
    using AttributeHook = void (*)(Element*, const std::string& name, const std::string* old, const std::string* now);
    static void setCustomAttributeHook(AttributeHook hook) { s_attributeHook = hook; }
    void setCustomDefined() { customDefined_ = true; markPaintDirty(); }
    bool customDefined() const { return customDefined_; }
    void tellAttributeHook(const std::string& name, const std::string* old, const std::string* now) {
        if (customDefined_ && s_attributeHook) s_attributeHook(this, name, old, now);
    }

    // Content
    std::string textContent() const;
    void setTextContent(const std::string& text);
    std::string innerHTML() const;
    std::string outerHTML() const;
    void setInnerHTML(const std::string& html);
    void setOuterHTML(const std::string& html);

    // Style
    StyleProxy& style() { return style_; }
    const StyleProxy& style() const { return style_; }

    // Event listeners — JS side.
    //
    // The listeners themselves live in the wrapper's __bro_listeners array,
    // which is what dispatch walks. All that is kept here is how many of each
    // type the element currently has, as the fast gate js::dispatchDomEvent
    // needs before it goes anywhere near the JS wrapper. Nothing id-shaped is
    // stored on purpose: entries are identified by their index in that array
    // and removal splices it, so every index past the removed one shifts and no
    // id recorded here would still name the listener it was written for.
    //
    // The count is exact — the binding decrements on removeEventListener and
    // dispatch decrements when it reaps a `once` listener — so hasJsListener()
    // means "has one now", not "had one at some point".
    void addJsListener(const std::string& type);
    void removeJsListener(const std::string& type);
    bool hasJsListener(const std::string& type) const;

    // Event tasks queued at this element and not yet run
    // (Document::queueElementEvent: an <img>'s load / error). While one is
    // due the element's listeners must stay reachable, as a browser keeps an
    // element with a pending event alive: the detached-tree sweep reads it.
    uint32_t queuedEventTasks() const { return rare_ ? rare_->queuedEventTasks : 0; }

    // Event listeners — C++ side. A host with no app JS registers here and the
    // callback is invoked by the same dispatch (js::dispatchDomEvent) the JS
    // listeners go through: same event path, same shadow-DOM retargeting, same
    // capture/bubble phases, and preventDefault()/stopPropagation() from the
    // callback affect the rest of dispatch as they would from JS.
    //
    // C++ and JS listeners on one element fire in registration order across
    // both kinds — see dom/event_target.h.
    //
    // The returned handle unregisters the listener. Listeners are NOT copied
    // by cloneNode (matching the JS side, and the DOM spec) and die with the
    // element.
    ListenerHandle addEventListener(const std::string& type, EventCallback cb,
                                    ListenerOptions opts = {});
    /// True if the handle named a live listener on this element.
    bool removeEventListener(ListenerHandle handle);
    /// The C++ listener list, or nullptr if none was ever registered.
    NativeListenerList* nativeListeners() const {
        return rare_ ? rare_->nativeListeners.get() : nullptr;
    }

    // Tree traversal
    std::vector<Element*> children() const;
    Element* parentElement() const;

    // Composed tree traversal (shadow DOM + slot replacement).
    // Calls fn(Element*) for each composed child element, resolving shadow roots and slots.
    template<typename Fn>
    void forEachComposedChild(Fn&& fn) const;

    // Collect all composed child nodes into a flat vector (shadow DOM + slot replacement).
    // Includes both Element and non-Element nodes. Callers can iterate forward or reverse.
    std::vector<Node*> composedChildNodes() const;

    // Selectors (powered by htmlayout)
    std::vector<Element*> querySelectorAll(const std::string& selector);
    Element* querySelector(const std::string& selector);
    // In all four, `:scope` is the element the call is made on (DOM spec),
    // not the stylesheet meaning of the root element.
    bool matches(const std::string& selector) const;
    // matches() with `:scope` naming `scopingRoot` (closest() tests each
    // ancestor with :scope still the element closest() was called on).
    bool matchesScoped(const std::string& selector, const Element* scopingRoot) const;
    // querySelector(All) over a non-element root (a ShadowRoot or a
    // DocumentFragment): every element descendant in tree order, full
    // selector matching, combinators kept inside that tree.
    static void querySelectorAllUnder(Node* root, const std::string& selector,
                                      std::vector<Element*>& out, bool firstOnly = false);
    Element* closest(const std::string& selector);
    static bool isValidSelector(const std::string& selector);

    // Simple selector matching (works for dynamic elements)
    bool matchesSimple(const std::string& selector) const;
    void querySelectorAllSimple(const std::string& selector, std::vector<Element*>& out);
    Element* querySelectorSimple(const std::string& selector);

    // Dirty tracking
    void markDirty();
    // Like markDirty(), but only requests a re-record (paint), not a full
    // re-layout — used by the hover restyle. See Document::markPaintDirty.
    void markPaintDirty();
    // This element re-matches and re-resolves; its descendants only if an
    // inherited value it hands down changed. Paint-dirty like markPaintDirty(),
    // but it does NOT set selectorDirty_ (the subtree's re-match): the callers
    // are changes no descendant's rule can read, a class no rule names in an
    // ancestor position, its own :hover / :focus flipping, a :has() re-match.
    void markStyleDirty();
    // An inline-style write: markStyleDirty(), but nothing the element matches
    // moved either (inline style is not a selector input). Its ::before and
    // ::after keep their rules, so they re-resolve only if an inherited value
    // changed (Document::pseudoRestyled_) — which keeps `marker.style.left = x`
    // a frame off the generated-content bill, and `container.style.opacity = x`
    // off the whole subtree's restyle bill.
    void markInlineStyleDirty();
    // What this element matches may have changed (anything markStyleDirty()
    // stands for but an inline-style write). Read once per resolve.
    bool takeSelfMatchDirty() { bool d = selfMatchDirty_; selfMatchDirty_ = false; return d; }
    // A selector input of this element changed that a rule reads before a
    // sibling combinator (`.a.on + .b`): its later siblings, and what is below
    // them, re-match (markPaintDirty on each).
    void markLaterSiblingsDirty();
    // This element's child list changed. Its layout node's children get rebuilt
    // from the DOM on the next pass; the rest of the tree keeps its geometry.
    void markStructureDirty();
    bool isDirty() const { return dirty_; }
    void clearDirty() { dirty_ = false; }

    // Read (and cleared) once per pass by the layout tree, which rebuilds this
    // element's layout children from the DOM. Also cleared by the tree builder
    // itself: a subtree it just built from the DOM cannot also be pending a
    // rebuild from the DOM.
    bool takeStructureDirty() { bool d = structureDirty_; structureDirty_ = false; return d; }

    // This element's own geometry may have changed — its style diff turned up a
    // layout-affecting property, an attribute or its text was rewritten. Read
    // (and cleared) once per pass by the layout tree, which dirties this
    // element's layout node and the ancestor chain above it so layout
    // recomputes that chain and reuses everything else. Separate from dirty_:
    // a hover that only repainted a background sets dirty_ and not this.
    void markLayoutDirty() { layoutDirty_ = true; notePathDirty(false, true); }
    bool takeLayoutDirty() { bool d = layoutDirty_; layoutDirty_ = false; return d; }

    // Where this element is hit moved without its geometry changing: a
    // transform. Its layout node keeps its box, but the cached hit bounds of it
    // and its ancestors (which fold the transform in) are dropped for the next
    // pass to recompute, or a box scaled up is not hit outside its old area.
    void markHitBoundsDirty() { hitBoundsDirty_ = true; notePathDirty(false, true); }
    bool takeHitBoundsDirty() { bool d = hitBoundsDirty_; hitBoundsDirty_ = false; return d; }

    // A selector *input* on this element changed — class, id or an attribute —
    // so rules matching anywhere in its subtree (`.dark .btn`) may now match
    // differently and the whole subtree has to re-resolve. An inline-style write
    // sets dirty_ without this, and then only descendants that inherit a changed
    // value re-resolve. True initially: nothing is resolved yet.
    bool takeSelectorDirty() { bool d = selectorDirty_; selectorDirty_ = false; return d; }

    // A :hover flipped somewhere at or under this element. Like selectorDirty_
    // it means "rules may match differently below me", but the *only* input that
    // moved is :hover — so instead of re-resolving the subtree, each descendant
    // is asked whether a hover-descendant rule could name it (Cascade::
    // hoverCanAffect). Set on the hovered chain's common ancestor, because a
    // rule can reach a sibling (`.tab:hover + .panel`) as easily as a child.
    void markHoverScopeDirty();
    bool takeHoverScopeDirty() { bool d = hoverScopeDirty_; hoverScopeDirty_ = false; return d; }
    // Focus moved onto or off this element (or into or out of it), and a rule
    // names a focus pseudo-class in a qualifier that can name it: below it,
    // the elements that can be such a rule's subject re-match (Cascade::
    // focusCanAffect), the rest keep their matches. Set by
    // Document::setActiveElement along with the element's own restyle.
    void markFocusScopeDirty() { focusScopeDirty_ = true; notePathDirty(true, false); }
    bool takeFocusScopeDirty() { bool d = focusScopeDirty_; focusScopeDirty_ = false; return d; }

    // Something under this element is marked: for the style walk (a dirty
    // flag, a selector, hover or focus mark, a changed child list) or for the
    // layout walk (a structure or geometry mark). The walks descend only where
    // these are set, so a pass costs what changed rather than the document.
    // Every mark sets them on all the element's ancestors (through a shadow
    // root to its host), all the way up: an element a walk never visits (one
    // with no layout node) may keep one set, which costs a descent, never a
    // miss.
    void notePathDirty(bool style, bool layout);

    // Paint stamps, for the draw traversal's span cache (layout/paint_cache.h).
    // Anything that can change what this element paints — a mark, a restyle,
    // its box moving or resizing — stamps it and every ancestor (through a
    // shadow root to its host) with the current paint epoch; a span recorded
    // in an earlier epoch than an element's stamp is stale. Its scroll offset
    // stamps its ancestors only. The walk stops at an ancestor already
    // stamped this epoch, whose ancestors were stamped by the same walk.
    // The layout pass stamps restyles and box changes, script marks.
    void notePaintChanged();
    uint64_t paintStamp() const { return paintStamp_.load(std::memory_order_relaxed); }
    // The epoch a stamp written now carries. Each draw pass advances it first,
    // so a span it records is older than any change made after it.
    static uint64_t paintEpoch();
    static uint64_t advancePaintEpoch();
    // Tell the document whether this element's overflow now scrolls on an
    // axis (Document::scrollContainers).
    void noteScrollContainerStyle();

    // The draw traversal's scroll layer check (layout/scroll_layer.h): what in
    // this scroller's subtree keeps it from being composited as a layer of
    // its own (0: nothing), as of the paint epoch it was looked at in.
    uint64_t scrollLayerScanEpoch() const { return scrollLayerScanEpoch_; }
    uint8_t scrollLayerScanVeto() const { return scrollLayerScanVeto_; }
    void setScrollLayerScan(uint64_t epoch, uint8_t veto) {
        scrollLayerScanEpoch_ = epoch;
        scrollLayerScanVeto_ = veto;
    }
    // The draw traversal's stacking-context walk: whether a box below this
    // one is a stacking context or positioned, and whether this one is
    // neither (nor a float), as of the paint epoch it was looked at in. While
    // nothing under it is stamped since, a subtree with none is not walked
    // again (DrawTraversal::buildStackingContextTree).
    uint64_t stackScanEpoch() const { return stackScanEpoch_; }
    bool stackScanFoundAny() const { return stackScanFoundAny_; }
    void setStackScan(uint64_t epoch, bool foundAny, bool selfClear) {
        stackScanEpoch_ = epoch;
        stackScanFoundAny_ = foundAny;
        stackSelfClear_ = selfClear;
    }
    bool stackScanClear() const {
        return stackSelfClear_ && !stackScanFoundAny_ && stackScanEpoch_ != 0 && paintStamp() < stackScanEpoch_;
    }
    // The children notePathDirty came through since the last take of the flag
    // below, in no order: true when they are few in a long list, false when
    // every child has to be looked at. Call before taking the flag.
    bool takeMarkedChildren(bool style, std::vector<const Node*>& out);
    bool takeStyleDescendantDirty() { bool d = styleDescDirty_; styleDescDirty_ = false; return d; }
    bool takeLayoutDescendantDirty() { bool d = layoutDescDirty_; layoutDescDirty_ = false; return d; }

    // This element's child list changed (markStructureDirty). Each child's
    // place among its siblings is a selector input for that child, so the
    // children re-match; below them only what a child moved here or re-placed
    // requires (Document::resolveStylesRecursive), so a view put back where it
    // was does not re-match its whole subtree.
    bool takeChildListDirty() { bool d = childListDirty_; childListDirty_ = false; return d; }
    // Where the element sat when its style was last resolved: its parent's
    // node id, its index among the element children, and a hash of their
    // node ids (0 when not known). Node ids are never reused.
    struct StyledPlace {
        uint32_t parentId = 0;
        uint32_t index = 0;
        size_t siblingsHash = 0;
    };
    const StyledPlace& styledPlace() const { return styledPlace_; }
    void setStyledPlace(const StyledPlace& p) { styledPlace_ = p; }

    // Resolve a relative URL against the owning Document's basePath, for
    // callers without document.h. Absolute paths are returned unchanged.
    std::string resolveUrl(const std::string& src) const;

    // Computed style (set by Cascade::resolve during style resolution)
    const htmlayout::css::ComputedStyle& computedStyle() const { return computedStyle_; }
    htmlayout::css::ComputedStyle& computedStyleMut() {
        styleShareKey_.reset();
        inheritToken_ = 0;
        notePaintChanged();
        styleStamp_ = paintEpoch();
        return computedStyle_;
    }
    // The paint epoch the computed style was last written in.
    uint64_t styleStamp() const { return styleStamp_; }
    void setComputedStyle(htmlayout::css::ComputedStyle style) {
        computedStyle_ = std::move(style);
        notePaintChanged();
        styleStamp_ = paintEpoch();
        noteScrollContainerStyle();
        styleShareKey_.reset();
        inheritToken_ = 0;
    }

    // Style sharing (dom/style_share.h). The key the current computed style
    // was resolved under, when it is exactly what that key resolves to (no
    // animation or transition value laid over it); null otherwise. Cleared by
    // every write of the style; the restyle pass sets it after one.
    const std::shared_ptr<const StyleShareKey>& styleShareKey() const { return styleShareKey_; }
    void setStyleShareKey(std::shared_ptr<const StyleShareKey> key) { styleShareKey_ = std::move(key); }
    // The document's token for the values this element's style hands its
    // children (0: not worked out for the current style).
    uint64_t inheritToken() const { return inheritToken_; }
    void setInheritToken(uint64_t t) { inheritToken_ = t; }

    // Layout retention (layout::LayoutNodeAdapter). Every layout node built
    // for this element is stamped with a fresh generation, recorded here; a
    // layout node for it is current only while the two agree. When a parent's
    // layout children are rebuilt without this element (it was removed), its
    // current layout subtree is parked here, opaque to the DOM, so putting the
    // element back hands the subtree, and its cached geometry, back instead
    // of building and laying it out again.
    uint64_t layoutGen() const { return layoutGen_; }
    void setLayoutGen(uint64_t g) { layoutGen_ = g; }
    std::unique_ptr<htmlayout::layout::LayoutNode> takeRetainedLayout() {
        return std::move(retainedLayout_);
    }
    void setRetainedLayout(std::unique_ptr<htmlayout::layout::LayoutNode> n) {
        retainedLayout_ = std::move(n);
    }

    // Layout box (set by htmlayout::layout::layoutTree)
    const htmlayout::layout::LayoutBox& layoutBox() const { return layoutBox_; }
    void setLayoutBoxQuiet(const htmlayout::layout::LayoutBox& box) { layoutBox_ = box; }
    void setLayoutBox(const htmlayout::layout::LayoutBox& box) {
        if (paintGeometryDiffers(layoutBox_, box)) notePaintChanged();
        layoutBox_ = box;
    }

    // Generated content for ::before / ::after. The cascade resolves these
    // in Document::resolveStyles when CSS rules target the pseudo-element.
    // `which` is "before" or "after". Empty content string means no pseudo.
    //
    // The backing storage (two ComputedStyle maps + two LayoutBoxes + two
    // content strings) is heavy and idle on the vast majority of elements — a
    // ::before/::after is rare — so it lives behind a lazily-allocated
    // PseudoData pointer instead of inline. An element with no pseudo pays one
    // null pointer; the block is allocated on first setPseudo() and freed when
    // both pseudos are cleared. Accessors return references to shared static
    // empties when the block is absent, matching the old inline behaviour.
    const std::string& pseudoContent(const std::string& which) const {
        static const std::string empty;
        if (!rare_ || !rare_->pseudo) return empty;
        if (which == "before") return rare_->pseudo->beforeContent;
        if (which == "after")  return rare_->pseudo->afterContent;
        if (which == "footnote-call" && rare_->pseudo->call) return rare_->pseudo->call->content;
        return empty;
    }
    bool hasFootnoteCall() const { return rare_ && rare_->pseudo && rare_->pseudo->call; }
    // Counts the calls that came and went, in any document: which a layout
    // node's children are follows them (LayoutNodeAdapter::children).
    static uint32_t footnoteCallEpoch() { return s_footnoteCallEpoch.load(std::memory_order_relaxed); }
    static bool anyFootnoteCall() { return s_footnoteCalls.load(std::memory_order_relaxed) > 0; }
    bool hasPseudo(const std::string& which) const {
        if (!rare_ || !rare_->pseudo) return false;
        if (which == "before") return rare_->pseudo->beforeActive;
        if (which == "after")  return rare_->pseudo->afterActive;
        if (which == "footnote-call") return rare_->pseudo->call != nullptr;
        return partStyle(partOf(which)) != nullptr;
    }
    const htmlayout::css::ComputedStyle& pseudoStyle(const std::string& which) const {
        static const htmlayout::css::ComputedStyle empty;
        if (!rare_ || !rare_->pseudo) return empty;
        if (which == "before") return rare_->pseudo->beforeStyle;
        if (which == "after")  return rare_->pseudo->afterStyle;
        if (which == "footnote-call" && rare_->pseudo->call) return rare_->pseudo->call->style;
        const auto* part = partStyle(partOf(which));
        return part ? *part : empty;
    }
    // ::first-letter (1) and ::first-line (2) are styles over the element's own
    // text, not boxes with content: null when no rule gives the element one.
    static int partOf(const std::string& which) {
        return which == "first-letter" ? 1 : which == "first-line" ? 2 : 0;
    }
    const htmlayout::css::ComputedStyle* partStyle(int part) const {
        if (!rare_ || !rare_->pseudo || part < 1 || part > 2) return nullptr;
        return rare_->pseudo->parts[part - 1].get();
    }
    void setPartStyle(int part, std::unique_ptr<htmlayout::css::ComputedStyle> style) {
        if (!style && !partStyle(part)) return;
        notePaintChanged();
        ensurePseudo().parts[part - 1] = std::move(style);
    }
    const htmlayout::layout::LayoutBox& pseudoBox(const std::string& which) const {
        static const htmlayout::layout::LayoutBox empty;
        if (!rare_ || !rare_->pseudo) return empty;
        if (which == "before") return rare_->pseudo->beforeBox;
        if (which == "after")  return rare_->pseudo->afterBox;
        if (which == "footnote-call" && rare_->pseudo->call) return rare_->pseudo->call->box;
        return empty;
    }
    // (element_pseudo.cpp)
    htmlayout::layout::LayoutBox& pseudoBoxMut(const std::string& which);
    void setPseudo(const std::string& which, std::string content, htmlayout::css::ComputedStyle style);
    void clearPseudo(const std::string& which);
    void clearPseudos() {
        clearPseudo("before");
        clearPseudo("after");
        if (hasFootnoteCall()) clearPseudo("footnote-call");
    }

    // Shadow DOM
    ShadowRoot* attachShadow(ShadowRoot::Mode mode);
    ShadowRoot* shadowRoot() const { return rare_ ? rare_->shadowRoot : nullptr; }
    void clearShadowRoot() { if (rare_) rare_->shadowRoot = nullptr; }
    bool hasShadow() const { return shadowRoot() != nullptr; }
    std::vector<uint32_t>& manualSlotted() { return ensureRare().manualSlotted; }  // a slot's assign(), by node id
    bool hasManualSlotted() const { return rare_ && !rare_->manualSlotted.empty(); }

    // Returns the ShadowRoot this element is inside, or nullptr if not in shadow DOM
    ShadowRoot* containingShadowRoot() const;

    // Returns the layout parent of this element in the composed tree.
    // For slotted elements (light DOM children distributed through a <slot>),
    // this returns the element containing the slot, not the DOM parent.
    // For shadow DOM children, crosses the shadow boundary to the host.
    Element* layoutParent() const;

    // <input type=file>: the paths the user picked, in order. Held here
    // rather than as JS File objects because the picker runs in C++ and the
    // list has to survive between the pick and whenever script reads `.files`
    // (which may be a different turn, from a change handler).
    const std::vector<std::string>& selectedFiles() const {
        static const std::vector<std::string> empty;
        return rare_ ? rare_->selectedFiles : empty;
    }
    // Each file's webkitRelativePath, where folders were picked; else empty.
    const std::vector<std::string>& selectedRelativePaths() const {
        static const std::vector<std::string> empty;
        return rare_ ? rare_->selectedRelativePaths : empty;
    }
    void setSelectedFiles(std::vector<std::string> paths, std::vector<std::string> relative = {}) {
        if (paths.empty() && !rare_) return;
        ensureRare().selectedFiles = std::move(paths);
        ensureRare().selectedRelativePaths = std::move(relative);
    }

    // Element-level scroll offset (for overflow:auto/scroll elements)
    float scrollTopValue() const { return scrollTop_; }
    // Both setters keep the document's registry of scrolled elements
    // (Document::noteScrollOffset), which the post-layout clamp reads; every
    // write of an offset (scrollTop/scrollLeft, scrollTo, scrollIntoView, the
    // wheel, restored state) goes through them.
    void setScrollTopValue(float v);
    float scrollLeftValue() const { return scrollLeft_; }
    void setScrollLeftValue(float v);
    // Whether the last write that changed the offset was taken with no
    // paint (Document::ScrollAbsorber): the writer then marks nothing dirty.
    bool scrollAbsorbed() const { return scrollAbsorbed_; }

    // Auto-scroll flag: scroll to bottom after next layout
    bool needsScrollToBottom() const { return scrollToBottom_; }
    void setScrollToBottom(bool v);

    // For a <style> element: whether its CSS has been added to the document
    // cascade yet. Lets the document add a dynamically-inserted <style>'s rules
    // exactly once. The flag lives on the element so it can't outlive it (no
    // stale pointers) and survives detach/re-attach (rules aren't re-added).
    bool styleSheetAdded() const { return styleSheetAdded_; }
    void setStyleSheetAdded(bool v) { styleSheetAdded_ = v; }

    // Replaced element controls — single polymorphic slot stored in ElementRareData.
    ReplacedControl* replacedControl() const { return rare_ ? rare_->control.get() : nullptr; }
    ControlKind controlKind() const {
        return (rare_ && rare_->control) ? rare_->control->kind() : ControlKind::None;
    }
    void setReplacedControl(std::unique_ptr<ReplacedControl> ctrl, ControlKind kind = ControlKind::None);

    template<typename T = layout::ElInput>
    T* inputControl() const {
        auto* c = replacedControl();
        return (c && c->kind() == ControlKind::Input) ? static_cast<T*>(c) : nullptr;
    }
    template<typename T = layout::ElTextarea>
    T* textareaControl() const {
        auto* c = replacedControl();
        return (c && c->kind() == ControlKind::Textarea) ? static_cast<T*>(c) : nullptr;
    }
    template<typename T = layout::ElSelect>
    T* selectControl() const {
        auto* c = replacedControl();
        return (c && c->kind() == ControlKind::Select) ? static_cast<T*>(c) : nullptr;
    }
    template<typename T = layout::ElSvg>
    T* svgControl() const {
        auto* c = replacedControl();
        return (c && c->kind() == ControlKind::Svg) ? static_cast<T*>(c) : nullptr;
    }
    template<typename T = layout::ElVideo>
    T* videoControl() const {
        auto* c = replacedControl();
        return (c && c->kind() == ControlKind::Video) ? static_cast<T*>(c) : nullptr;
    }
    template<typename T = layout::ElTerminal>
    T* terminalControl() const {
        auto* c = replacedControl();
        return (c && c->kind() == ControlKind::Terminal) ? static_cast<T*>(c) : nullptr;
    }
    template<typename T = layout::ElRemoteView>
    T* remoteViewControl() const {
        auto* c = replacedControl();
        return (c && c->kind() == ControlKind::RemoteView) ? static_cast<T*>(c) : nullptr;
    }

    int imageNaturalWidth() const { return rare_ ? rare_->imageNaturalWidth : 0; }
    int imageNaturalHeight() const { return rare_ ? rare_->imageNaturalHeight : 0; }
    /// The src these dimensions were probed for; empty until one is.
    const std::string& imageProbedSrc() const {
        static const std::string empty;
        return rare_ ? rare_->imageProbedSrc : empty;
    }
    void setImageNaturalSize(const std::string& src, int w, int h) {
        auto& r = ensureRare();
        const bool sizeChanged = (w != r.imageNaturalWidth || h != r.imageNaturalHeight);
        r.imageProbedSrc = src;
        r.imageNaturalWidth = w;
        r.imageNaturalHeight = h;
        // Same contract as the controls below: this size IS the <img>'s
        // intrinsic size, so a box laid out before the probe ran is the wrong
        // box and has to be recomputed. See noteReplacedControlInstalled().
        if (sizeChanged) markDirty();
    }

    const std::shared_ptr<render::ImageRequest>& imageRequest() const {
        static const std::shared_ptr<render::ImageRequest> empty;
        return rare_ ? rare_->imageRequest : empty;
    }
    bool imageComplete() const { return rare_ ? rare_->imageComplete : false; }
    // HTML's "already started" of a <script>.
    bool scriptStarted() const { return scriptStarted_; }
    void setScriptStarted(bool v) { scriptStarted_ = v; }
    // HTML's "force async": a <script> a program made is async until its
    // `async` is set or the attribute is given; one from a parser never is.
    bool scriptForceAsync() const { return scriptForceAsync_; }
    void setScriptForceAsync(bool v) { scriptForceAsync_ = v; }
    bool imageOk() const { return rare_ ? rare_->imageOk : false; }
    int imageOrientation() const { return rare_ ? rare_->imageOrientation : 1; }
    ImageChoice& imageChoice() { return ensureRare().imageChoice; }
    const ImageChoice& imageChoice() const { return rare_ ? rare_->imageChoice : kNoImageChoice; }
    void setImageLoadState(std::shared_ptr<render::ImageRequest> req, bool complete, bool ok,
                           int orientation) {
        auto& r = ensureRare();
        r.imageRequest = std::move(req);
        r.imageComplete = complete;
        r.imageOk = ok;
        r.imageOrientation = orientation;
    }

    void noteReplacedControlInstalled(bool rebuildChildren = false);

    template<typename T = layout::ElInput>
    void setInputControl(std::unique_ptr<T> ctrl) {
        setReplacedControl(std::move(ctrl), ControlKind::Input);
    }
    template<typename T = layout::ElTextarea>
    void setTextareaControl(std::unique_ptr<T> ctrl) {
        setReplacedControl(std::move(ctrl), ControlKind::Textarea);
    }
    template<typename T = layout::ElSelect>
    void setSelectControl(std::unique_ptr<T> ctrl) {
        setReplacedControl(std::move(ctrl), ControlKind::Select);
    }
    template<typename T = layout::ElSvg>
    void setSvgControl(std::unique_ptr<T> ctrl) {
        setReplacedControl(std::move(ctrl), ControlKind::Svg);
    }
    template<typename T = layout::ElVideo>
    void setVideoControl(std::unique_ptr<T> ctrl) {
        setReplacedControl(std::move(ctrl), ControlKind::Video);
    }
    template<typename T = layout::ElTerminal>
    void setTerminalControl(std::unique_ptr<T> ctrl) {
        setReplacedControl(std::move(ctrl), ControlKind::Terminal);
    }
    template<typename T = layout::ElRemoteView>
    void setRemoteViewControl(std::unique_ptr<T> ctrl) {
        setReplacedControl(std::move(ctrl), ControlKind::RemoteView);
    }

    // Canvas scene (opaque pointer — set by engine, read by draw traversal).
    void setCanvasScene(void* scene, void (*onDestroy)(void*) = nullptr) {
        if (!scene && !rare_) return;
        auto& r = ensureRare();
        if (scene && scene != r.canvasScene) notePaintChanged();
        r.canvasScene = scene;
        r.canvasSceneOnDestroy = onDestroy;
    }
    void* canvasScene() const { return rare_ ? rare_->canvasScene : nullptr; }

    // WebGL context (opaque pointer — set by engine, read by draw traversal)
    void setWebglContext(void* ctx) {
        if (!ctx && !rare_) return;
        if (ctx && ctx != webglContext()) notePaintChanged();
        ensureRare().webglContext = ctx;
    }
    void* webglContext() const { return rare_ ? rare_->webglContext : nullptr; }

    // A 'kernel' canvas's display (render::KernelCanvas; opaque pointer).
    void setKernelCanvas(void* canvas) {
        if (!canvas && !rare_) return;
        if (canvas && canvas != kernelCanvas()) notePaintChanged();
        ensureRare().kernelCanvas = canvas;
    }
    void* kernelCanvas() const { return rare_ ? rare_->kernelCanvas : nullptr; }

    // A 'webgpu' canvas's context (webgpu::GPUCanvasContext; opaque pointer).
    void setWebgpuContext(void* ctx) {
        if (!ctx && !rare_) return;
        if (ctx && ctx != webgpuContext()) notePaintChanged();
        ensureRare().webgpuContext = ctx;
    }
    void* webgpuContext() const { return rare_ ? rare_->webgpuContext : nullptr; }

    // Scene graph (opaque pointer — separate from canvasScene so both can coexist).
    void setSceneGraph(void* graph) {
        if (!graph && !rare_) return;
        if (graph && graph != sceneGraph()) notePaintChanged();
        ensureRare().sceneGraph = graph;
    }
    void* sceneGraph() const { return rare_ ? rare_->sceneGraph : nullptr; }

    // Iframe sub-document (opaque pointer — set by engine).
    void setIframeDoc(void* d, uint64_t id) {
        const bool had = (rare_ && rare_->iframeDoc != nullptr);
        const bool changed = had != (d != nullptr);
        if (changed && d) notePaintChanged();
        if (d || rare_) {
            auto& r = ensureRare();
            r.iframeDoc = d;
            r.iframeDocId = d ? id : 0;
        }
        if (changed && hasShadow()) {
            markStructureDirty();
            markDirty();
        }
    }
    void* iframeDoc() const { return rare_ ? rare_->iframeDoc : nullptr; }
    uint64_t iframeDocId() const { return rare_ ? rare_->iframeDocId : 0; }
    static bool isFrameHostTag(std::string_view tag) {
        return tag == "iframe" || tag == "IFRAME" || tag == "appview" || tag == "APPVIEW";
    }
    /// An <iframe> or <appview>, or an <embed> or <object> that shows its source.
    bool isFrameHost() const {
        const std::string_view tag = tagName();
        if (isFrameHostTag(tag)) return true;
        return (tag == "embed" || tag == "EMBED" || tag == "object" || tag == "OBJECT") && embedsPage();
    }
    /// What a frame shows: an <object>'s `data`, any other's `src`.
    const std::string& frameSource() const;
    /// Of an <embed> or <object>: its source is one bro shows, and has not
    /// failed to load (embedded_content.h).
    bool embedsPage() const;
    void setFailedFrameSource(const std::string& source) { ensureRare().failedFrameSource = source; }

    void setSceneLayerReady(bool ready) {
        if (!ready && !rare_) return;
        ensureRare().sceneLayerReady = ready;
    }
    bool sceneLayerReady() const { return rare_ ? rare_->sceneLayerReady : false; }

    const std::string& customValidity() const {
        static const std::string empty;
        return rare_ ? rare_->customValidity : empty;
    }
    void setCustomValidity(const std::string& m) {
        if (m.empty() && !rare_) return;
        ensureRare().customValidity = m;
        noteValidityInput();
    }

    // :valid and :invalid (0 neither, 1, 2), :in-range and :out-of-range, as
    // the document's validity pass left them (Document::refreshValidity).
    struct Validity {
        uint8_t state = 0, range = 0;
        bool operator==(const Validity&) const = default;
    };
    Validity validity() const { return validity_; }
    // The same once whatever changed since has been looked at; that of an
    // element in no document, which the pass does not reach, is worked out here.
    Validity currentValidity();
    void setValidity(Validity v);
    // Its ::before or ::after has carried an animation: they resolve with it.
    bool pseudoAnimated() const { return pseudoAnimated_; }
    void notePseudoAnimated() { pseudoAnimated_ = true; }
    // The user has edited it, or tried to submit its form: :user-invalid applies.
    bool userTouched() const { return userTouched_; }
    void setUserTouched(bool touched);
    // Something its validity depends on may have changed.
    void noteValidityInput();

    // What a form control is at, or null while its attributes say all of it.
    ControlState* controlState() const { return rare_ ? rare_->controlState.get() : nullptr; }
    ControlState& ensureControlState();
    // What attachInternals() keeps here (dom/element_internals.h), or null.
    ElementInternalsData* internals() const { return rare_ ? rare_->internals.get() : nullptr; }
    ElementInternalsData& ensureInternals();

    // Cached JS wrapper (opaque JSObject*, set by the binding layer). The DOM
    // holds a plain pointer with no ownership: the binding's element→wrapper map
    // keeps a strong reference to every cached wrapper, so a non-null value here
    // always points at a live wrapper. The wrapper's finalizer nulls this the
    // instant it is collected, and the detach/free paths clear it eagerly, so it
    // never dangles. Lets wrapElement() skip the per-crossing global lookup +
    // itoa + two hash lookups that dominated DOM traversal from JS.
    void* jsWrapper() const { return jsWrapper_; }
    void setJsWrapper(void* w) { jsWrapper_ = w; }

    // <template>.content: the parsed children of a <template>, in a fragment
    // that is NOT part of the tree and stays the same object. Null on any other
    // element, and on a <template> whose content has not been materialized yet.
    Element* templateContent() const { return rare_ ? rare_->templateContent : nullptr; }
    void setTemplateContent(Element* frag) {
        if (Element* prev = templateContent()) {
            if (prev->rare_ && prev->rare_->templateHost == this)
                prev->rare_->templateHost = nullptr;
        }
        if (frag || rare_) {
            ensureRare().templateContent = frag;
        }
        if (frag) {
            frag->isTemplateContent_ = true;
            frag->ensureRare().templateHost = this;
        }
    }
    Element* templateHost() const { return rare_ ? rare_->templateHost : nullptr; }

    // True on the fragment side of the link above: the orphan sweep keeps it,
    // empty or not, because the template points at it.
    bool isTemplateContent() const { return isTemplateContent_; }
    void setIsTemplateContent(bool val) { isTemplateContent_ = val; }

    // The element's namespace (DOM §4.9, `namespaceURI`). HTML unless the
    // parser put it in foreign content (<svg>, <math> subtrees) or
    // createElementNS named another. None is the null namespace; Other keeps
    // the URI it was given.
    enum class Namespace : uint8_t { HTML, SVG, MathML, None, Other };
    static constexpr const char* kHtmlNamespace = "http://www.w3.org/1999/xhtml";
    static constexpr const char* kSvgNamespace = "http://www.w3.org/2000/svg";
    static constexpr const char* kMathMLNamespace = "http://www.w3.org/1998/Math/MathML";
    Namespace ns() const { return ns_; }
    void setNs(Namespace ns) { ns_ = ns; if (rare_) rare_->otherNs.clear(); }
    // The URI, "" for the null namespace.
    std::string namespaceURI() const;
    // Sets from a URI: the three known ones map to their enum, "" to None.
    void setNamespaceURI(const std::string& uri);

    // Debug: false means the storage is ALREADY FREED (~Element stamps magic_), so
    // asking was itself a use-after-free. Whether a pointer is safe is for
    // Document::ownsNode / isNodeLive / resolveNode, which never deref.
    bool isAlive() const { return magic_ == 0xB00E; }

private:
    friend class Document;  // queueElementEvent counts its tasks
    friend struct RegistrySlot;  // custom_registry.cpp
    void incrementQueuedEventTasks() { ++ensureRare().queuedEventTasks; }
    void decrementQueuedEventTasks() {
        if (rare_ && rare_->queuedEventTasks > 0) --rare_->queuedEventTasks;
    }

    // ::before / ::after generated content, lazily allocated inside ElementRareData.
    struct PseudoData {
        std::string beforeContent;
        std::string afterContent;
        htmlayout::css::ComputedStyle beforeStyle;
        htmlayout::css::ComputedStyle afterStyle;
        htmlayout::layout::LayoutBox beforeBox;
        htmlayout::layout::LayoutBox afterBox;
        bool beforeActive = false;
        bool afterActive = false;
        std::unique_ptr<htmlayout::css::ComputedStyle> parts[2];   // partStyle()
        // ::footnote-call, laid out and painted where the footnote would be.
        struct Call {
            std::string content;
            htmlayout::css::ComputedStyle style;
            htmlayout::layout::LayoutBox box;
        };
        std::unique_ptr<Call> call;
    };

    struct ElementRareData {
        std::vector<std::pair<std::string, uint32_t>> jsListenerCounts;
        uint32_t queuedEventTasks = 0;
        std::unique_ptr<NativeListenerList> nativeListeners;
        ShadowRoot* shadowRoot = nullptr;
        std::vector<uint32_t> manualSlotted;
        uint64_t customRegistry = 0;
        Element* templateContent = nullptr;
        Element* templateHost = nullptr;
        std::string otherNs;
        std::string qualifiedName;
        std::vector<std::string> selectedFiles;
        std::vector<std::string> selectedRelativePaths;
        std::unique_ptr<PseudoData> pseudo;
        std::unique_ptr<ReplacedControl> control;
        std::string imageProbedSrc;
        int imageNaturalWidth = 0;
        int imageNaturalHeight = 0;
        std::shared_ptr<render::ImageRequest> imageRequest;
        int imageOrientation = 1;
        bool imageComplete = false;
        bool imageOk = false;
        ImageChoice imageChoice;
        std::string customValidity;
        std::shared_ptr<ElementInternalsData> internals;
        std::shared_ptr<ControlState> controlState;
        std::shared_ptr<NamespacedAttributes> nsAttributes;
        void* canvasScene = nullptr;
        void (*canvasSceneOnDestroy)(void*) = nullptr;
        void* webglContext = nullptr;
        void* kernelCanvas = nullptr;
        void* webgpuContext = nullptr;
        void* sceneGraph = nullptr;
        void* iframeDoc = nullptr;
        uint64_t iframeDocId = 0;
        std::string failedFrameSource;
        bool sceneLayerReady = false;
    };

    ElementRareData& ensureRare() {
        if (!rare_) rare_ = std::make_unique<ElementRareData>();
        return *rare_;
    }
    PseudoData& ensurePseudo() {
        auto& r = ensureRare();
        if (!r.pseudo) r.pseudo = std::make_unique<PseudoData>();
        return *r.pseudo;
    }
    static inline std::atomic<uint32_t> s_footnoteCallEpoch{0};
    static inline std::atomic<int> s_footnoteCalls{0};

    // Stamps `from` and its ancestors (notePaintChanged).
    static void stampPaint(Node* from);

    // takeMarkedChildren's record, kept by a list once it is long.
    struct MarkedChildren {
        std::vector<const Node*> style, layout;   // compared, never followed
        bool allStyle = false, allLayout = false;
    };
    // `child` null: one that is not in this element's own list (a shadow root's).
    void noteMarkedChild(const Node* child, bool style, bool layout);
    std::unique_ptr<MarkedChildren> marked_;

    // Hot inline fields
    std::string tag_;
    StringFlatMap attributes_;
    StyleProxy style_;
    std::atomic<uint64_t> paintStamp_{0};
    uint64_t styleStamp_ = 0;
    uint64_t stackScanEpoch_ = 0;
    uint64_t scrollLayerScanEpoch_ = 0;
    StyledPlace styledPlace_;
    float scrollTop_ = 0.0f;
    float scrollLeft_ = 0.0f;
    uint32_t magic_ = 0xB00E;

    // htmlayout integration
    htmlayout::css::ComputedStyle computedStyle_;
    std::shared_ptr<const StyleShareKey> styleShareKey_;
    uint64_t inheritToken_ = 0;
    htmlayout::layout::LayoutBox layoutBox_;
    uint64_t layoutGen_ = 0;
    std::unique_ptr<htmlayout::layout::LayoutNode> retainedLayout_;

    void* jsWrapper_ = nullptr;
    std::unique_ptr<ElementRareData> rare_;

    // Packed flags (contiguous bytes, zero internal padding).
    Namespace ns_ = Namespace::HTML;
    uint8_t scrollLayerScanVeto_ = 0;
    bool hasStyleAttr_ = false;
    bool isTemplateContent_ = false;
    bool dirty_ = false;
    bool layoutDirty_ = false;
    bool hitBoundsDirty_ = false;
    bool selectorDirty_ = true;
    bool selfMatchDirty_ = false;
    bool hoverScopeDirty_ = false;
    bool structureDirty_ = false;
    bool childListDirty_ = false;
    bool focusScopeDirty_ = false;
    bool styleDescDirty_ = false;
    bool layoutDescDirty_ = false;
    bool scrollAbsorbed_ = false;
    bool stackScanFoundAny_ = false;
    bool stackSelfClear_ = false;
    bool scrollToBottom_ = false;
    bool styleSheetAdded_ = false;
    bool scriptStarted_ = false;
    bool scriptForceAsync_ = true;
    bool userTouched_ = false;
    bool pseudoAnimated_ = false;
    bool customDefined_ = false;
    Validity validity_;
    static inline AttributeHook s_attributeHook = nullptr;
};

} // namespace bro::dom

#include "dom/element_composed.h"
