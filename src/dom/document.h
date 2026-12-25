#pragma once
#include "dom/node.h"
#include "dom/element.h"
#include "dom/text_node.h"
#include "dom/comment_node.h"
#include "dom/document_fragment.h"
#include "dom/document_type.h"
#include "dom/xml_nodes.h"
#include "dom/document_observers.h"
#include "dom/document_types.h"
#include "dom/shadow_root.h"
#include "dom/scroll_absorber.h"
#include "dom/scroll_motion.h"
#include "css/cascade.h"
#include "layout/box.h"
#include <thread>
#include <type_traits>
#include <utility>
#include <string>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <functional>

namespace bro::render { class Renderer; }
namespace htmlayout::html { struct Node; }
namespace bro::dom { class LayoutNodeAdapter; class TransitionManager; class AnimationManager; class WebAnimationManager; class SvgAnimations; }

namespace bro::dom {

class Range;
class Selection; struct PagedContent;

class Document: public DocumentObservers {
public:
    Document();
    // A document no other thread or document reaches (an <img>'s SVG, parsed
    // and painted on the image decoder thread): it stays out of the live-
    // document registry, which the main thread walks.
    struct Unlisted {};
    explicit Document(Unlisted);
    ~Document();
    // The thread that made it (a listed document's whole life is on it).
    std::thread::id ownerThread() const { return owner_; }

    // Parsing — parse HTML, extract <style> CSS, build DOM tree
    // uaCss: user-agent default styles (lowest priority in cascade)
    // authorCss: app/user stylesheets (normal author priority)
    void parse(const std::string& html, const std::string& authorCss = {},
               const std::string& uaCss = {});
    // Same, with the author CSS as separate sheets, each carrying the base its
    // relative URLs resolve against (a linked sheet's directory; empty = the
    // document's base path).
    struct AuthorSheet {
        std::string css;
        std::string baseUrl;
        std::string file;   // what to call it when something in it is told of
    };
    void parse(const std::string& html, const std::vector<AuthorSheet>& authorSheets,
               const std::string& uaCss);
    // Swap the linked sheets parse() was given for `sheets` (the same files
    // read again after an edit), in place: the DOM, the page's script state
    // and every other sheet (UA, <style>, shadow-scoped) stay, and the cascade
    // is rebuilt from the retained sheets, so @imports are read again too.
    // The next resolveStyles() re-resolves every element, as after a new sheet.
    void replaceLinkedSheets(const std::vector<AuthorSheet>& sheets);

    // Parse `xml` as an XML document (DOMParser's XML and SVG types) into
    // this FRESH document: names keep their case, prefixes resolve through
    // xmlns declarations, `<b/>` is an empty element, entities and CDATA
    // decode. A document that is not well-formed becomes the one DOMParser
    // hands back for it — a lone <parsererror> root in the Mozilla
    // parsererror namespace whose text says what and where — and this
    // returns false. document_xml.cpp.
    bool parseXml(const std::string& xml);
    // User-agent rules, for a document parse() is not given them with. Before parseXml.
    void addUserAgentSheet(const std::string& css);

    // Node creation — Document owns all nodes via ownedNodes_.
    Element* createElement(const std::string& tag);
    TextNode* createTextNode(const std::string& text);
    CommentNode* createComment(const std::string& data);
    ProcessingInstruction* createProcessingInstruction(const std::string& target, const std::string& data);
    CDataSection* createCDataSection(const std::string& data);
    AttrStandIn* createAttrStandIn();
    DocumentFragment* createDocumentFragment();

    // Native structural clone (the DOM cloneNode algorithm), owned by this
    // document. Elements, text and comment nodes are copied field by field —
    // never by serializing to markup and reparsing, which silently drops
    // everything markup cannot express (a <canvas>'s backing store, a
    // <select>'s live selection, custom-element upgrade state). Event
    // listeners are intentionally NOT copied, per spec. Every attribute is
    // copied, the id among them, so a clone can replace its original.
    Node* cloneNode(Node* src, bool deep);

    // The document's children (DOM §4.5): at most one doctype, at most one
    // element, comments and processing instructions. None has a parentNode()
    // in this tree: documentNode() stands for the document where a node is
    // wanted (a Range's boundary) and lists them; treeParent() answers it.
    DocumentNode* documentNode() { return &documentNode_; }
    const std::vector<Node*>& topLevelNodes() const { return documentNode_.childNodes(); }
    bool isTopLevel(const Node* n) const;
    void insertTopLevel(Node* n, Node* before);   // `n`: parentless, of this document
    void removeTopLevel(Node* n);                 // `n` becomes a detached root
    DocumentType* doctype() const { return doctype_; }
    DocumentType* createDocumentType(const std::string& name, const std::string& publicId,
                                     const std::string& systemId);
    // Put one in the place of the last (null: only take that out). `body()`
    // follows the element.
    void setDoctype(DocumentType* dt);
    void setDocumentElement(Element* el);
    // An XML document: createElement keeps case, in the null namespace.
    bool isXml() const { return xml_; }
    void setXml(bool xml) { xml_ = xml; }
    // `document.contentType`: an XML document's is its maker's.
    const std::string& contentType() const { return contentType_; }
    void setContentType(std::string type) { contentType_ = std::move(type); }

    // Allocate a ShadowRoot owned by this document
    ShadowRoot* allocateShadowRoot(Element* host, ShadowRoot::Mode mode);

    // Move `node` (and its whole subtree) into this document: transfers the
    // owning unique_ptr out of the source document, retargets ownerDocument,
    // and moves element-id registrations. This is the DOM "adopt" algorithm —
    // pre-insertion runs it whenever a node's ownerDocument differs from the
    // target's, so appendChild across documents works instead of leaving the
    // node owned (and eventually freed) by a document it no longer lives in.
    // Detaches from any current parent first, per spec. Returns `node`.
    Node* adoptNode(Node* node);

    // Queue a node for deletion. The node is detached from ownedNodes_ and
    // held in pendingFrees_ until drainPendingFrees() runs. Deferral is
    // required because the document's last layout and the traversal under
    // way may still hold pointers to it — freeing synchronously while they
    // read would crash. Called after removal from tree + JS
    // wrapper invalidation.
    void freeNode(Node* node);

    // Empty `parent`'s child list for a wholesale rewrite (textContent=,
    // innerHTML=), DETACHING the element children instead of destroying them:
    // the caller may still hold them (jQuery's buildFragment takes a temporary
    // node's children, then clears it). They become parentless roots, still
    // owned by this document, their ids unregistered so a detached subtree
    // stops answering getElementById. Text and comment nodes are freed — unless the script
    // host has an identity for one (setNodeRetainQuery: a wrapper the program
    // holds, a MutationRecord naming it), in which case it is detached like an
    // element — or, with `deferFree`, detached and handed back for the caller
    // to free once it has reported the removal.
    void releaseChildrenPreservingElements(Node* parent,
                                           std::vector<Node*>* deferFree = nullptr);

