// What is left of Document once the four big seams moved out: the document's
// own lifetime (the live-document registry NodeHandle checks against), the
// Selection and live-Range bookkeeping the mutators notify, the single funnel
// every stylesheet reaches the cascade through, the layout pass, and the small
// tree queries — getElementById, querySelector, title, the id map.
//
// The rest is in document_parse.cpp (markup in, nodes out), document_style.cpp
// (the restyle pass), document_gencontent.cpp (::before / ::after) and
// document_nodes.cpp (node ownership, cloning, adoption, deferred free).

#include "dom/anchor_follow.h"
#include "dom/control_state.h"
#include "dom/css_problems.h"
#include "dom/details_group.h"
#include "dom/document.h"
#include "dom/range.h"
#include "dom/scroll_controls.h"
#include "dom/selection.h"
#include "dom/event.h"
#include "dom/event_dispatch.h"
#include "dom/node_handle.h"
#include "dom/node_iterator.h"
#include "dom/css_transitions.h"
#include "dom/svg_animation.h"
#include "dom/element_ref_adapter.h"
#include "dom/layout_node_adapter.h"
#include "css/parser.h"
#include "css/cascade.h"
#include <algorithm>
#include <chrono>
#include <functional>
#include <mutex>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

namespace bro::dom {

// Live-document registry backing NodeHandle. The documents a page sees are
// made and destroyed on the main thread, but a worker's DOMParser makes its
// own on the worker's thread, so the set takes a lock. A document parsed on
// the image decoder thread for an <img>'s SVG (Document(Unlisted)) is never
// in it. Both are never destroyed: a document held by a namespace-scope
// static (DOMParser's) is destroyed at exit(), after any function-local
// static first used later than that static was built.
static std::mutex& liveDocumentsMutex() {
    static auto* m = new std::mutex;
    return *m;
}
static std::unordered_set<const Document*>& liveDocuments() {
    static auto* s = new std::unordered_set<const Document*>;
    return *s;
}

// The registered documents this thread made, copied out of the lock: no
// other thread destroys them while the caller walks the copy, nor touches
// what the walk changes, and what the walk calls may look a document up.
static std::vector<const Document*> listedDocuments() {
    std::vector<const Document*> out;
    const auto self = std::this_thread::get_id();
    std::lock_guard<std::mutex> lock(liveDocumentsMutex());
    for (const Document* d : liveDocuments())
        if (d->ownerThread() == self) out.push_back(d);
    return out;
}

bool Document::isLiveDocument(const Document* doc) {
    if (!doc) return false;
    std::lock_guard<std::mutex> lock(liveDocumentsMutex());
    return liveDocuments().count(doc) != 0;
}

void Document::noteInputModality(bool keyboard) {
    s_keyboardModality = keyboard;
    if (!keyboard) return;
    // A key pressed while something focused by a click has focus shows its
    // indicator from now on.
    for (const Document* d : listedDocuments()) {
        auto* doc = const_cast<Document*>(d);
        if (doc->focusedElement_ && !doc->focusVisible_) {
            doc->focusVisible_ = true;
            doc->focusedElement_->markDirty();
        }
    }
}

void Document::markAllPaintDirty() {
    for (const Document* d : listedDocuments()) const_cast<Document*>(d)->markPaintDirty();
}

Document::Document() : owner_(std::this_thread::get_id()) {
    std::lock_guard<std::mutex> lock(liveDocumentsMutex());
    liveDocuments().insert(this);
    listed_ = true;
    cascade_.setProblemSink(tellSheetProblem);
}

Document::Document(Unlisted) {}

// Selection owns a Range whose destructor calls back into unregisterRange().
// Members destroy in reverse declaration order, so if we defaulted this the
// liveRanges_ set would already be gone by the time ~Selection ran. Tear
// selection_ down first, then clear any JS-owned Ranges that outlived us.
Document::~Document() {
    if (listed_) {
        std::lock_guard<std::mutex> lock(liveDocumentsMutex());
        liveDocuments().erase(this);
    }
    // Sever anything still pointing into this document's node storage before
    // that storage goes away.
    for (auto& [n, _] : ownedNodes_) {
        if (n) {
            for (NodeObserver obs : nodeFreedObservers_) obs(this, n);
        }
    }
    // The CSS transition/animation managers outlive individual documents (they
    // are Engine members), and index by raw Element*. Same bypass as above:
    // ownedNodes_ is destroyed without freeNode(), so drop this document's
    // entries here, while the keys are still valid to compare.
    if (transitionManager_) transitionManager_->forgetDocument(this);
    if (animationManager_) animationManager_->forgetDocument(this);
    IteratorPosition::onDocumentGone(this);
    selection_.reset();
    auto ranges = std::move(liveRanges_);
    for (auto* r : ranges) {
        if (r) {
            r->onNodeDestroyed(r->startContainer());
            r->onNodeDestroyed(r->endContainer());
            r->setDocument(nullptr);
        }
    }
}

// ---------------------------------------------------------------------------
// Selection + live Range registry
// ---------------------------------------------------------------------------

Selection* Document::selection() {
    if (!selection_) selection_ = std::make_unique<Selection>(this);
    return selection_.get();
}

void Document::registerRange(Range* r) {
    if (r) liveRanges_.insert(r);
}

void Document::unregisterRange(Range* r) {
    if (!r) return;
    liveRanges_.erase(r);
    // Range destruction invalidates Selection if this is its backing range.
    if (selection_ && r == selection_->getRangeAt(0)) {
        selection_->removeAllRanges();
    }
}

void Document::notifyNodeRemoved(Node* removed) {
    if (!removed) return;
    controlRemoving(removed);
    IteratorPosition::onNodeRemoving(removed);
    auto composedNext = [](const Node* n) -> const Node* {
        if (const auto* sr = dynamic_cast<const ShadowRoot*>(n)) return sr->host();
        return n->parentNode();
    };
    if (focusedElement_ && !movingNode_) {
        bool contains = (focusedElement_ == removed);
        if (!contains) {
            for (const Node* p = composedNext(focusedElement_); p; p = composedNext(p)) {
                if (p == removed) { contains = true; break; }
            }
        }
        if (contains) {
            setActiveElement(nullptr);
        }
    }
    // A top-layer element leaving the tree leaves the top layer with it
    // ("remove an element from the top layer immediately").
    if (!topLayer_.empty() && !movingNode_) {
        std::vector<Element*> leaving;
        for (const auto& e : topLayer_) {
            for (const Node* p = e.element; p; p = composedNext(p)) {
                if (p == removed) { leaving.push_back(e.element); break; }
            }
        }
        for (Element* el : leaving) removeFromTopLayer(el);
    }
    Node* parent = removed->parentNode();
    if (!parent) return;
    noteTrack(removed, parent);
    noteImageNode(removed, parent);
    int idx = -1;
    const auto& kids = parent->childNodes();
    for (size_t i = 0; i < kids.size(); ++i)
        if (kids[i] == removed) { idx = static_cast<int>(i); break; }
    if (idx < 0) return;
    SelectionBoundaries before = selectionBoundaries();
    for (auto* r : liveRanges_)
        r->onNodeRemoved(removed, parent, idx);
    if (selectionBoundaries() != before) fireSelectionChange();
}

void Document::notifyTextDataChanged(Node* node, int offset, int count, int newLen) {
    if (!node) return;
    SelectionBoundaries before = selectionBoundaries();
    for (auto* r : liveRanges_)
        r->onTextDataChanged(node, offset, count, newLen);
    if (selectionBoundaries() != before) fireSelectionChange();
}

Document::SelectionBoundaries Document::selectionBoundaries() const {
    SelectionBoundaries b;
    if (!selection_ || selection_->rangeCount() == 0) return b;
    const Range* r = selection_->getRangeAt(0);
    b.startNode = r->startContainer();
    b.startOffset = r->startOffset();
    b.endNode = r->endContainer();
    b.endOffset = r->endOffset();
    return b;
}

void Document::notifyTextSplit(Node* node, int offset, Node* tail) {
    if (!node || !tail) return;
    for (auto* r : liveRanges_)
        r->onTextSplit(node, offset, tail);
}

void Document::notifyTextMerged(Node* from, Node* into, int offset) {
    if (liveRanges_.empty() || !from || !from->parentNode()) return;
    const auto& kids = from->parentNode()->childNodes();
    const int index = static_cast<int>(std::find(kids.begin(), kids.end(), from) - kids.begin());
    for (auto* r : liveRanges_)
        r->onTextMerged(from, index, into, offset);
}

void Document::notifyChildInserted(Node* parent, int index) {
    if (!parent) return;
    for (auto* r : liveRanges_)
        r->onChildInserted(parent, index);
    const auto& kids = parent->childNodes();
    if (index < 0 || static_cast<size_t>(index) >= kids.size()) return;
    Node* const child = kids[static_cast<size_t>(index)];
    controlInserted(child);
    noteTrack(child, parent);
    noteImageNode(child, parent);
    noteDetailsInserted(child);
}

Document::TaskPoster Document::s_taskPoster = nullptr;
Document::TrackNotice Document::s_trackNotice = nullptr;

void Document::noteTrack(Node* track, Node* parent) {
    if (!listed_ || !s_trackNotice || !track || track->nodeType() != NodeType::Element ||
        parent->nodeType() != NodeType::Element)
        return;
    const auto named = [](const Node* n, std::string_view upper, std::string_view lower) {
        const std::string& tag = static_cast<const Element*>(n)->tagName();
        return tag == upper || tag == lower;
    };
    if (!named(track, "TRACK", "track")) return;
    if (named(parent, "VIDEO", "video") || named(parent, "AUDIO", "audio")) s_trackNotice(static_cast<Element*>(parent));
}

// An element's event fired as a task (an <img>'s load / error), neither
// bubbling nor cancelable. The element counts its queued tasks while they wait.
void Document::queueElementEvent(Element* target, const char* type) {
    if (!target || !s_taskPoster) return;
    NodeHandle<Element> handle(this, target);
    std::string name = type;
    target->incrementQueuedEventTasks();
    s_taskPoster([handle, name] {
        Element* el = handle.get();
        if (!el) return;
        el->decrementQueuedEventTasks();
        Event evt(name, /*bubbles=*/false, /*cancelable=*/false);
        evt.setIsTrusted(true);
        dispatchDomEvent(el, evt);
    });
}

// selectionchange is queued as a task, not dispatched inline: the selection
// changes in the middle of whatever script or input handling moved it, and a
// listener that reads the selection wants the settled result. At most one is
// outstanding per document, so a drag that moves the focus every mousemove —
// or a script that collapses and then extends — reports once per task, the
// coalescing Chromium applies. Fired at the document, neither bubbling nor
// cancelable.
void Document::fireSelectionChange() {
    // Whatever moved the selection, its highlight has to be repainted.
    markPaintDirty();
    if (selectionChangeQueued_ || !s_taskPoster) return;
    selectionChangeQueued_ = true;
    Document* self = this;
    s_taskPoster([self] {
        if (!isLiveDocument(self)) return;
        self->selectionChangeQueued_ = false;
        Event evt("selectionchange", /*bubbles=*/false, /*cancelable=*/false);
        evt.setIsTrusted(true);
        dispatchDocumentEvent(self, evt);
    });
}

// ---------------------------------------------------------------------------
// CSS cascade plumbing
// ---------------------------------------------------------------------------

void Document::addSheetToCascade(htmlayout::css::Stylesheet sheet, void* scope,
                                 htmlayout::css::Origin origin) {
    cascade_.addStylesheet(sheet, scope,
                           hasMediaContext_ ? &mediaContext_ : nullptr, origin);
    retainedSheets_.push_back({std::move(sheet), scope, origin});
}

void Document::setMediaViewport(float w, float h) {
    if (hasMediaContext_ && mediaContext_.viewportWidth == w &&
        mediaContext_.viewportHeight == h) {
        return;
    }
    hasMediaContext_ = true;
    mediaContext_.viewportWidth = w;
    mediaContext_.viewportHeight = h;
    ++mediaGeneration_;
    rebuildCascadeForMediaChange();
}

std::vector<std::string> Document::cascadeSheetSources() const {
    std::vector<std::string> out;
    for (const RetainedSheet& rs : retainedSheets_) {
        if (rs.origin == htmlayout::css::Origin::UserAgent || rs.disabled) continue;
        out.push_back(rs.source);
    }
    return out;
}

void Document::setMediaColorScheme(const std::string& scheme) {
    if (hasMediaContext_ && mediaContext_.colorScheme == scheme) return;
    hasMediaContext_ = true;
    mediaContext_.colorScheme = scheme;
    ++mediaGeneration_;
    rebuildCascadeForMediaChange();
}

void Document::setMediaType(const std::string& type) {
    if (hasMediaContext_ && mediaContext_.mediaType == type) return;
    hasMediaContext_ = true;
    mediaContext_.mediaType = type;
    ++mediaGeneration_;
    rebuildCascadeForMediaChange();
}

void Document::setPagedContent(PagedContent* paged) {
    if (!pagedContent_ && !paged) return;   // (the same one again: what it says has changed)
    if (!pagedContent_) statefulOnScreen_ = statefulGenContent_;
    if (!paged) statefulGenContent_ = statefulOnScreen_;
    pagedContent_ = paged;
    ++mediaGeneration_;
    rebuildCascadeForMediaChange();
}

void Document::setViewerPrefs(const ViewerPrefs& p) {
    auto& m = mediaContext_;
    const bool mediaChanged = !hasMediaContext_ || m.reducedMotion != p.reducedMotion || m.contrast != p.contrast ||
                              m.forcedColors != p.forcedColors || m.reducedTransparency != p.reducedTransparency;
    const bool styleChanged = cascade_.userStyle() != p.userStyle;
    const bool sheetChanged = viewerCss_ != p.userCss;
    animationScale_ = p.animationScale;
    if (!mediaChanged && !styleChanged && !sheetChanged) return;
    if (sheetChanged) {
        viewerCss_ = p.userCss;
        placeViewerSheet();
        if (!mediaChanged) rebuildCascade();
    }
    hasMediaContext_ = true;
    m.reducedMotion = p.reducedMotion;
    m.contrast = p.contrast;
    m.forcedColors = p.forcedColors;
    m.reducedTransparency = p.reducedTransparency;
    cascade_.setUserStyle(p.userStyle);
    if (mediaChanged) {
        ++mediaGeneration_;
        rebuildCascadeForMediaChange();
    }
    // Every element's style changes with the user style: re-resolve them all,
    // as after a new sheet.
    if (styleChanged) {
        mediaRebuilt_ = true;
        markDirty();
    }
}

void Document::placeViewerSheet() {
    retainedSheets_.erase(std::remove_if(retainedSheets_.begin(), retainedSheets_.end(),
                                         [](const RetainedSheet& rs) { return rs.viewer; }),
                          retainedSheets_.end());
    if (viewerCss_.empty()) return;
    RetainedSheet rs{htmlayout::css::parse(viewerCss_), nullptr, htmlayout::css::Origin::User, false};
    rs.viewer = true;
    rs.source = viewerCss_;
    retainedSheets_.insert(retainedSheets_.begin(), std::move(rs));
}

void Document::setMediaResolution(float dppx) {
    if (hasMediaContext_ && mediaContext_.resolution == dppx) return;
    hasMediaContext_ = true;
    mediaContext_.resolution = dppx;
    ++mediaGeneration_;
    rebuildCascadeForMediaChange();
}

void Document::rebuildCascadeForMediaChange() {
    if (retainedSheets_.empty()) return;
    // The media context changed after sheets were added: re-evaluate every
    // @media block by rebuilding the cascade from the retained parsed sheets.
    // The rule set changed but no element was marked dirty (nobody touched
    // them — the @media conditions flipped), so the next resolveStyles()
    // re-resolves everything, selector-level, exactly like a new sheet.
    rebuildCascade();
}

void Document::replaceLinkedSheets(const std::vector<AuthorSheet>& sheets) {
    // Each keeps the <link> element the old sheet of its file had.
    std::vector<std::pair<std::string, const Element*>> owners;
    for (const auto& rs : retainedSheets_)
        if (rs.linked) owners.emplace_back(rs.sheet.file, rs.owner);
    std::vector<RetainedSheet> fresh;
    for (const auto& as : sheets) {
        if (as.css.empty()) continue;
        RetainedSheet rs{htmlayout::css::parse(as.css), nullptr, htmlayout::css::Origin::Author, true};
        rs.sheet.baseUrl = as.baseUrl;
        rs.sheet.file = as.file;
        rs.source = as.css;
        for (auto it = owners.begin(); it != owners.end(); ++it) {
            if (it->first.rfind(as.file, 0) != 0) continue;  // (setOwnedSheetText adds to it)
            rs.owner = it->second;
            owners.erase(it);
            break;
        }
        fresh.push_back(std::move(rs));
    }
    // The new linked sheets take the place of the old ones (where the first
    // stood: after the UA sheet, before the page's own <style>s), keeping the
    // cascade order a fresh parse would give.
    std::vector<RetainedSheet> next;
    bool placed = false;
    auto place = [&] {
        if (placed) return;
        placed = true;
        for (auto& rs : fresh) next.push_back(std::move(rs));
    };
    for (auto& rs : retainedSheets_) {
        if (rs.linked) { place(); continue; }
        if (rs.origin == htmlayout::css::Origin::Author) place();
        next.push_back(std::move(rs));
    }
    place();
    retainedSheets_ = std::move(next);
    rebuildCascade();
}

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

// Push this frame's invalidation into the layout tree. Elements that recorded a
// geometry change dirty their own layout node and every ancestor above it, so
// layoutTree() recomputes that chain and hands back the cached geometry of every
// subtree it doesn't reach. A change nobody could pin on an element — a fresh
// tree, a new stylesheet, a bare Document::markDirty() — dirties the whole tree
// instead, which is the unconditional pass bro used to run every frame.
//
// The element walk runs either way: it is what clears the per-element flags, and
// what rebuilds the layout children of any element whose child list moved.
void Document::applyLayoutInvalidation() {
    if (fullLayout_) {
        htmlayout::layout::markSubtreeDirty(layoutRoot_.get());
        fullLayout_ = false;
    }
    LayoutNodeAdapter::RebuildContext ctx;
    ctx.isLive = [this](const Node* n) { return ownsNode(n); };
    ctx.epoch = layoutEpoch_;
    perf_.treeRebuilds += layoutRoot_->markDirtyFromElements(ctx);
    perf_.layoutSubtreesKept += ctx.subtreesKept;
}

void Document::performLayout(float viewportWidth, htmlayout::layout::TextMetrics& metrics) {
    performLayout(viewportWidth, 0.0f, metrics);
}

void Document::performLayout(float viewportWidth, float viewportHeight, htmlayout::layout::TextMetrics& metrics) {
    if (!documentElement_) return;
    using clk = std::chrono::steady_clock;
    const auto ms = [](clk::time_point a, clk::time_point b) {
        return std::chrono::duration<double, std::milli>(b - a).count();
    };
    const uint64_t measures0 = metrics.measureCalls;
    perf_.passes++;

    auto t0 = clk::now();
    if (!layoutRoot_ || rebuildLayoutTree_) {
        layoutRoot_ = LayoutNodeAdapter::buildTree(documentElement_);
        rebuildLayoutTree_ = false;
        perf_.treeRebuilds++;
        fullLayout_ = true;   // a fresh tree has no cached geometry to reuse
    }
    auto t1 = clk::now();
    applyLayoutInvalidation();
    structureDirty_ = false;
    auto t2 = clk::now();
    htmlayout::layout::Viewport vp{viewportWidth, viewportHeight};
    layoutViewportW_ = viewportWidth;
    layoutViewportH_ = viewportHeight;
    {
        auto* r = layoutRoot_.get();
        const float vw = r->cachedViewportW, vh = r->cachedViewportH, rf = r->cachedRootFontSize;
        htmlayout::layout::layoutTree(r, vp, metrics);
        // layoutTree dirtied the whole tree for a document-wide input: what is
        // parked off-tree did not see it (see layoutEpoch_).
        if (!(r->cachedViewportW == vw) || !(r->cachedViewportH == vh) ||
            !(r->cachedRootFontSize == rf))
            ++layoutEpoch_;
    }
    auto t3 = clk::now();
    perf_.boxesSynced += layoutRoot_->syncChangedBoxes();
    auto t4 = clk::now();

    perf_.buildMs += ms(t0, t1);
    perf_.invalidateMs += ms(t1, t2);
    perf_.layoutMs += ms(t2, t3);
    perf_.syncMs += ms(t3, t4);
    const auto& ls = htmlayout::layout::lastLayoutStats();
    perf_.nodesLaidOut += ls.laidOut;
    perf_.nodeVisits += ls.visits;
    perf_.nodeRevisitsSkipped += ls.revisitsSkipped;
    perf_.nodesReused += ls.reused;
    perf_.flowSteps += ls.flowSteps;
    perf_.flowBounds += ls.flowBounds;
    perf_.layoutTreeMs += ls.treeMs;
    perf_.layoutAbsMs += ls.absoluteMs;
    perf_.layoutHitMs += ls.hitBoundsMs;
    perf_.measureCalls += metrics.measureCalls - measures0;
    perf_.styleLookups += ls.styleLookups;
    perf_.reuseFailDirty += ls.reuseFailDirty;
    perf_.reuseFailAvailW += ls.reuseFailAvailW;
    perf_.reuseFailAvailH += ls.reuseFailAvailH;
    perf_.reuseFailOverride += ls.reuseFailOverride;

    settleContainerQueries([&] {
        // The re-resolve inside settleContainerQueries marks whatever the
        // container query actually changed; nothing else has to relayout.
        applyLayoutInvalidation();
        htmlayout::layout::layoutTree(layoutRoot_.get(), vp, metrics);
        perf_.boxesSynced += layoutRoot_->syncChangedBoxes();
    });

    // How far a scroller scrolls, and which of its marked elements is reached,
    // are known now: its buttons and markers may match other rules for it.
    if (settleScrollControls(*this)) {
        resolveStyles();
        if (rebuildLayoutTree_) {   // one of the boxes came or went
            layoutRoot_ = LayoutNodeAdapter::buildTree(documentElement_);
            rebuildLayoutTree_ = false;
            fullLayout_ = true;
        }
        applyLayoutInvalidation();
        structureDirty_ = false;
        htmlayout::layout::layoutTree(layoutRoot_.get(), vp, metrics);
        perf_.boxesSynced += layoutRoot_->syncChangedBoxes();
    }

    // The scroll clamps read the elements' boxes, which were the last layout's
    // until the sync: a box held by an anchor may turn out to fit another way.
    if (takeAnchoredBoxes(*this)) {
        htmlayout::layout::layoutTree(layoutRoot_.get(), vp, metrics);
        perf_.boxesSynced += layoutRoot_->syncChangedBoxes();
        takeAnchoredBoxes(*this);
    }
}

// @container rules match against the container's laid-out size, but styles
// resolve before layout — so the first pass evaluates them against stale (or
// zero) sizes. After layout, re-resolve styles once and re-run layout so
// container-dependent styles see the real container boxes. Single settle pass:
// pathological container cycles don't loop.
void Document::settleContainerQueries(const std::function<void()>& relayout) {
    if (!cascade_.usesContainerQueries() || inContainerSettle_) return;
    inContainerSettle_ = true;
    // Forced re-resolve: the elements aren't dirty (they were just resolved),
    // but @container matching depends on the layout boxes that only now exist.
    ElementRefAdapter::clearCache();
    styleDonors_.clear();
    resolveStylesRecursive(documentElement_, nullptr, /*force=*/true,
                           /*selectorForce=*/true);
    styleDonors_.clear();
    resolveGeneratedContent();
    ElementRefAdapter::clearCache();
    relayout();
    inContainerSettle_ = false;
}

// ---------------------------------------------------------------------------
// Queries
// ---------------------------------------------------------------------------

// True when `node` hangs off this document's root. Shadow content is excluded
// on purpose: a shadow tree's parent chain stops at its ShadowRoot, so it is
// not part of the document tree and document.getElementById must not see into
// it — ShadowRoot::getElementById is the scoped query for that.
static bool inDocumentTree(const Node* node, const Node* root) {
    for (const Node* n = node; n; n = n->parentNode())
        if (n == root) return true;
    return false;
}

/// The first element in the document with this id, in document order.
///
/// The map is a *cache* of that question and not the answer to it, which is
/// the whole of the design here. It holds every element that has ever claimed
/// the id, because an entry outlives its element leaving the tree (the element
/// may be put back without its id attribute ever being written again, and
/// nothing on the insertion path registers ids) and because two elements can
/// hold one id at the same time — legally, as when a redraw builds its
/// replacement before clearing what it replaces. So a cached candidate is
/// believed only while it still carries the id and is still in the tree, and
/// when no candidate qualifies the tree itself is asked. That fallback is what
/// makes every path that forgets to register self-healing: the worst an
/// unregistered element costs is one walk, once, and then it is cached.
Element* Document::getElementById(const std::string& id) {
    if (id.empty()) return nullptr;

    auto it = idMap_.find(id);
    if (it != idMap_.end()) {
        Element* only = nullptr;
        int live = 0;
        for (Element* elem : it->second) {
            if (elem->id() != id || !inDocumentTree(elem, root_)) continue;
            if (++live > 1) break;
            only = elem;
        }
        // Exactly one element in the tree wears this id: the common case, and
        // the only one the cache can answer on its own. Two or more and it
        // cannot say which comes first in document order — the map has no
        // order — so that falls through to the walk as well.
        if (live == 1) return only;
    }

    std::vector<Element*> all;
    collectElements(root_, all);
    for (Element* elem : all) {
        if (elem->id() != id) continue;
        registerElementId(id, elem);
        return elem;
    }
    return nullptr;
}

// A document's descendants include its root element, which the Element
// search (descendants of the element it is called on) leaves out, so the
// root is tested first — document.querySelector('html') / (':root'). For a
// document, :scope is the root element too.
Element* Document::querySelector(const std::string& selector) {
    if (root_ && root_->nodeType() == NodeType::Element) {
        auto* rootEl = static_cast<Element*>(root_);
        if (rootEl->matchesScoped(selector, rootEl)) return rootEl;
        return rootEl->querySelector(selector);
    }
    return nullptr;
}

std::vector<Element*> Document::querySelectorAll(const std::string& selector) {
    if (root_ && root_->nodeType() == NodeType::Element) {
        auto* rootEl = static_cast<Element*>(root_);
        std::vector<Element*> out;
        if (rootEl->matchesScoped(selector, rootEl)) out.push_back(rootEl);
        auto rest = rootEl->querySelectorAll(selector);
        out.insert(out.end(), rest.begin(), rest.end());
        return out;
    }
    return {};
}

// ---------------------------------------------------------------------------
// body, head and title
// ---------------------------------------------------------------------------

namespace {

bool isElementOf(const Node* n, Element::Namespace ns, std::string_view tag) {
    if (n->nodeType() != NodeType::Element) return false;
    const auto* el = static_cast<const Element*>(n);
    return el->ns() == ns && el->tagName() == tag;
}

bool isHtmlElement(const Node* n, std::string_view tag) { return isElementOf(n, Element::Namespace::HTML, tag); }

Element* firstElement(Node* n, bool (*wanted)(const Node*)) {
    if (wanted(n)) return static_cast<Element*>(n);
    for (Node* child : n->childNodes())
        if (Element* found = firstElement(child, wanted)) return found;
    return nullptr;
}

// Its name is case-sensitive: the engine's key is not.
bool isSvgRoot(const Element* root) {
    return root->ns() == Element::Namespace::SVG && root->localName() == "svg";
}

}  // namespace

Element* Document::body() const {
    if (!documentElement_ || !isHtmlElement(documentElement_, "HTML")) return nullptr;
    for (Node* child : documentElement_->childNodes())
        if (isHtmlElement(child, "BODY") || isHtmlElement(child, "FRAMESET")) return static_cast<Element*>(child);
    return nullptr;
}

Element* Document::head() const {
    if (!documentElement_ || !isHtmlElement(documentElement_, "HTML")) return nullptr;
    for (Node* child : documentElement_->childNodes())
        if (isHtmlElement(child, "HEAD")) return static_cast<Element*>(child);
    return nullptr;
}

Element* Document::titleElement() const {
    if (!documentElement_) return nullptr;
    if (!isSvgRoot(documentElement_))
        return firstElement(documentElement_, [](const Node* n) { return isHtmlElement(n, "TITLE"); });
    for (Node* child : documentElement_->childNodes())
        if (isElementOf(child, Element::Namespace::SVG, "TITLE")) return static_cast<Element*>(child);
    return nullptr;
}

std::string Document::title() const {
    const Element* el = titleElement();
    std::string out;
    if (!el) return out;
    bool space = false;
    for (const Node* child : el->childNodes()) {
        const auto* text = dynamic_cast<const TextNode*>(child);
        if (!text) continue;
        for (const char c : text->data()) {
            if (c == ' ' || c == '\t' || c == '\n' || c == '\f' || c == '\r') {
                space = !out.empty();
                continue;
            }
            if (space) out += ' ';
            space = false;
            out += c;
        }
    }
    return out;
}

void Document::setTitle(const std::string& title) {
    if (!documentElement_) return;
    Element* el = titleElement();
    if (isSvgRoot(documentElement_)) {
        if (!el) {
            el = createElement("title");
            el->setNamespaceURI(Element::kSvgNamespace);
            el->setQualifiedName("title");
            const auto& kids = documentElement_->childNodes();
            documentElement_->insertBefore(el, kids.empty() ? nullptr : kids.front());
        }
    } else if (documentElement_->ns() == Element::Namespace::HTML) {
        if (!el) {
            Element* in = head();
            if (!in) return;
            el = createElement("title");
            in->appendChild(el);
        }
    } else {
        return;
    }
    el->setTextContent(title);
    if (titleListener_) {
        // A copy: the listener may replace itself.
        auto fn = titleListener_;
        fn(this->title());
    }
}

void Document::registerElementId(const std::string& id, Element* elem) {
    if (id.empty() || !elem) return;
    auto& candidates = idMap_[id];
    for (Element* known : candidates)
        if (known == elem) return;
    const bool isNew = candidates.empty();
    candidates.push_back(elem);
    if (isNew && newIdHook_) newIdHook_(id);
}

/// Drop one element's claim on an id. Only that element's: an element leaving
/// the tree says nothing about any other element holding the same id, and the
/// erase-by-string this replaced would take the whole entry with it.
void Document::unregisterElementId(const std::string& id, const Element* elem) {
    if (id.empty()) return;
    auto it = idMap_.find(id);
    if (it == idMap_.end()) return;
    auto& candidates = it->second;
    candidates.erase(std::remove(candidates.begin(), candidates.end(), elem),
                     candidates.end());
    if (candidates.empty()) idMap_.erase(it);
}

void Document::collectElements(Node* node, std::vector<Element*>& out) {
    if (!node) return;
    if (node->nodeType() == NodeType::Element) {
        out.push_back(static_cast<Element*>(node));
    }
    for (auto& child : node->childNodes()) {
        collectElements(child, out);
    }
}

// ---------------------------------------------------------------------------
// Shadow DOM CSS
// ---------------------------------------------------------------------------


void Document::setDocumentElement(Element* el) {
    if (el == documentElement_) return;
    Element* old = documentElement_;
    root_ = el;
    documentElement_ = el;
    swapTopLevel(old, el, /*atFront=*/false);
    if (old) noteDetachCandidate(old);
    layoutRoot_.reset();
    markStructureDirty();
    markDirty();
}

} // namespace bro::dom
