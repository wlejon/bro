#pragma once
#include "dom/node.h"
#include "dom/event_target.h"
#include "dom/shadow_root.h"
#include "dom/style_proxy.h"
#include "dom/string_flat_map.h"
#include "dom/style_share.h"
#include "css/cascade.h"
#include "layout/box.h"
#include "dom/paint_geometry.h"
#include <atomic>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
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
    // the parser's (gumbo's SVG case adjustment applied). Unset means the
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
    uint32_t queuedEventTasks() const { return queuedEventTasks_; }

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
    NativeListenerList* nativeListeners() const { return nativeListeners_.get(); }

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

    // The draw traversal's stacking-context walk: whether a box below this
    // one is a stacking context or positioned, as of the paint epoch it was
    // looked at in. While nothing under it is stamped since, a subtree with
    // none is not walked again (DrawTraversal::buildStackingContextTree).
    // The draw traversal's scroll layer check (layout/scroll_layer.h): what in
    // this scroller's subtree keeps it from being composited as a layer of
    // its own (0: nothing), as of the paint epoch it was looked at in.
    uint64_t scrollLayerScanEpoch() const { return scrollLayerScanEpoch_; }
    uint8_t scrollLayerScanVeto() const { return scrollLayerScanVeto_; }
    void setScrollLayerScan(uint64_t epoch, uint8_t veto) {
        scrollLayerScanEpoch_ = epoch;
        scrollLayerScanVeto_ = veto;
    }
    uint64_t stackScanEpoch() const { return stackScanEpoch_; }
    bool stackScanFoundAny() const { return stackScanFoundAny_; }
    void setStackScan(uint64_t epoch, bool foundAny) {
        stackScanEpoch_ = epoch;
        stackScanFoundAny_ = foundAny;
    }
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

    // Owner document — storage and accessors live on Node (see node.h).

    // Resolve a relative URL against the owning Document's basePath.
    // Absolute paths are returned unchanged. Kept on Element so callers
    // that can't pull the full document.h (gumbo transitive include)
    // still have a convenient resolver — mirrors what Image and fetch do.
    std::string resolveUrl(const std::string& src) const;

    // Computed style (set by Cascade::resolve during style resolution)
    const htmlayout::css::ComputedStyle& computedStyle() const { return computedStyle_; }
    htmlayout::css::ComputedStyle& computedStyleMut() {
        styleShareKey_.reset();
        inheritToken_ = 0;
        notePaintChanged();
        return computedStyle_;
    }
    void setComputedStyle(htmlayout::css::ComputedStyle style) {
        computedStyle_ = std::move(style);
        notePaintChanged();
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
        if (!pseudo_) return empty;
        if (which == "before") return pseudo_->beforeContent;
        if (which == "after")  return pseudo_->afterContent;
        return empty;
    }
    // Whether a ::before/::after pseudo-element exists at all. A pseudo with
    // `content: ""` (empty string) still generates a box that participates in
    // layout (e.g. clearfix, block spacers), so box generation is gated on
    // this flag rather than on the content text being non-empty.
    bool hasPseudo(const std::string& which) const {
        if (!pseudo_) return false;
        if (which == "before") return pseudo_->beforeActive;
        if (which == "after")  return pseudo_->afterActive;
        return false;
    }
    const htmlayout::css::ComputedStyle& pseudoStyle(const std::string& which) const {
        static const htmlayout::css::ComputedStyle empty;
        if (!pseudo_) return empty;
        if (which == "before") return pseudo_->beforeStyle;
        if (which == "after")  return pseudo_->afterStyle;
        return empty;
    }
    const htmlayout::layout::LayoutBox& pseudoBox(const std::string& which) const {
        static const htmlayout::layout::LayoutBox empty;
        if (!pseudo_) return empty;
        if (which == "before") return pseudo_->beforeBox;
        if (which == "after")  return pseudo_->afterBox;
        return empty;
    }
    htmlayout::layout::LayoutBox& pseudoBoxMut(const std::string& which) {
        static htmlayout::layout::LayoutBox empty;
        if (which != "before" && which != "after") return empty;
        ensurePseudo();
        return (which == "before") ? pseudo_->beforeBox : pseudo_->afterBox;
    }
    void setPseudo(const std::string& which,
                   std::string content,
                   htmlayout::css::ComputedStyle style) {
        if (which != "before" && which != "after") return;
        ensurePseudo();
        notePaintChanged();
        if (which == "before") {
            pseudo_->beforeContent = std::move(content);
            pseudo_->beforeStyle = std::move(style);
            pseudo_->beforeActive = true;
        } else {
            pseudo_->afterContent = std::move(content);
            pseudo_->afterStyle = std::move(style);
            pseudo_->afterActive = true;
        }
    }
    void clearPseudos() {
        clearPseudo("before");
        clearPseudo("after");
    }
    void clearPseudo(const std::string& which) {
        if (!pseudo_) return;
        notePaintChanged();
        if (which == "before") {
            pseudo_->beforeContent.clear();
            pseudo_->beforeStyle.clear();
            pseudo_->beforeActive = false;
        } else if (which == "after") {
            pseudo_->afterContent.clear();
            pseudo_->afterStyle.clear();
            pseudo_->afterActive = false;
        }
        // Release the block once neither pseudo is live, so a transient pseudo
        // does not leave the heap footprint attached to the element forever.
        if (!pseudo_->beforeActive && !pseudo_->afterActive)
            pseudo_.reset();
    }

    // Shadow DOM
    ShadowRoot* attachShadow(ShadowRoot::Mode mode);
    ShadowRoot* shadowRoot() const { return shadowRoot_; }
    void clearShadowRoot() { shadowRoot_ = nullptr; }
    bool hasShadow() const { return shadowRoot_ != nullptr; }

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
    const std::vector<std::string>& selectedFiles() const { return selectedFiles_; }
    void setSelectedFiles(std::vector<std::string> paths) {
        selectedFiles_ = std::move(paths);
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

    // Replaced element controls
    layout::ElInput* inputControl() const { return inputControl_.get(); }
    layout::ElTextarea* textareaControl() const { return textareaControl_.get(); }
    layout::ElSelect* selectControl() const { return selectControl_.get(); }
    layout::ElSvg* svgControl() const { return svgControl_.get(); }
    layout::ElVideo* videoControl() const { return videoControl_.get(); }
    layout::ElTerminal* terminalControl() const { return terminalControl_.get(); }
    layout::ElRemoteView* remoteViewControl() const { return remoteViewControl_.get(); }

    // <img> intrinsic size — the decoded pixel dimensions of `src`.
    //
    // An <img> is a REPLACED element, and layout can only treat it as one if
    // it can answer "how big is it?". Without an answer it degenerates to an
    // empty inline box: zero-sized, and CSS width/height silently ignored
    // (correctly — those don't apply to non-replaced inlines), so the image
    // simply doesn't appear. Attributes and SVG data URLs used to be the only
    // sources of an answer, which is why a plain <img src="photo.png"> was
    // invisible.
    //
    // Filled in by engine::ensureReplacedElements, which resolves `src`
    // against the document base path and reads just the file header. Cached
    // against the src it was probed for so a src change re-probes, and a
    // layout pass never does I/O.
    int imageNaturalWidth() const { return imageNaturalWidth_; }
    int imageNaturalHeight() const { return imageNaturalHeight_; }
    /// The src these dimensions were probed for; empty until one is.
    const std::string& imageProbedSrc() const { return imageProbedSrc_; }
    void setImageNaturalSize(const std::string& src, int w, int h) {
        const bool sizeChanged = (w != imageNaturalWidth_ || h != imageNaturalHeight_);
        imageProbedSrc_ = src;
        imageNaturalWidth_ = w;
        imageNaturalHeight_ = h;
        // Same contract as the controls below: this size IS the <img>'s
        // intrinsic size, so a box laid out before the probe ran is the wrong
        // box and has to be recomputed. See noteReplacedControlInstalled().
        if (sizeChanged) markDirty();
    }

    // <img> load state, kept by layout/image_loading.cpp (which sets it; the
    // DOM only holds it): the decode request for the current src — shared
    // with every other image naming the same bytes, and with the painter —
    // whether that load has settled (`complete`) and as what (`ok`), and the
    // source's EXIF orientation (1..8), which the natural size above already
    // reflects (image-orientation: from-image, the default).
    const std::shared_ptr<render::ImageRequest>& imageRequest() const { return imageRequest_; }
    bool imageComplete() const { return imageComplete_; }
    // HTML's "already started" of a <script>: set for the parser's scripts
    // (the page's, and innerHTML's, which never run), and once a script
    // inserted by script ran (bronze_host/host_inserted_scripts.cpp).
    bool scriptStarted() const { return scriptStarted_; }
    void setScriptStarted(bool v) { scriptStarted_ = v; }
    bool imageOk() const { return imageOk_; }
    int imageOrientation() const { return imageOrientation_; }
    void setImageLoadState(std::shared_ptr<render::ImageRequest> req, bool complete, bool ok,
                           int orientation) {
        imageRequest_ = std::move(req);
        imageComplete_ = complete;
        imageOk_ = ok;
        imageOrientation_ = orientation;
    }

    // Pre-layout <select> selection. selectedIndex is a DOM property scripts
    // read and write before any frame, but the ElSelect control that stores it
    // is not created until the first layout pass. This carries a value set
    // before then; ElSelect::initSelectedIndex() adopts it when the control is
    // created. Without it, a selectedIndex assignment before layout is silently
    // lost — the setter no-ops and the getter reads back -1.
    bool hasPendingSelectedIndex() const { return pendingSelIndexSet_; }
    int  pendingSelectedIndex() const { return pendingSelIndex_; }
    void setPendingSelectedIndex(int i) { pendingSelIndex_ = i; pendingSelIndexSet_ = true; }

    // Layout-dirty this element because a replaced-element control (the thing
    // that gives it an intrinsic size) has just been installed. See the
    // definition in element.cpp.
    void noteReplacedControlInstalled(bool rebuildChildren = false);

    void setInputControl(std::unique_ptr<layout::ElInput> ctrl);
    void setTextareaControl(std::unique_ptr<layout::ElTextarea> ctrl);
    void setSelectControl(std::unique_ptr<layout::ElSelect> ctrl);
    void setSvgControl(std::unique_ptr<layout::ElSvg> ctrl);
    void setVideoControl(std::unique_ptr<layout::ElVideo> ctrl);
    void setTerminalControl(std::unique_ptr<layout::ElTerminal> ctrl);
    void setRemoteViewControl(std::unique_ptr<layout::ElRemoteView> ctrl);

    // Canvas scene (opaque pointer — set by engine, read by draw traversal).
    // The optional onDestroy hook is invoked from ~Element so the backing
    // CanvasScene can drop its dangling pointer to this Element the instant it
    // is freed — including the deferred-free path (drainPendingFrees), which
    // destroys the Element without waiting for the JS wrapper to be GC'd.
    void setCanvasScene(void* scene, void (*onDestroy)(void*) = nullptr) {
        canvasScene_ = scene;
        canvasSceneOnDestroy_ = onDestroy;
    }
    void* canvasScene() const { return canvasScene_; }

    // WebGL context (opaque pointer — set by engine, read by draw traversal)
    void setWebglContext(void* ctx) { webglContext_ = ctx; }
    void* webglContext() const { return webglContext_; }

    // A 'kernel' canvas's display (render::KernelCanvas; opaque pointer — set
    // by engine, read by draw traversal). It lives as long as the canvas.
    void setKernelCanvas(void* canvas) { kernelCanvas_ = canvas; }
    void* kernelCanvas() const { return kernelCanvas_; }

    // Scene graph (opaque pointer — set by engine, read by draw traversal for
    // 3D layer compositing). Non-null means the element HAS a live scene graph,
    // not merely that it once did: every engine path that reclaims a graph
    // clears this (Engine::pruneDetachedSceneGraphs / clearSceneGraphs), the
    // same contract canvasScene_ above keeps.
    void setSceneGraph(void* graph) { sceneGraph_ = graph; }
    void* sceneGraph() const { return sceneGraph_; }

    // Iframe sub-document (opaque pointer — set by engine, read by the draw
    // traversal and input routing). Points at the engine's IframeDoc hosting
    // this <iframe>'s isolated sub-document. Null for a plain element. `id` is
    // the IframeDoc's never-recycled id, the handle its composited layer is
    // recorded under.
    void setIframeDoc(void* d, uint64_t id) {
        // With a sub-document the box is replaced and its shadow tree is not
        // laid out; without one a shadow root's content is (a stopped
        // <appview>'s error card), so the box is rebuilt when that changes.
        const bool changed = (iframeDoc_ != nullptr) != (d != nullptr);
        iframeDoc_ = d;
        iframeDocId_ = d ? id : 0;
        if (changed && hasShadow()) {
            markStructureDirty();
            markDirty();
        }
    }
    void* iframeDoc() const { return iframeDoc_; }
    uint64_t iframeDocId() const { return iframeDocId_; }
    // The elements that host a sub-document in their box: <iframe>, and
    // <appview> (a folder app running inline as its own compartment).
    static bool isFrameHostTag(std::string_view tag) {
        return tag == "iframe" || tag == "IFRAME" || tag == "appview" || tag == "APPVIEW";
    }
    bool isFrameHost() const { return isFrameHostTag(tagName()); }

    // Whether the scene graph's last render produced a 3D layer to composite
    // here (set after each scene render, read by the draw traversal). The
    // image itself is resolved from the graph at composite time.
    void setSceneLayerReady(bool ready) { sceneLayerReady_ = ready; }
    bool sceneLayerReady() const { return sceneLayerReady_; }

    // Custom validity message (HTMLInputElement.setCustomValidity). Empty
    // string means no custom error — any other value is treated as a
    // validation failure and returned by validationMessage.
    const std::string& customValidity() const { return customValidity_; }
    void setCustomValidity(const std::string& m) { customValidity_ = m; }

    // Cached JS wrapper (opaque JSObject*, set by the binding layer). The DOM
    // holds a plain pointer with no ownership: the binding's element→wrapper map
    // keeps a strong reference to every cached wrapper, so a non-null value here
    // always points at a live wrapper. The wrapper's finalizer nulls this the
    // instant it is collected, and the detach/free paths clear it eagerly, so it
    // never dangles. Lets wrapElement() skip the per-crossing global lookup +
    // itoa + two hash lookups that dominated DOM traversal from JS.
    void* jsWrapper() const { return jsWrapper_; }
    void setJsWrapper(void* w) { jsWrapper_ = w; }

    // <template>.content — the parsed children of a <template>, held in a
    // DocumentFragment that is NOT part of the tree, so they never render and
    // never match a document query. Per spec the fragment is stable: the same
    // object every time .content is read, so mutations to it stick. Null on
    // every element that is not a <template>, and on a <template> whose content
    // has not been materialized yet.
    Element* templateContent() const { return templateContent_; }
    void setTemplateContent(Element* frag) {
        if (templateContent_ && templateContent_->templateHost_ == this)
            templateContent_->templateHost_ = nullptr;
        templateContent_ = frag;
        if (frag) {
            frag->isTemplateContent_ = true;
            frag->templateHost_ = this;
        }
    }
    // The <template> whose content this is, while it is. A clone of a
    // template's content carries isTemplateContent (it reads as a fragment)
    // but no host: nothing points at it, and it is an ordinary detached tree.
    // Document::freeNode clears the link when the template goes.
    Element* templateHost() const { return templateHost_; }

    // True on the fragment side of the link above. The orphan sweep frees any
    // parentless, childless #DOCUMENT-FRAGMENT it finds a wrapper for; a
    // <template> with no children owns exactly such a fragment, and it must
    // survive because the template still points at it.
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
    void setNs(Namespace ns) { ns_ = ns; otherNs_.reset(); }
    // The URI, "" for the null namespace.
    std::string namespaceURI() const;
    // Sets from a URI: the three known ones map to their enum, "" to None.
    void setNamespaceURI(const std::string& uri);

    // Debug: detect use-after-free
    //
    // NOTE: magic_ is stamped 0xDEAD by ~Element and nowhere else, so a false
    // return does not mean "live element in a bad state" — it means the storage
    // is ALREADY FREED and reading magic_ was itself a use-after-free. Never
    // call this to decide whether a pointer is safe to dereference; use
    // Document::ownsNode / isNodeLive / resolveNode, which never deref.
    bool isAlive() const { return magic_ == 0xB00E; }

private:
    std::string tag_;
    StringFlatMap attributes_;
    StyleProxy style_;
    // "style" is never stored in attributes_ (its value lives in style_), so
    // presence has to be tracked separately: a style attribute set to an
    // empty/all-removed declaration block still exists (getAttribute returns
    // "", not null) until removeAttribute("style") is called.
    bool hasStyleAttr_ = false;
    // Per-type count of live JS listeners; a type with none is erased, so
    // emptiness of a bucket is never a state that has to be reasoned about.
    std::unordered_map<std::string, uint32_t> jsListenerCounts_;
    uint32_t queuedEventTasks_ = 0;
    friend class Document;  // queueElementEvent counts its tasks
    // Allocated on the first C++ addEventListener. Most elements never get
    // one, and Element is instantiated in the millions by big documents.
    std::unique_ptr<NativeListenerList> nativeListeners_;
    ShadowRoot* shadowRoot_ = nullptr;
    Element* templateContent_ = nullptr;
    Element* templateHost_ = nullptr;
    // Namespace::Other only; heap so the common element pays 8 bytes.
    std::unique_ptr<std::string> otherNs_;
    // Only when it differs from the lower-cased tag (a camelCase SVG name, a
    // prefix, an upper-case createElementNS name): same 8-byte rule.
    std::unique_ptr<std::string> qualifiedName_;
    Namespace ns_ = Namespace::HTML;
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
    std::atomic<uint64_t> paintStamp_{0};
    bool scrollAbsorbed_ = false;
    // Stamps `from` and its ancestors (notePaintChanged).
    static void stampPaint(Node* from);
    uint64_t stackScanEpoch_ = 0;
    bool stackScanFoundAny_ = false;
    uint64_t scrollLayerScanEpoch_ = 0;
    uint8_t scrollLayerScanVeto_ = 0;
    StyledPlace styledPlace_;
    bool scrollToBottom_ = false;
    bool styleSheetAdded_ = false;
    float scrollTop_ = 0.0f;
    float scrollLeft_ = 0.0f;
    uint32_t magic_ = 0xB00E;
    std::vector<std::string> selectedFiles_;   // <input type=file>

    // htmlayout integration
    htmlayout::css::ComputedStyle computedStyle_;
    std::shared_ptr<const StyleShareKey> styleShareKey_;
    uint64_t inheritToken_ = 0;
    htmlayout::layout::LayoutBox layoutBox_;
    uint64_t layoutGen_ = 0;
    std::unique_ptr<htmlayout::layout::LayoutNode> retainedLayout_;

    // ::before / ::after generated content, lazily allocated (see accessors).
    // Null until an element actually has a pseudo-element resolved.
    struct PseudoData {
        std::string beforeContent;
        std::string afterContent;
        htmlayout::css::ComputedStyle beforeStyle;
        htmlayout::css::ComputedStyle afterStyle;
        htmlayout::layout::LayoutBox beforeBox;
        htmlayout::layout::LayoutBox afterBox;
        bool beforeActive = false;
        bool afterActive = false;
    };
    std::unique_ptr<PseudoData> pseudo_;
    void ensurePseudo() { if (!pseudo_) pseudo_ = std::make_unique<PseudoData>(); }

    // Replaced element controllers
    std::unique_ptr<layout::ElInput> inputControl_;
    std::unique_ptr<layout::ElTextarea> textareaControl_;
    std::unique_ptr<layout::ElSelect> selectControl_;
    // selectedIndex set before the layout control exists — see the accessors.
    int  pendingSelIndex_ = 0;
    bool pendingSelIndexSet_ = false;
    std::unique_ptr<layout::ElSvg> svgControl_;
    // <img> probed intrinsic size — see imageNaturalWidth().
    std::string imageProbedSrc_;
    int imageNaturalWidth_ = 0;
    int imageNaturalHeight_ = 0;
    // <img> load state — see imageRequest().
    std::shared_ptr<render::ImageRequest> imageRequest_;
    int imageOrientation_ = 1;
    bool imageComplete_ = false;
    bool imageOk_ = false;
    bool scriptStarted_ = false;
    std::unique_ptr<layout::ElVideo> videoControl_;
    std::unique_ptr<layout::ElTerminal> terminalControl_;
    std::unique_ptr<layout::ElRemoteView> remoteViewControl_;
    std::string customValidity_;
    void* canvasScene_ = nullptr;
    void (*canvasSceneOnDestroy_)(void*) = nullptr;
    void* webglContext_ = nullptr;
    void* kernelCanvas_ = nullptr;
    void* sceneGraph_ = nullptr;
    void* iframeDoc_ = nullptr;
    uint64_t iframeDocId_ = 0;
    void* jsWrapper_ = nullptr;
    bool sceneLayerReady_ = false;
};

// Template implementation — must be in header
template<typename Fn>
void Element::forEachComposedChild(Fn&& fn) const {
    // No shadow tree and no <slot> child: the composed children are the
    // children, read in place rather than copied (a per-frame walk of the whole
    // document called this for every element). By index, so a callback that
    // changes the list cannot step past its end.
    if (!hasShadow()) {
        const auto& kids = childNodes();
        bool slot = false;
        for (auto* n : kids)
            if (n->nodeType() == NodeType::Element && static_cast<const Element*>(n)->tagName() == "SLOT") {
                slot = true;
                break;
            }
        if (!slot) {
            for (size_t i = 0; i < kids.size(); ++i)
                if (kids[i]->nodeType() == NodeType::Element) fn(static_cast<Element*>(kids[i]));
            return;
        }
    }
    for (auto* node : composedChildNodes()) {
        if (node->nodeType() == NodeType::Element)
            fn(static_cast<Element*>(node));
    }
}

} // namespace bro::dom