    // DOM "replace all" (innerHTML =, textContent =): empty `parent`, run
    // `fill` to insert the new children, and report the whole change as ONE
    // childList notice — every removed node and every added one — instead of
    // a notice per inserted node (and none for the removal).
    void replaceAllChildren(Node* parent, const std::function<void()>& fill);

    // Asked before a released text/comment node is freed: true keeps it alive
    // as a detached node. The script host installs it (its node registry).
    using NodeRetainQuery = bool (*)(const Node*);
    static void setNodeRetainQuery(NodeRetainQuery q) { s_retainQuery = q; }

    // Free a detached subtree nothing outside the DOM holds any more: what
    // the script host has an identity for (the retain query) is kept —
    // detached, with its own subtree — and everything else is freed. The
    // disposal of content only the DOM ever saw: a Range's deleteContents,
    // whose removed nodes are otherwise unreachable and were kept until
    // teardown.
    void freeUnlessRetained(Node* root);

    // Every parentless node this document owns that nothing in the document
    // points at: not the root, not a <template>'s content, not a shadow root.
    // These are the trees a script host may prove unreachable and free — the
    // only way anything leaves this document once a script has detached it.
    void collectDetachedRoots(std::vector<Node*>& out) const;

    // The incremental form of the same question, for a script host that asks
    // it every frame and cannot afford to walk every node it owns. Once
    // tracking is on, every node this document allocates and every node that
    // loses its parent is queued; the host takes the queue and filters it with
    // isDetachedRoot. A queued pointer may since have been freed or adopted,
    // so the host checks ownsNode before touching one. Off by default, since
    // nothing would ever drain the queue.
    void setDetachTracking(bool on) { trackDetached_ = on; if (!on) detachCandidates_.clear(); }
    bool detachTracking() const { return trackDetached_; }
    void noteDetachCandidate(Node* n) { if (trackDetached_) detachCandidates_.push_back(n); }
    void takeDetachCandidates(std::vector<Node*>& out) { out.swap(detachCandidates_); detachCandidates_.clear(); }
    // A parentless node nothing in the document points at: not the root, not a
    // <template>'s content, not a shadow root. Only for a node ownsNode says
    // is alive.
    bool isDetachedRoot(const Node* n) const;

    // Free a detached tree whole: its nodes, and the template contents and
    // shadow roots its elements own, which freeNode alone would strand as
    // parentless nodes nothing points at any more. A no-op for a node with a
    // parent or one this document does not own.
    void freeDetachedTree(Node* root);

    size_t ownedNodeCount() const { return ownedNodes_.size(); }

    // Nodes allocated by every document, ever. A script host compares it
    // across frames to learn that trees were built without walking them.
    static uint64_t nodeAllocations() { return s_nodeAllocations; }

    // Destroy any nodes queued by freeNode(). Caller must guarantee nothing
    // still reads them: the document laid out since they left it.
    void drainPendingFrees();
    // Subtrees queued by freeNode() and not yet destroyed.
    size_t pendingFreeCount() const { return pendingFrees_.size(); }

    // Visit every Element whose memory is still alive in this document, owned
    // or queued in pendingFrees_ (with their subtrees), some more than once.
    // Engine teardown severs Element->CanvasScene back-pointers by it: a scene
    // does not reliably name every element that holds it.
    void forEachLiveElement(const std::function<void(Element*)>& fn);

    // True if `n` is still a node owned by this document (i.e. present in
    // ownedNodes_ and not queued for deferred free). Use this to validate
    // raw Node* pointers held across frames — e.g. Range endpoints, cached
    // hit-test results — before dereferencing them.
    bool ownsNode(const Node* n) const;

    // The elements holding a non-zero scroll offset (Element::
    // setScrollTopValue / setScrollLeftValue keep it), so re-clamping offsets
    // after a layout (engine::clampScrollOffsets) looks at them rather than
    // walking the document. Raw pointers that are never read before ownsNode
    // says the node is still this document's: a freed or adopted-away element
    // pins nothing and drops out when next visited.
    void noteScrollOffset(Element* e, bool nonZero) {
        if (nonZero) scrolled_.insert(e);
        else scrolled_.erase(e);
    }
    // Bumped by every element scroll that moves (Element::setScrollTopValue /
    // Left) and the viewport's: what is under a still pointer may have
    // changed (engine recheckHover).
    void noteScrolled(Element* e, float x, float y) {  // `e` (null: the viewport) moved from (x, y)
        ++scrollGeneration_;
        if (cascade_.usesScrollState()) markDirty();
        if (scrollMotion_) scrollMotion_->noteMoved(e, x, y);
    }
    // Smooth scrolls, snapping and scrollend (dom/scroll_motion.h): only in
    // the document an engine moves on each frame. In another, null, and a
    // scroll is where it was sent at once.
    void enableScrollMotion() { scrollMotion_ = std::make_unique<ScrollMotion>(*this); }
    ScrollMotion* scrollMotion() { return scrollMotion_.get(); }
    uint64_t scrollGeneration() const { return scrollGeneration_; }
    void forgetScrolled(Element* e) {
        scrolled_.erase(e);
        if (scrollMotion_) scrollMotion_->forget(e);
    }

    // Who may take an element's scroll with no paint (dom/scroll_absorber.h).
    void setScrollAbsorber(ScrollAbsorber* a) { scrollAbsorber_ = a; }
    bool absorbScroll(Element* e, float scrollLeft, float scrollTop) {
        return scrollAbsorber_ && scrollAbsorber_->absorbScroll(e, scrollLeft, scrollTop);
    }
    const std::unordered_set<Element*>& scrolledElements() const { return scrolled_; }

    // The elements whose computed overflow scrolls on an axis (auto / scroll),
    // kept as each one's style is set (Element::setComputedStyle): the only
    // ones that can show a scrollbar, so the bars are drawn from here rather
    // than from a walk of the whole document. Raw pointers, read only after
    // ownsNode says the element is still ours (as scrolledElements).
    void noteScrollContainer(Element* e, bool scrolls) {
        if (scrolls) scrollContainers_.insert(e);
        else scrollContainers_.erase(e);
    }
    void forgetScrollContainer(Element* e) { scrollContainers_.erase(e); }
    const std::unordered_set<Element*>& scrollContainers() const { return scrollContainers_; }

    // The elements holding a <video> control (Element::setVideoControl), the
    // ones the frame loop pumps media events for; same discipline as
    // scrollContainers.
    void noteVideoElement(Element* e, bool has) {
        if (has) videoElements_.insert(e);
        else videoElements_.erase(e);
    }
    const std::unordered_set<Element*>& videoElements() const { return videoElements_; }

    // True if `n`'s memory is still alive: owned, or queued in pendingFrees_.
    // A pointer-value lookup that never dereferences `n`, so safe on a
    // dangling one.
    bool isNodeLive(const Node* n) const;

    // Behind NodeHandle: `ptr` iff isNodeLive and the node there still carries
    // nodeId `id`. Ids are never recycled, so a reused address does not pass.
    Node* resolveNode(const Node* ptr, uint32_t id) const;

    // True if `doc` points at a live Document. Documents register/unregister
    // in ctor/dtor (main thread only), letting NodeHandle survive its whole
    // document being destroyed (e.g. a closed system panel).
    static bool isLiveDocument(const Document* doc);
    // Every live document's paint is stale (a picture they may show finished
    // decoding off the page thread): each repaints on its next frame.
    static void markAllPaintDirty();

    // Queries
    Element* getElementById(const std::string& id);
    Element* querySelector(const std::string& selector);
    std::vector<Element*> querySelectorAll(const std::string& selector);

    // Tree accessors
    // The first <body> or <frameset> of an <html> root, and its first <head>.
    Element* body() const;
    Element* head() const;
    Element* documentElement() const { return documentElement_; }

    // Focus tracking
    // (Of an SVG or XML document without a body, its root.)
    Element* activeElement() const {
        if (focusedElement_) return focusedElement_;
        Element* b = body();
        return b ? b : documentElement_;
    }
    void setActiveElement(Element* el);
    // The element the URL's fragment names, :target. Null once it is freed.
    Element* targetElement() const;
    void setTargetElement(Element* el);
    // Something under `from` (or at it, with `includeSelf`) changed that a
    // :has() can read — a child added or removed, a class or attribute, focus,
    // hover: re-match the ancestors (and, for a sibling-reading :has(), the
    // earlier siblings) a :has() rule can be about, and below or beside them
    // as far as the rule's combinators reach (Cascade::hasReach).
    void invalidateHasAround(Element* from, bool includeSelf);

    // :focus-visible (Selectors 4 §9.4), with the browsers' heuristic: the
    // indicator shows when focus arrived by keyboard (or by script while the
    // user was last using the keyboard), and always for a text field; a
    // click that focuses a button does not show it, and a key pressed while
    // such an element has focus then does. The modality is the user's, so
    // it is shared by every document (main thread only).
    bool focusVisible() const { return focusedElement_ && focusVisible_; }
    // The engine reports each user input: a non-modifier key (true) or a
    // pointer press (false).
    static void noteInputModality(bool keyboard);

    // ---------- The top layer (CSS Position 4 §top-layer, HTML §6.3) ----------
    // An ordered set of elements painted above the whole document, each over
    // its own ::backdrop, in insertion order (last = topmost), outside z-index,
    // stacking contexts and overflow clips; hit testing tries them first. A
    // modal dialog and a popover are in it. `modal`: all outside it is inert,
    // and the topmost such entry is the "blocking element" (:modal).
    // `requiredAttribute`: an entry whose element lost it goes (pruneTopLayer).
    struct TopLayerEntry {
        Element* element = nullptr;
        bool modal = false;
        std::string requiredAttribute;
        // An open popover (:popover-open); the button that opened it, and
        // what had focus before. Read the two only after ownsNode.
        bool popover = false;
        Element* invoker = nullptr;
        Element* focusBefore = nullptr;
        bool fullscreen = false;   // put there by addFullscreen
    };
    // Append (moving it to the top when already present).
    void addToTopLayer(Element* el, bool modal, std::string requiredAttribute = {});
    void addPopover(Element* el, Element* invoker, Element* focusBefore);
    // The elements shown fullscreen, each over the one before (Fullscreen API;
    // bronze_host/host_fullscreen.cpp has the window follow). The document
    // element is one without being in the top layer. fullscreenElement: the
    // last of them, or null.
    void addFullscreen(Element* el);
    bool removeFullscreen(Element* el);
    Element* fullscreenElement() const;
    bool isFullscreen(const Element* el) const;   // any of them: `:fullscreen`
    // False when `el` was not in the top layer.
    bool removeFromTopLayer(Element* el);
    bool isInTopLayer(const Element* el) const;
    const std::vector<TopLayerEntry>& topLayer() const { return topLayer_; }
    // What is painted there, bottom to top: the entries, and the elements that
    // left while a transition holds their `overlay` at auto.
    std::vector<Element*> topLayerPainted() const;
    bool paintsInTopLayer(const Element* el) const;
    // The topmost modal entry, or null.
    Element* topLayerBlockingElement() const;
    // True when a blocking element exists and `node` is outside it: not a
    // shadow-including inclusive descendant of it, nor of a top-layer entry
    // above it. Inert nodes are not hit, not focusable and not activatable.
    bool isInert(const Node* node) const;
    // Drop entries whose element left the document or lost its required
    // attribute. Cheap when the top layer is empty. Returns true if any went.
    bool pruneTopLayer();

    // Title (HTML 3.1.5): an SVG document's is its root's own <title>, any
    // other's the first HTML <title>, its white space collapsed. Setting it
    // makes the element where there is none, in a <head> or an <svg> root.
    Element* titleElement() const;
    std::string title() const;
    void setTitle(const std::string& title);
    // Called after setTitle (document.title = ...) with the new title: how the
    // engine keeps the window's title following the page's.
    void setTitleListener(std::function<void(const std::string&)> fn) { titleListener_ = std::move(fn); }

    // The document's readiness (HTML "current document readiness"):
    // "complete" for a document no page loads (DOMParser's, an SVG image's);
    // a page's is set "loading" before its scripts run (the engine's app
    // document, a sub-document) and is "interactive" once parsing is over
    // (deferred and module scripts, then DOMContentLoaded), "complete" from
    // just before the window's load event. dom::advanceDocumentReadiness
    // (event_dispatch.h) changes it and fires readystatechange.
    const std::string& readyState() const { return readyState_; }
    void setReadyState(std::string state) { readyState_ = std::move(state); }

    // The document's URL (document.URL, location.href): bro://app/ and the
    // page's path in the app folder, its query and fragment; empty for a
    // document no page loaded, which reads as the app's root.
    const std::string& url() const { return url_; }
    void setUrl(std::string url) { url_ = std::move(url); }

    // State the host keeps for this document and drops with it, by name: the
    // event handler attributes of its window and of the document itself
    // (bronze_host/host_event_handlers.cpp). Opaque here.
    std::unordered_map<std::string, std::shared_ptr<void>>& hostSlots() { return hostSlots_; }

    // Dirty tracking. Two levels:
    //  - dirty_       : the frame needs a re-record (paint). Set by everything.
    //  - layoutDirty_ : the frame also needs a full layoutTree() pass. Set by
    //                   markDirty() (the conservative default — any change might
    //                   move geometry) and markStructureDirty(), but NOT by
    //                   markPaintDirty(). The hover restyle uses markPaintDirty
    //                   because :hover rules are almost always paint-only
    //                   (background/color); if a :hover rule DOES change a
    //                   layout-affecting property, resolveStyles() detects it via
    //                   the computed-style diff and calls promoteLayoutDirty(),
    //                   so geometry stays correct. This is what keeps hover (and
    //                   any paint-only restyle) off the O(N) re-layout that
    //                   otherwise runs on every mouse move.
    //
    // Layout is incremental (htmlayout::layout::layoutTree reuses the geometry
    // of any subtree that didn't change), so the pass also needs to know *what*
    // changed. Element::markDirty() records that on the element and calls
    // markElementDirty() here; Document::markDirty() is the unattributed
    // version — the caller can't name an element, so the whole tree is
    // relaid-out. Prefer the element form wherever there is an element.
    void markDirty() { dirty_ = true; layoutDirty_ = true; fullLayout_ = true; ++mutationEpoch_; }
    void markElementDirty() { dirty_ = true; layoutDirty_ = true; ++mutationEpoch_; }
    void markPaintDirty() { dirty_ = true; ++mutationEpoch_; }

    // Counts the marks above. Anything that brings this document up to date
    // outside the frame loop — Engine::flushLayoutForRead, laying out because
    // JS asked how wide something is — remembers the epoch it flushed at, so a
    // run of geometry reads with nothing mutated between them costs one pass
    // and not one per read. A counter rather than a "clean" flag because the
    // marks come from a hundred call sites and only one place has to notice.
    uint64_t mutationEpoch() const { return mutationEpoch_; }

    /// "The boxes in this tree were computed from the DOM as it stands now."
    /// Set by whoever lays the document out off the frame loop's schedule;
    /// read by the next such caller to decide it has nothing to do. The frame
    /// loop does not participate — it lays out because the frame needs it, not
    /// because someone asked a question.
    bool layoutIsCurrent() const { return layoutCurrentEpoch_ == mutationEpoch_; }
    void noteLayoutCurrent() { layoutCurrentEpoch_ = mutationEpoch_; }
    // An inline style wrote a bare `inherit`. We do not know here whether the
    // property inherits, so take the safe branch and stop scoping restyles.
    void noteForcedInherit() { forcedInherit_ = true; }

    // Did this class change touch a class that some selector names in an
    // ancestor position — i.e. can it re-match this element's descendants?
    // Only the classes that were actually added or removed are asked; a rewrite
    // of the same set changes nothing.
    bool classChangeAffectsDescendants(const std::string& oldCls,
                                       const std::string& newCls) const;
    // The same question sideways: did it touch a class some selector names
    // before a sibling combinator (`.a.on + .b`)? Then the element's later
    // siblings re-match. siblingQualifiers(): some selector has a compound a
    // sibling combinator leads from (an id or attribute change asks this).
    bool classChangeAffectsSiblings(const std::string& oldCls,
                                    const std::string& newCls) const;
    bool siblingQualifiers() const;
    // Form validity as selectors read it (document_validity.cpp).
    void noteValidityChange() { validityStale_ = true; }
    void refreshValidity();
    void promoteLayoutDirty() { layoutDirty_ = true; ++mutationEpoch_; }
    void markStyleElementChanged() { styleElsDirty_ = true; }
    bool isDirty() const { return dirty_; }
    bool isLayoutDirty() const { return layoutDirty_; }
    void clearDirty() { dirty_ = false; layoutDirty_ = false; }

    // Structure dirty — DOM nodes were added or removed somewhere this frame.
    // Consumers read isStructureDirty() to re-scan for things that follow the
    // DOM's shape (replaced-element controls, iframe documents).
    //
    // Also arms a style-element reconcile: a subtree that just changed may have
    // brought in (or repopulated) a <style>, so resolveStyles re-scans for any
    // whose CSS isn't in the cascade yet.
    //
    // This is the element-attributed form: Element::markStructureDirty() has
    // already recorded *which* element's children moved, so the layout tree
    // rebuilds that node's children and keeps every other subtree's geometry.
    void markElementStructureDirty() {
        structureDirty_ = true; dirty_ = true; layoutDirty_ = true; styleElsDirty_ = true;
        ++mutationEpoch_;
    }
    // ...and this is the unattributed form, for a change no element can be
    // pinned to: a reparse, a fresh documentElement. Throw the layout tree away
    // and rebuild it whole. Prefer the element form wherever there is an element
    // — on a few-thousand-element document this one costs ~150ms.
    void markStructureDirty() {
        markElementStructureDirty();
        rebuildLayoutTree_ = true;
        fullLayout_ = true;
    }
    bool isStructureDirty() const { return structureDirty_; }
    void clearStructureDirty() { structureDirty_ = false; }

    htmlayout::css::Cascade& cascade() { return cascade_; }
    bool registerCustomProperty(const htmlayout::css::PropertyRule& rule);   // CSS.registerProperty(); false: refused

    // Resolve computed styles for all elements in the tree
    void resolveStyles();

    // Set transition/animation managers (optional, set by Engine).
    void setTransitionManager(TransitionManager* tm, double time) {
        transitionManager_ = tm;
        transitionTime_ = time;
    }
    TransitionManager* transitionManager() const { return transitionManager_; }
    void setAnimationManager(AnimationManager* am) {
        animationManager_ = am;
    }
    void setWebAnimationManager(WebAnimationManager* wam) {
        webAnimationManager_ = wam;
    }
    // The time a style resolve starts transitions and animations at and
    // samples them at. With a clock it is read at the start of each resolve
    // (a sub-document, styled on the main thread: the engine's scaled clock,
    // whichever path resolves it); without one it is what
    // setTransitionManager last gave (the app document: its pass's time).
    void setAnimationClock(std::function<double()> clock) { animationClock_ = std::move(clock); }
    // The time the last resolve sampled them at.
    double animationTime() const { return transitionTime_; }
    // Its SVG animation elements (dom/svg_animation.h), sampled at that same
    // time by each resolve; null while it never had one.
    SvgAnimations* svgAnimations() const { return svgAnimations_.get(); }
    // The same, made where there is none: a clock set before the first
    // animation element is that element's.
    SvgAnimations& ensureSvgAnimations();

    // Perform layout on the tree using htmlayout
    void performLayout(float viewportWidth, htmlayout::layout::TextMetrics& metrics);
    void performLayout(float viewportWidth, float viewportHeight, htmlayout::layout::TextMetrics& metrics);

    using Perf = DocumentPerf;
    const Perf& perf() const { return perf_; }
    void resetPerf() { perf_ = {}; }

    // Persistent layout-node tree. Rebuilt when structureDirty_ is set (DOM
    // mutations, shadow/slot changes, display toggles); reused across layouts
    // when only styles/sizes change. Hit testing walks this tree directly.
    LayoutNodeAdapter* layoutRoot() const { return layoutRoot_.get(); }

    // ID map management (called by elements when id attribute changes).
    // Unregistering names the element as well as the id: ids are not unique in
    // practice, and an erase by string alone drops whichever element currently
    // answers to it — see the note on idMap_.
    void registerElementId(const std::string& id, Element* elem);
    void unregisterElementId(const std::string& id, const Element* elem);
    // Whether an element, attached or not, has this id: one map lookup.
    bool hasIdCandidate(const std::string& id) const { return idMap_.count(id) != 0; }

    // Parse an HTML string and replace an element's children (innerHTML setter)
    void parseInnerHTML(Element* parent, const std::string& html);

    // Add a shadow-scoped stylesheet to the cascade; `owner` is the shadow
    // tree's <style> it came from.
    void addShadowStylesheet(ShadowRoot* sr, const std::string& css, Element* owner = nullptr);

    // --- CSSOM (document_cssom.cpp; the JavaScript is js/cssom_sheets.js) ---
    // A <style> or <link rel=stylesheet> element's sheet: whether it has one,
    // its CSS text (a CSSOM edit's text once one was made, else what the
    // element loaded), and its disabled flag.
    // Bring the sheets up to the tree first (a <style> appended or removed
    // this turn), as a browser's sheet list always is.
    void syncSheets() { if (styleElsDirty_ && reconcileStyleElements()) mediaRebuilt_ = true; }
    bool hasOwnedSheet(const Element* owner) const;
    std::string ownedSheetText(const Element* owner) const;
    bool ownedSheetDisabled(const Element* owner) const;
    // The sheet's rules are now `css` (insertRule, deleteRule, a rule's style
    // edited, replaceSync): the cascade is rebuilt, the element's own text is
    // left as it is.
    void setOwnedSheetText(Element* owner, const std::string& css);
    void setOwnedSheetDisabled(Element* owner, bool disabled);
    // A <style>'s children changed: its rules are those of its text again.
    void forgetSheetEdit(const Element* owner);
    // Its media are now these, whatever the element's attribute says; and what
    // its relative URLs are against ("" for the document).
    void setOwnedSheetMedia(Element* owner, const std::string& media);
    std::string ownedSheetBase(const Element* owner) const;
    // A <link rel=stylesheet> put in the tree after parse(), or given another
    // href: the loader is told of it once the sheets are next brought up to
    // the tree, reads it on a later task, and gives it to setLinkedSheet
    // (null: it could not be read, and the link has none). linkHref: the href
    // the link last asked for, "" for none. It is told as well of a <style>
    // whose sheet was just read, which owes a `load`.
    using SheetLoader = void (*)(Element* link);
    static void setSheetLoader(SheetLoader loader) { s_sheetLoader = loader; }
    void setLinkedSheet(Element* link, const AuthorSheet* sheet);
    std::string linkHref(const Element* link) const;
    // A <link>'s href, rel or media, or a <style>'s media, changed.
    void noteSheetAttribute() {
        if (parsingPage_) return;
        styleElsDirty_ = true;
        sheetsStale_ = true;
    }
    // The constructed sheets adopted by the document (scope null) or a shadow
    // root (scope = the ShadowRoot*), in order: they cascade after that
    // scope's own sheets.
    void setAdoptedSheets(void* scope, const std::vector<std::string>& css);
    // The document's adopted sheets are now this one, parsed already: a sheet
    // shared by many small documents (a scene's HtmlNodes) is parsed once.
    void setAdoptedSheet(const htmlayout::css::Stylesheet& sheet);
    // An element is being freed: its sheet goes with it.
    void forgetSheetOwner(const Element* owner);
    void forgetShadowScope(const ShadowRoot* sr, bool keepAdopted = false);

    // Scroll-to-bottom tracking — elements register here instead of walking DOM
    void addScrollToBottomElement(Element* el) { scrollToBottomElements_.insert(el); }
    void removeScrollToBottomElement(Element* el) { scrollToBottomElements_.erase(el); }
    const std::unordered_set<Element*>& scrollToBottomElements() const { return scrollToBottomElements_; }

    // Base path for resolving relative URLs
    void setBasePath(const std::string& path) { basePath_ = path; }
    // The file parse()'s page is, so that what is in a <style> of it can be
    // told of by file and line.
    void setPageFile(const std::string& path) { pageFile_ = path; }
    bool parsingPage() const { return parsingPage_; }

    // Where an element's value of a longhand property comes from: what each
    // sheet, its own style and its attributes say of it, the winner first
    // (htmlayout's Cascade::explain). Resolve the styles first.
    std::vector<htmlayout::css::ExplainedDeclaration> explainStyle(Element* element, const std::string& property);
    // The element `element` inherits from: its parent, or the host of its
    // shadow root; null for the root.
    Element* styleParentOf(const Element* element) const;
    const std::string& basePath() const { return basePath_; }
    // The page's import map (<script type="importmap">): each specifier key
    // ("three", or a prefix ending in '/', "three/addons/") with the file or
    // folder it names. Module scripts of this document resolve bare
    // specifiers through it.
    using ImportMap = std::vector<std::pair<std::string, std::string>>;
    void setImportMap(ImportMap map) { importMap_ = std::move(map); }
    const ImportMap& importMap() const { return importMap_; }

    // How far the viewport (this document's root scroller, when it has one)
    // is scrolled. Document space is the unscrolled page, so a fixed box —
    // which stays put in the viewport — sits at its layout position plus
    // this; element geometry reads it (computeAbsoluteFrame). The engine
    // that owns the scroll keeps it current; 0 in a document nothing scrolls.
    void setViewportScroll(float x, float y) { viewportScrollX_ = x; viewportScrollY_ = y; }
    float viewportScrollX() const { return viewportScrollX_; }
    float viewportScrollY() const { return viewportScrollY_; }
    // The viewport the last layout ran against (a sticky box against the
    // viewport is clamped inside it).
    float layoutViewportWidth() const { return layoutViewportW_; }
    /// Makes this document's viewport and root font size what vw and rem resolve
    /// against. The bases are one per thread, and another document (a frame, the
    /// page round it) leaves its own behind.
    void useLengthBases() const;
    float layoutViewportHeight() const { return layoutViewportH_; }

    // Viewport for @media evaluation. Call before parse() so stylesheets are
    // filtered against the real viewport; calling again later (window resize)
    // re-evaluates every retained sheet against the new size.
    void setMediaViewport(float w, float h);
    // The CSS text of every sheet in the cascade apart from the UA sheet
    // (linked, <style>, constructed, shadow-scoped, the viewer's), disabled
    // ones left out.
    std::vector<std::string> cascadeSheetSources() const;

    // Color scheme ("light" or "dark") for @media (prefers-color-scheme)
    // evaluation. Same contract as setMediaViewport: call before parse();
    // calling again later (OS theme flip, settings change) re-evaluates every
    // retained sheet and marks the document dirty for restyle.
    void setMediaColorScheme(const std::string& scheme);
    // "screen", or "print" while a page is made into a PDF (pdf/write/print.h).
    void setMediaType(const std::string& type);

    // While it is printed, what generated content has of the pages
    // (dom/paged_content.h), else null. A change restyles the document.
    void setPagedContent(PagedContent* paged);

    // What the viewer asks of every page (engine/viewer_style.h). A change restyles it all.
    void setViewerPrefs(const ViewerPrefs& prefs);
    // What the viewer's animation speed makes CSS durations (ViewerPrefs).
    float animationScale() const { return animationScale_; }

    // Device pixel ratio (dppx) for @media (resolution) and the -webkit-
    // device-pixel-ratio features. Same contract as setMediaViewport.
    void setMediaResolution(float dppx);

    // The current media evaluation context (viewport + color scheme). Default
    // constructed (0x0, light) until setMediaViewport/setMediaColorScheme run.
    const htmlayout::css::MediaContext& mediaContext() const { return mediaContext_; }

    // Resolve every light-dark() in a freshly cascaded style to the branch
    // its used colour scheme picks, and every system colour (Canvas,
    // CanvasText, ...) in a colour property to that scheme's value as rgb():
    // the style's `color-scheme` weighed
    // against the prefers-color-scheme setting above. The restyle pass runs
    // it on each element's style; a pseudo-element's style (::before,
    // ::selection, ...) goes through it too.
    void resolveColorSchemeValues(htmlayout::css::ComputedStyle& style) const;
    // bro's computed-value steps after the cascade (SVG size hints, absolute
    // font-size, colour scheme), for an element's style or starting style.
    void finishComputedStyle(Element* elem, htmlayout::css::ComputedStyle& computed,
                             const htmlayout::css::ComputedStyle* parentStyle);

    // Bumped whenever the media context actually changes (resize, scheme
    // flip). window.matchMedia re-evaluates its live MediaQueryLists when this
    // moves — a cheap "did anything media-relevant happen" probe per realm.
    uint64_t mediaGeneration() const { return mediaGeneration_; }

    // True between a media-context change and the resolveStyles() that
    // consumes it. matchMedia change delivery waits for this to clear so JS
    // observers always see styles consistent with the new context.
    bool mediaRestylePending() const { return mediaRebuilt_; }

    // ---------- Selection + live Range registry --------------------------
    // The Document owns a single Selection (window.getSelection()) and keeps
    // a set of live Range objects so it can update their endpoints when the
    // DOM mutates. Range::setDocument() registers/unregisters itself.
    Selection* selection();
    void registerRange(Range* r);
    void unregisterRange(Range* r);

    // Tell live ranges. Before a removal, which is still to be found; after
    // [offset, offset + count) became `newLen` bytes; after splitText, `tail`
    // holding [offset, end); before `from`, whose text is in `into` from
    // `offset` on now, goes; after a child came in at `index`.
    void notifyNodeRemoved(Node* removed);
    // While a node is moved (dom::moveUnder), its removal takes neither the
    // focus nor the top-layer entries in it.
    void setMovingNode(bool moving) { movingNode_ = moving; }
    // What matches :focus, :focus-within or :has(:focus) for `focused` where it
    // stands in the tree now re-resolves.
    void markFocusAround(Element* focused);
    void notifyTextDataChanged(Node* node, int offset, int count, int newLen);
    void notifyTextSplit(Node* node, int offset, Node* tail);
    void notifyTextMerged(Node* from, Node* into, int offset);
    void notifyChildInserted(Node* parent, int index);

    // Queue a `selectionchange` for the document (coalesced: one outstanding
    // at a time). A no-op until the host installs a task poster — the event
    // is a task, and the task queue belongs to the script host.
    void fireSelectionChange();
    using TaskPoster = void (*)(std::function<void()>);
    static void setTaskPoster(TaskPoster poster) { s_taskPoster = poster; }

    // Told on the main thread of a <track> that came into its parent or is
    // leaving it (`media`: the <audio> or <video> it is a child of), and of
    // one whose attribute changed (`media`: the <track>), and of an <audio> or
    // <video> that got or lost `controls`. It is called in the
    // middle of the change: the host looks at the tree in a task.
    using TrackNotice = void (*)(Element* media);
    static void setTrackNotice(TrackNotice notice) { s_trackNotice = notice; }
    void noteTrack(Node* track, Node* parent);
    void noteTrackAttribute(Element* track) {
        if (listed_ && s_trackNotice) s_trackNotice(track);
    }

    // Queue a trusted, non-bubbling, non-cancelable event named `type` at
    // `target` as a task (an <img>'s `load` / `error`). Dropped if the
    // element is gone by the time the task runs; a no-op without a poster.
    void queueElementEvent(Element* target, const char* type);

    // Delivers `notice` to the mutation observers (DocumentObservers), unless
    // a replace-all has muted them.
    void notifyMutation(const MutationNotice& notice);
    void muteMutations(bool on) { muteMutationNotices_ += on ? 1 : -1; }

private:
    // Push this frame's invalidation into the layout tree, right before layout
    // runs. Elements the document could attribute a change to dirty just their
    // own layout node and the ancestor chain above it. An unattributed change
    // (a new stylesheet, a rebuilt tree, a plain Document::markDirty) dirties
    // everything — the whole-document pass bro used to run unconditionally.
    void applyLayoutInvalidation();

    // Makes this document's nodes of a parsed node's children, under `to`.
    void appendParsed(const htmlayout::html::Node& from, Element* to);
    void collectElements(Node* node, std::vector<Element*>& out);
    // `parentEl`: the element this one inherits from (its parent, or the slot
    // it is assigned to); null for the document element.
    // `place`: where the element sits now, worked out by a parent whose child
    // list changed (null otherwise): it re-matches, and its subtree too when it
    // moved here or its place changed and the sheet can see that below it.
    void resolveStylesRecursive(Element* elem, Element* parentEl,
                                bool force = false, bool selectorForce = false,
                                bool hoverForce = false, bool focusForce = false,
                                const Element::StyledPlace* place = nullptr);

    // Style sharing (dom/style_share.h). The token naming the values `el`'s
    // style hands its children: equal tokens, equal handed-down values. Worked
    // out once per style an element takes, interned in inheritTokens_.
    uint64_t inheritTokenOf(Element* el);
    // Elements resolved in full earlier in this restyle walk, by key: a later
    // element under an equal key copies its style. Cleared around every walk,
    // so the pointers never outlive it.
    std::unordered_map<size_t, std::vector<Element*>> styleDonors_;
    std::unordered_set<Element*> scrolled_;  // noteScrollOffset
    std::unique_ptr<ScrollMotion> scrollMotion_;
    uint64_t scrollGeneration_ = 0;
    ScrollAbsorber* scrollAbsorber_ = nullptr;
    std::unordered_set<Element*> scrollContainers_;  // noteScrollContainer
    std::unordered_set<Element*> videoElements_;     // noteVideoElement
    struct InheritTokenEntry {
        uint64_t token;
        std::shared_ptr<const htmlayout::css::StyleMap> vars;  // keeps the address in the key unique
    };
    std::unordered_map<std::string, InheritTokenEntry> inheritTokens_;
    uint64_t nextInheritToken_ = 1;
    std::vector<uint32_t> matchScratch_;
    std::string tokenScratch_;
    StyleShareKey keyScratch_;
    // Add the CSS of any connected <style> element whose rules aren't in the
    // cascade yet (a runtime document.head.appendChild(styleEl)). Incremental —
    // it never clears the cascade, so UA / linked / shadow-scoped sheets and
    // @keyframes/@font-face survive. Runs from resolveStyles when armed.
    // Returns true if a sheet was actually added, which forces a full re-resolve
    // (the new rules can match elements nothing has marked dirty).
    bool reconcileStyleElements();

    // Generated content (::before / ::after) pass. Runs after style resolution.
    // Two modes, chosen by what the stylesheet actually uses:
    //   * counter()/counters()/quotes — a full document-order walk, threading
    //     counter scopes and quote-nesting depth so they resolve correctly.
    //   * anything else — only the elements re-resolved this pass (see
    //     restyled_), because a pseudo-element then depends solely on its
    //     originating element.
    // Populates each element's pseudo content/style via Element::setPseudo.
public:
    struct GenContentState;
private:
    void resolveGeneratedContent();
    void resolveGeneratedContentRecursive(Element* elem, int depth, GenContentState& st);
    void applyPseudo(Element* elem, const char* which, int depth, GenContentState& st);
    static void applyCounterOps(Element* elem, const htmlayout::css::ComputedStyle& style,
                                int depth, GenContentState& st);

    // Elements whose style was re-resolved by the current resolveStyles() pass.
    // Rebuilt every pass; never read outside one, so the pointers can't dangle.
    std::vector<Element*> restyled_;
    // The ones among them whose ::before / ::after can have changed. A pseudo's
    // style comes from the rules its originating element matches for it and
    // from what it inherits from that element, so a re-resolve that moved no
    // selector input and no inherited value (an inline left/top/transform
    // write, the common per-frame one) leaves it as it is.
    std::vector<Element*> pseudoRestyled_;

    // Sticky: some element in this document generates content whose value comes
    // from a counter scope or the quote-nesting depth. Set when such a value is
    // actually resolved (not merely present in a stylesheet — the UA sheet's
    // q::before would make that true everywhere), and never cleared, since the
    // element that tripped it may still be around.
    bool statefulGenContent_ = false;
    bool statefulOnScreen_ = false;   // as it was before pagedContent_ came
    PagedContent* pagedContent_ = nullptr;

    template<typename T, typename... Args>
    T* allocateNode(Args&&... args) {
        auto ptr = std::make_unique<T>(std::forward<Args>(args)...);
        T* raw = ptr.get();
        // Every owned node knows its document: NodeHandle needs it to
        // lifetime-check text/comment wrappers, and adoption needs it to
        // retarget a subtree.
        raw->setDocument(this);
        ownedNodes_[raw] = std::move(ptr);
        ++s_nodeAllocations;
        if (trackDetached_) detachCandidates_.push_back(raw);
        if constexpr (std::is_same_v<T, Element>) noteSvgAnimation(raw);
        return raw;
    }

    // `el` is this document's: kept by svgAnimations_ when it is an <animate>
    // or another of them.
    void noteSvgAnimation(Element* el);
    std::unique_ptr<SvgAnimations> svgAnimations_;
    // An animation of any kind can lay a value over `el`'s computed style.
    bool hasStyleOverlay(const Element* el) const;

    bool trackDetached_ = false;
    std::vector<Node*> detachCandidates_;

    static inline uint64_t s_nodeAllocations = 0;

    // adoptNode helper: retarget a single node (see document.cpp).
    void adoptOne(Node* node, Document* src);

    Node* root_ = nullptr;
    Element* documentElement_ = nullptr;
    DocumentType* doctype_ = nullptr;
    DocumentNode documentNode_{this};
    void swapTopLevel(Node* old, Node* fresh, bool atFront);
    bool xml_ = false;
    std::string contentType_ = "text/html";
    Element* focusedElement_ = nullptr;
    Element* target_ = nullptr;                      // read through targetElement()
    uint32_t targetId_ = 0;
    bool movingNode_ = false;                        // see setMovingNode()
    bool focusVisible_ = false;                     // see focusVisible()
    static bool isTextEntry(const Element* el);      // a field that always shows its focus
    static inline bool s_keyboardModality = true;    // last user input was a key (before any: script focus shows)
    std::vector<TopLayerEntry> topLayer_;
    std::vector<Element*> fullscreen_;               // null: the document element
    struct LeavingTopLayer { Element* el; uint32_t id; const Element* under; };
    std::vector<LeavingTopLayer> leavingTopLayer_;   // in the order they left
    void setOverlay(Element* el, htmlayout::css::ComputedStyle& style) const;   // `overlay` is the engine's to set
    bool dirty_ = false;
    uint64_t mutationEpoch_ = 0;
    uint64_t layoutCurrentEpoch_ = UINT64_MAX;   // never "current" before a pass
    bool layoutDirty_ = false;
    bool structureDirty_ = false;
    bool rebuildLayoutTree_ = false;
    bool validityStale_ = true;
    bool styleElsDirty_ = false;  // a <style> may need adding to the cascade
    bool hadGeneratedContent_ = false;
    bool fullLayout_ = true;
    // The cascade (or an inline write) forced `inherit` on a non-inherited
    // property somewhere, so resolveStylesRecursive cannot scope a restyle by
    // diffing inherited values alone. Sticky once seen. See noteForcedInherit().
    bool forcedInherit_ = false;      // relayout the whole tree, not just what changed
    Perf perf_;
    std::string basePath_;
    std::string pageFile_;
    bool parsingPage_ = false;
    ImportMap importMap_;
    // Every element that has claimed an id, keyed by the id: a list, for two
    // elements can hold one id at once (a redraw that builds its replacement
    // before clearing the old content). Detached ones stay in it;
    // getElementById decides which candidate is in the document now.
    std::unordered_map<std::string, std::vector<Element*>> idMap_;
    std::function<void(const std::string&)> titleListener_;
    std::string readyState_ = "complete";
    std::string url_;
    std::unordered_map<std::string, std::shared_ptr<void>> hostSlots_;
    std::unordered_map<Node*, std::unique_ptr<Node>> ownedNodes_;

    // Nodes moved out of ownedNodes_ by freeNode() but not yet destroyed.
    // Drained by the engine when no other thread is reading the DOM.
    std::vector<std::unique_ptr<Node>> pendingFrees_;
    // Pointer-value index of the nodes currently in pendingFrees_, so liveness
    // of a raw Node* can be answered without dereferencing it. Kept in sync
    // with pendingFrees_ (insert in freeNode, cleared in drainPendingFrees).
    std::unordered_set<Node*> pendingSet_;

    // Persistent layout tree (see layoutRoot()).
    std::unique_ptr<LayoutNodeAdapter> layoutRoot_;
    // Bumped whenever layout dirtied the whole tree for a document-wide input
    // (the viewport, the root font size). A layout subtree parked on a removed
    // element (LayoutNodeAdapter::RebuildContext) missed that, so one parked
    // under an older epoch is laid out again when it is put back.
    uint64_t layoutEpoch_ = 0;

    // CSS cascade
    htmlayout::css::Cascade cascade_;

    // @media evaluation context + retained parsed sheets so a viewport change
    // can re-evaluate every sheet (cascade rebuild) without re-reading sources.
    htmlayout::css::MediaContext mediaContext_;
    bool hasMediaContext_ = false;
    struct RetainedSheet {
        htmlayout::css::Stylesheet sheet;
        void* scope = nullptr;
        htmlayout::css::Origin origin = htmlayout::css::Origin::Author;
        bool linked = false;   // one of parse()'s authorSheets
        // The <style> / <link> the sheet is (null for the UA sheet and a
        // shadow root's string sheets), the CSS text it was parsed from, a
        // CSSOM edit having replaced the element's own text, the disabled
        // flag, and a constructed sheet in adoptedStyleSheets.
        const Element* owner = nullptr;
        std::string source;
        bool edited = false;
        bool disabled = false;
        bool adopted = false;
        bool viewer = false;   // the viewer's user-origin sheet (ViewerPrefs::userCss)
        bool mediaSet = false; // a script gave it `media`, in place of the element's
        std::string media;
    };
    std::string viewerCss_;
    float animationScale_ = 1.0f;
    // Put the viewer's sheet among the retained ones (replacing the last).
    void placeViewerSheet();
    // Re-add every retained sheet that is not disabled, in order, and force a
    // full restyle (rules changed under every element).
    void rebuildCascade();
    // Put the document's element-owned sheets in tree order (`order` is the
    // connected elements in tree order) and constructed ones after them.
    void orderSheets(const std::vector<Element*>& order);
    // Whether the sheet applies: not disabled, its element's media matching.
    bool sheetApplies(const RetainedSheet& rs) const;
    // Asks for the links of `all`, the tree's elements, whose sheets were not
    // asked for. True when a link lost its sheet.
    bool loadLinks(const std::vector<Element*>& all);
    std::unordered_map<const Element*, std::string> linkHrefs_;  // each link's href asked for
    static SheetLoader s_sheetLoader;
    // A sheet was removed or changed outside a reconcile; the next one rebuilds.
    bool sheetsStale_ = false;
    std::vector<RetainedSheet> retainedSheets_;
    bool listed_ = false;   // in the live-document registry (document.cpp)
    std::thread::id owner_;
    // The text of a <style>, parsed and named for its place: the page's file
    // and line when `pageHtml` (its text, from `from` on) has it.
    htmlayout::css::Stylesheet parseStyleElement(const Element* element, const std::string& css,
                                                 const std::string* pageHtml = nullptr, size_t* from = nullptr) const;
    // Single funnel for cascade_.addStylesheet — applies the media context
    // and retains the sheet for later re-evaluation.
    void addSheetToCascade(htmlayout::css::Stylesheet sheet, void* scope = nullptr,
                           htmlayout::css::Origin origin = htmlayout::css::Origin::Author);
    // Re-evaluate every retained sheet against mediaContext_ (viewport or
    // color-scheme change) and mark the document dirty.
    void rebuildCascadeForMediaChange();
    // Set by rebuildCascadeForMediaChange; consumed by resolveStyles(), which
    // treats it like a newly-added sheet (full selector-level re-resolve).
    bool mediaRebuilt_ = false;
    // Bumped by setMediaViewport/setMediaColorScheme on an actual change.
    uint64_t mediaGeneration_ = 0;
    float viewportScrollX_ = 0.0f;
    float viewportScrollY_ = 0.0f;
    float layoutViewportW_ = 0.0f, layoutViewportH_ = 0.0f;

    // One-shot restyle+relayout after layout when @container rules exist
    // (container sizes are only known post-layout). See performLayout().
    void settleContainerQueries(const std::function<void()>& relayout);
    bool inContainerSettle_ = false;

    // CSS transitions and animations (optional, set by Engine)
    TransitionManager* transitionManager_ = nullptr;
    AnimationManager* animationManager_ = nullptr;
    WebAnimationManager* webAnimationManager_ = nullptr;
    double transitionTime_ = 0;
    std::function<double()> animationClock_;

    // Root element (<html>) resolved font-size in px, captured while resolving
    // the document element's style so rem units in getComputedStyle track the
    // root rather than a hardcoded 16px. Updated each resolveStyles() pass.
    float rootFontSize_ = 16.0f;

    // > 0 while resolveStylesRecursive is under an element that just left
    // display:none (on a page with @starting-style rules): the elements there
    // have no before-change style, so they transition from their starting one.
    int enteringRendering_ = 0;

    // Elements that need scroll-to-bottom after next layout
    std::unordered_set<Element*> scrollToBottomElements_;

    // Selection + live ranges (registered via Range::setDocument()).
    std::unique_ptr<Selection> selection_;
    // Compared across a mutation: one that moves them is a selectionchange.
    struct SelectionBoundaries {
        Node* startNode = nullptr; int startOffset = 0;
        Node* endNode = nullptr;   int endOffset = 0;
        bool operator==(const SelectionBoundaries&) const = default;
    };
    SelectionBoundaries selectionBoundaries() const;
    bool selectionChangeQueued_ = false;
    static TaskPoster s_taskPoster;
    static TrackNotice s_trackNotice;
    std::unordered_set<Range*> liveRanges_;
    // Above zero notifyMutation drops notices: a replace-all reports itself once.
    int muteMutationNotices_ = 0;
    static NodeRetainQuery s_retainQuery;
};

} // namespace bro::dom
