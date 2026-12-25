#pragma once

#include "css/zoom.h"
#include "layout/box.h"
#include "layout/long_flow.h"
#include "dom/base_select.h"
#include "dom/box_sync.h"
#include "dom/element.h"
#include "dom/element_scroll.h"
#include "dom/element_geometry.h"
#include "dom/motion_path.h"
#include "dom/text_node.h"
#include "dom/node.h"
#include "dom/scroll_controls.h"
#include "dom/shadow_root.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <string>
#include <string_view>
#include <span>
#include <vector>
#include <memory>
#include <unordered_map>

namespace bro::dom {

// Forward
class LayoutNodeAdapter;

// Adapts bro::dom nodes to htmlayout::layout::LayoutNode for layout computation.
// After layoutTree(), each adapter's box is written back to the underlying Element.
class LayoutNodeAdapter : public htmlayout::layout::LayoutNode {
public:
    // Construct for an element node. The box is written entirely by layout;
    // no need to seed it from the element (the tree is persistent across
    // layouts, and hit testing reads box after layout has populated it).
    explicit LayoutNodeAdapter(dom::Element* elem)
        : elem_(elem), textNode_(nullptr) {}

    // Construct for a text node
    explicit LayoutNodeAdapter(dom::TextNode* text, dom::Element* parentElem)
        : elem_(nullptr), textNode_(text), parentElem_(parentElem) {}

    // Construct a synthetic pseudo-element wrapper (::before / ::after).
    // hostElem is the real element the pseudo belongs to; which is
    // "before" or "after". The wrapper's only child is a pseudo-text node.
    static std::unique_ptr<LayoutNodeAdapter> makePseudo(dom::Element* hostElem,
                                                          const std::string& which) {
        auto wrap = std::unique_ptr<LayoutNodeAdapter>(
            new LayoutNodeAdapter(hostElem, which, /*isText=*/false));
        auto txt = std::unique_ptr<LayoutNodeAdapter>(
            new LayoutNodeAdapter(hostElem, which, /*isText=*/true));
        txt->parent_ = wrap.get();
        wrap->children_.push_back(std::move(txt));
        return wrap;
    }

    dom::Element* element() const { return elem_; }
    dom::TextNode* textNodePtr() const { return textNode_; }

    /// Whether this is the layout node of `n`, an element or a text.
    bool stands(const dom::Node* n) const { return n && (elem_ == n || textNode_ == n); }

    /// The child that is the layout node of `n`. Looked for from the last one
    /// found: a page that measures the children of one element goes along them.
    LayoutNodeAdapter* childStanding(const dom::Node* n) const {
        const size_t count = children_.size();
        size_t up = std::min(lastFound_, count), down = up;
        while (up < count || down > 0) {
            if (up < count) {
                if (children_[up]->stands(n)) return children_[lastFound_ = up].get();
                ++up;
            }
            if (down > 0 && children_[--down]->stands(n)) return children_[lastFound_ = down].get();
        }
        return nullptr;
    }

    std::string_view tagName() const override {
        if (pseudoHost_) return pseudoIsText_ ? std::string_view{"#text"} : std::string_view{pseudoTag_};
        if (elem_) return std::string_view{elem_->tagName()};
        return std::string_view{"#text"};
    }

    bool isTextNode() const override {
        if (pseudoHost_) return pseudoIsText_;
        return textNode_ != nullptr;
    }

    std::string_view textContent() const override {
        if (pseudoHost_ && pseudoIsText_) return std::string_view{pseudoHost_->pseudoContent(pseudoWhich_)};
        if (textNode_) return std::string_view{textNode_->data()};
        return {};
    }

    // HTML attribute lookup for layout-affecting presentational attributes
    // (colspan/rowspan/span on table parts). getAttribute returns a reference
    // into the element's attribute map (or a static empty string), so the
    // view outlives the call as the interface requires.
    std::string_view attribute(std::string_view name) const override {
        if (!elem_) return {};
        return elem_->getAttribute(std::string(name));
    }

    LayoutNode* parent() const override { return parent_; }

    std::span<LayoutNode* const> children() const override {
        if (childrenStale_ || callEpoch_ != dom::Element::footnoteCallEpoch()) {
            callEpoch_ = dom::Element::footnoteCallEpoch();
            childrenView_.clear();
            childrenView_.reserve(children_.size());
            size_t calls = 0;
            for (auto& child : children_) {
                // A footnote's call stands where the footnote is in the text.
                if (child->elem_ && child->elem_->hasFootnoteCall()) {
                    if (calls == calls_.size() || calls_[calls]->pseudoHost_ != child->elem_)
                        calls_.insert(calls_.begin() + static_cast<std::ptrdiff_t>(calls),
                                      makePseudo(child->elem_, "footnote-call"));
                    calls_[calls]->parent_ = const_cast<LayoutNodeAdapter*>(this);
                    childrenView_.push_back(calls_[calls++].get());
                }
                childrenView_.push_back(child.get());
            }
            calls_.resize(calls);
            childrenStale_ = false;
        }
        return std::span<LayoutNode* const>{childrenView_.data(), childrenView_.size()};
    }

    const htmlayout::css::ComputedStyle& computedStyle() const override {
        if (pseudoHost_) return pseudoHost_->pseudoStyle(pseudoWhich_);
        if (elem_) return elem_->computedStyle();
        // Text nodes inherit parent's style
        if (parentElem_) return parentElem_->computedStyle();
        static const htmlayout::css::ComputedStyle empty;
        return empty;
    }

    const htmlayout::css::ComputedStyle* partStyle(int part) const override {
        return elem_ && !pseudoHost_ ? elem_->partStyle(part) : nullptr;
    }

    LayoutNode* pseudoBefore() const override { return ensurePseudo("before"); }
    LayoutNode* pseudoAfter()  const override { return ensurePseudo("after");  }

    // Clamped to the current scrollable range, exactly as the draw traversal
    // clamps when it paints. This is what htmlayout's hit testing, hit-bounds
    // pruning, and caret/selection geometry read, so an offset that is briefly
    // out of range (JS set it before layout caught up, or the content shrank
    // earlier this frame) can't put the pointer somewhere the pixels aren't.
    float scrollLeftPx() const override {
        return elem_ ? dom::clampedScrollLeftOf(elem_) : 0.0f;
    }
    float scrollTopPx() const override {
        return elem_ ? dom::clampedScrollTopOf(elem_) : 0.0f;
    }
    // The clamp paint and geometry apply (dom::stickyOffset).
    void stickyOffsetPx(float& dx, float& dy) const override {
        const dom::AbsolutePoint d = dom::stickyOffset(elem_);
        dx = d.x;
        dy = d.y;
    }
    // Anchor positioning (anchor_follow.cpp).
    LayoutNode* implicitAnchor() const override;
    const htmlayout::css::PositionTryRule* positionTryRule(std::string_view name) const override;
    bool paintsInTopLayer() const override;
    void viewportScrollPx(float& x, float& y) const override;
    std::string offsetTransform(float borderBoxW, float borderBoxH) const override {
        return elem_ ? dom::offsetPathTransform(*this, elem_->document(), borderBoxW, borderBoxH) : std::string();
    }

    // In layout's own px: what holds pixels or a document is scaled by the
    // element's whole zoom (a form control's size comes of its font's, which is).
    bool intrinsicSize(float& w, float& h, float maxWidth) const override {
        if (!naturalSize(w, h, maxWidth)) return false;
        if (hasIntrinsicRatio() || elem_->isFrameHost()) {
            const float zoom = static_cast<float>(htmlayout::css::totalZoom(&elem_->computedStyle()));
            w *= zoom;
            h *= zoom;
        }
        return true;
    }

    bool naturalSize(float& w, float& h, float maxWidth) const {
        if (!elem_) return false;
        if (auto* ctrl = elem_->replacedControl(); ctrl && !isBaseSelect(elem_)) {
            ctrl->intrinsicSize(w, h, maxWidth);
            return true;
        }
        auto parseFiniteNonNeg = [](const std::string& s, float fallback) -> float {
            if (s.empty()) return fallback;
            char* end = nullptr;
            float v = std::strtof(s.c_str(), &end);
            return (end != s.c_str() && std::isfinite(v) && v >= 0.0f) ? v : fallback;
        };
        // <canvas> is a replaced element with default 300x150 intrinsic size
        if (elem_->tagName() == "canvas" || elem_->tagName() == "CANVAS") {
            w = parseFiniteNonNeg(elem_->getAttribute("width"), 300.0f);
            h = parseFiniteNonNeg(elem_->getAttribute("height"), 150.0f);
            return true;
        }
        // <iframe> is a replaced element hosting a sub-document. Its box is set
        // by CSS width/height (or the width/height attrs), falling back to the
        // HTML default 300x150. Its own children are not laid out by the host
        // tree (see buildChildren) — the sub-document renders into this box.
        // An <appview> is the same box around an app. A stopped one showing
        // its shadow tree (bro's error card) is an ordinary box around that.
        if (elem_->isFrameHost() && (elem_->iframeDoc() || !elem_->hasShadow())) {
            // The natural size of the picture an <embed> or <object> shows
            // (engine/iframe.cpp), one axis given scaling the other.
            const float natW = static_cast<float>(elem_->imageNaturalWidth());
            const float natH = static_cast<float>(elem_->imageNaturalHeight());
            if (natW > 0 && natH > 0) {
                const float attrW = parseFiniteNonNeg(elem_->getAttribute("width"), -1.0f);
                const float attrH = parseFiniteNonNeg(elem_->getAttribute("height"), -1.0f);
                w = attrW >= 0 ? attrW : attrH >= 0 ? attrH * natW / natH : natW;
                h = attrH >= 0 ? attrH : attrW >= 0 ? attrW * natH / natW : natH;
                return true;
            }
            w = parseFiniteNonNeg(elem_->getAttribute("width"), 300.0f);
            h = parseFiniteNonNeg(elem_->getAttribute("height"), 150.0f);
            return true;
        }
        // <img> is a replaced element. Resolve intrinsic dimensions from:
        //   1. width/height HTML attributes (presentational hints)
        //   2. SVG data URL: parse <svg width=... height=...> from the src
        //   3. aspect-ratio derivation when only one axis is specified
        if (elem_->tagName() == "img" || elem_->tagName() == "IMG") {
            float attrW = parseFiniteNonNeg(elem_->getAttribute("width"), -1.0f);
            float attrH = parseFiniteNonNeg(elem_->getAttribute("height"), -1.0f);
            // (Of the <picture>'s <source> it shows, if that has them.)
            const ImageChoice& choice = static_cast<const Element*>(elem_)->imageChoice();
            if (choice.sized) { attrW = choice.width; attrH = choice.height; }
            float intrW = -1.0f, intrH = -1.0f;
            std::string src = !elem_->imageProbedSrc().empty() ? elem_->imageProbedSrc() : elem_->getAttribute("src");
            // A srcset's density or a lazy image's wait is in its natural size.
            if (choice.density != 1.0 || choice.deferred) src.clear();
            // Extract intrinsic w/h from an SVG data URL by string-parsing the
            // outer <svg ...> width/height attributes. We don't render the SVG
            // here; we just need its declared intrinsic size for layout.
            if (src.rfind("data:image/svg+xml", 0) == 0) {
                auto pos = src.find(',');
                if (pos != std::string::npos) {
                    std::string body = src.substr(pos + 1);
                    auto svgPos = body.find("<svg");
                    if (svgPos != std::string::npos) {
                        auto end = body.find('>', svgPos);
                        if (end != std::string::npos) {
                            std::string tag = body.substr(svgPos, end - svgPos);
                            auto extractAttr = [&](const char* name) -> float {
                                std::string needle = std::string(" ") + name + "=";
                                auto p = tag.find(needle);
                                if (p == std::string::npos) return -1.0f;
                                p += needle.size();
                                if (p >= tag.size()) return -1.0f;
                                char quote = tag[p];
                                if (quote != '"' && quote != '\'') return -1.0f;
                                p++;
                                auto endQ = tag.find(quote, p);
                                if (endQ == std::string::npos) return -1.0f;
                                std::string v = tag.substr(p, endQ - p);
                                return parseFiniteNonNeg(v, -1.0f);
                            };
                            intrW = extractAttr("width");
                            intrH = extractAttr("height");
                        }
                    }
                }
            }
            // A raster image's intrinsic size is its decoded pixel size, which
            // is only knowable by reading the file — so it is probed once when
            // `src` is set (engine::ensureReplacedElements) and cached on the
            // element. Without this an <img src="photo.png"> carrying neither
            // width/height attributes nor an SVG payload reported NO intrinsic
            // size at all, which made it a non-replaced inline box: zero-sized,
            // with CSS width/height correctly ignored, so the image never
            // appeared. SVG data URLs are parsed above and win, since their
            // declared size is authoritative and needs no file read.
            if (intrW <= 0 && intrH <= 0) {
                int natW = elem_->imageNaturalWidth();
                int natH = elem_->imageNaturalHeight();
                // The natural size is the upright one (image-orientation:
                // from-image); `none` lays the photo out as stored, so a
                // quarter-turned one keeps its stored axes.
                if (elem_->imageOrientation() >= 5) {
                    const auto& cs = elem_->computedStyle();
                    auto oIt = cs.find("image-orientation");
                    if (oIt != cs.end() && oIt->second == "none") std::swap(natW, natH);
                }
                if (natW > 0 && natH > 0) {
                    intrW = static_cast<float>(natW);
                    intrH = static_cast<float>(natH);
                }
            }

            // Resolve final intrinsic size:
            //   - Explicit attrs on both axes win.
            //   - Single attr derives the other axis from intrinsic aspect ratio.
            //   - Otherwise use the intrinsic dimensions if known.
            float aspect = (intrW > 0 && intrH > 0) ? (intrW / intrH) : 0.0f;
            if (attrW >= 0 && attrH >= 0) { w = attrW; h = attrH; return true; }
            if (attrW >= 0) {
                w = attrW;
                h = (aspect > 0) ? (attrW / aspect) : (intrH > 0 ? intrH : 0.0f);
                return true;
            }
            if (attrH >= 0) {
                h = attrH;
                w = (aspect > 0) ? (attrH * aspect) : (intrW > 0 ? intrW : 0.0f);
                return true;
            }
            if (intrW > 0 || intrH > 0) {
                w = intrW > 0 ? intrW : 0.0f;
                h = intrH > 0 ? intrH : 0.0f;
                return true;
            }
            // A lazy one has a place, by which it is told to be near the
            // viewport, before it has a size.
            if (choice.deferred) { w = h = 0.0f; return true; }
            return false;
        }
        return false;
    }

    // Replaced *media* carry a fixed intrinsic aspect ratio: when one axis is
    // constrained (e.g. max-width:100% on a canvas), the other scales to match.
    // Form controls (input/textarea/select) report an intrinsic size but no
    // locked ratio, so they're excluded here.
    bool hasIntrinsicRatio() const override {
        if (!elem_) return false;
        std::string_view tag = elem_->tagName();
        return tag == "img" || tag == "IMG" || tag == "canvas" || tag == "CANVAS" ||
               tag == "video" || tag == "VIDEO" || tag == "svg" || tag == "SVG" ||
               (elem_->imageNaturalWidth() > 0 && elem_->imageNaturalHeight() > 0 && isImageButton(elem_)) ||
               ((tag == "embed" || tag == "EMBED" || tag == "object" || tag == "OBJECT") &&
                elem_->imageNaturalWidth() > 0 && elem_->isFrameHost());
    }

    // Carry the DOM's per-element invalidation into the layout tree. Two kinds:
    //
    //  - geometry: the element's box may have moved. markDirty() flags the node
    //    and the ancestor chain above it — the only nodes htmlayout recomputes.
    //  - structure: the element's child list changed, so its layout children no
    //    longer mirror the DOM. Rebuild that one node's children and dirty it.
    //    Every subtree the change didn't touch keeps its cached geometry, which
    //    is the whole difference between an appendChild costing O(changed) and
    //    costing O(document) — a document with a few thousand elements pays
    //    ~150ms for the latter, every time, which is what an app doing a small
    //    DOM update per input event feels as lag.
    //
    // Walking the tree (rather than holding Element→node back-pointers) keeps
    // the two structures decoupled: a node freed from the DOM can never leave a
    // dangling mark behind.
    //
    // Returns how many subtrees it rebuilt, for the perf counters.
    //
    // A rebuild keeps the layout subtrees of the children that are still
    // there (and parks the ones that left on their elements, see
    // Element::takeRetainedLayout), so appending a row to a list, or putting
    // back rows taken out a frame ago, lays out only what is new.
    struct RebuildContext {
        // Is this pointer a node the document still owns? A child that left
        // may since have been freed; nothing here dereferences it unless this
        // says it is alive.
        std::function<bool(const dom::Node*)> isLive;
        // Bumped by the document whenever layout's document-wide inputs moved
        // (a full relayout, the viewport, the root font size). A subtree
        // parked under another epoch is reused but laid out again.
        uint64_t epoch = 0;
        uint64_t subtreesKept = 0;    // out: layout subtrees reused by rebuilds
    };

    uint64_t markDirtyFromElements(RebuildContext& ctx) {
        uint64_t rebuilds = 0;
        // Nothing under this element is marked for layout (Element::
        // notePathDirty): its subtree has no flags to consume. An anonymous
        // node has no element to ask, and a subtree just rebuilt is walked.
        std::vector<const dom::Node*> marked;
        bool fewMarked = elem_ && elem_->takeMarkedChildren(/*style=*/false, marked);
        bool descend = !elem_ || elem_->takeLayoutDescendantDirty();
        if (elem_ && elem_->takeStructureDirty()) {
            descend = true;
            fewMarked = false;
            auto old = std::move(children_);
            children_.clear();
            childrenStale_ = true;
            buildChildren(this, elem_, &old, &ctx);   // clears the flag on everything it builds
            childrenStale_ = true;
            parkLeftovers(old, ctx);
            for (LayoutNodeAdapter* n = this; n; n = n->parent_) n->unsyncedBelow_ = true;
            htmlayout::layout::markDirty(this);
            rebuilds++;
        }
        if (elem_ && elem_->takeLayoutDirty())
            htmlayout::layout::markDirty(this);
        // A transform moved where it is hit: its cached hit bounds, and every
        // ancestor's that unions them, are recomputed by the coming pass.
        if (elem_ && elem_->takeHitBoundsDirty())
            htmlayout::layout::markHitBoundsDirty(this);
        // A widget-replaced element keeps its DOM children out of the layout
        // tree (see buildChildren), so no layout node exists to consume those
        // children's dirty flags. Rewriting an <option>'s label — or restyling
        // one, e.g. inheriting a `text-transform` change — would leave this
        // node clean, and layout would hand back the cached box: the old label,
        // measured at the old intrinsic width. The node that actually paints
        // them takes their dirt.
        if (elem_ && widgetHidesChildren(elem_) && takeSubtreeDirty(elem_))
            htmlayout::layout::markDirty(this);
        if (!descend) return rebuilds;
        std::vector<LayoutNodeAdapter*> few;
        if (fewMarked && childrenFor(marked, few)) {
            for (LayoutNodeAdapter* child : few) rebuilds += child->markDirtyFromElements(ctx);
            return rebuilds;
        }
        for (auto& child : children_) rebuilds += child->markDirtyFromElements(ctx);
        return rebuilds;
    }

    static bool widgetHidesChildren(dom::Element* elem) {
        std::string_view tag = elem->tagName();
        return ((tag == "select" || tag == "SELECT") && !isBaseSelect(elem)) ||
               tag == "textarea" || tag == "TEXTAREA";
    }

    // Clears every descendant flag (no short-circuit) — a flag left set would
    // fire on some unrelated later pass.
    static bool takeSubtreeDirty(dom::Element* elem) {
        bool dirty = false;
        for (auto* child : elem->children()) {
            if (child->takeStructureDirty()) dirty = true;
            if (child->takeLayoutDirty())    dirty = true;
            if (takeSubtreeDirty(child))     dirty = true;
        }
        return dirty;
    }

    // Write the last layoutTree()'s results back to the DOM, going only where
    // it derived boxes again, or cleared or cut them, or where there are nodes
    // never written. A box it left alone may have been moved by its parent, and
    // is written if so. Returns how many boxes were looked at.
    uint64_t syncChangedBoxes() {
        const uint32_t pass = htmlayout::layout::currentLayoutPass();
        if (pseudoHost_ || !synced_ || clearedPass == pass) return syncBoxToElement();
        if (textNode_) {
            textNode_->setLayoutBox(box);
            return 1;
        }
        bool changed = unsyncedBelow_ || changedPass == pass || lastLayoutPass == pass;
        const BoxDelta delta = changed ? BoxDelta::Changed : boxDelta(elem_->layoutBox(), box);
        if (delta != BoxDelta::Same) elem_->setLayoutBox(box);
        if (delta != BoxDelta::Changed) return 1;

        uint64_t looked = 1;
        const std::vector<uint32_t>* visited =
            unsyncedBelow_ || !calls_.empty() ? nullptr : htmlayout::layout::longFlowVisited(this);
        unsyncedBelow_ = false;
        if (visited) {
            for (uint32_t i : *visited) looked += children_[i]->syncChangedBoxes();
        } else {
            for (auto& child : children_) looked += child->syncChangedBoxes();
        }
        for (auto& call : calls_) looked += call->syncBoxToElement();
        if (pseudoBeforeAdapter_) looked += pseudoBeforeAdapter_->syncBoxToElement();
        if (pseudoAfterAdapter_)  looked += pseudoAfterAdapter_->syncBoxToElement();
        return looked;
    }

    // Write layout results back to the DOM element/text node
    void syncBoxToElementQuiet() {
        if (pseudoHost_ && !pseudoIsText_) {
            auto& hostBox = pseudoHost_->pseudoBoxMut(pseudoWhich_);
            hostBox = box;
            for (auto& child : children_) child->syncBoxToElementQuiet();
            if (pseudoBeforeAdapter_) pseudoBeforeAdapter_->syncBoxToElementQuiet();
            if (pseudoAfterAdapter_)  pseudoAfterAdapter_->syncBoxToElementQuiet();
            return;
        } else if (pseudoHost_ && pseudoIsText_) {
            auto& hostBox = pseudoHost_->pseudoBoxMut(pseudoWhich_);
            hostBox.textRuns = box.textRuns;
        } else if (elem_) {
            elem_->setLayoutBoxQuiet(box);
        } else if (textNode_) {
            textNode_->setLayoutBox(box);
        }
        for (auto& child : children_) child->syncBoxToElementQuiet();
        for (auto& call : calls_) call->syncBoxToElementQuiet();
        if (pseudoBeforeAdapter_) pseudoBeforeAdapter_->syncBoxToElementQuiet();
        if (pseudoAfterAdapter_)  pseudoAfterAdapter_->syncBoxToElementQuiet();
    }

    // This node's and everything's below it. Returns how many.
    uint64_t syncBoxToElement() {
        uint64_t written = 1;
        synced_ = true;
        unsyncedBelow_ = false;
        if (pseudoHost_ && !pseudoIsText_) {
            // Pseudo-element wrapper: stash its computed box on the host
            // so the draw traversal can paint background/borders/text.
            // The wrapper's contentRect is the pseudo's content origin;
            // its lone text child carries the placed text runs which are
            // copied in below after recursing.
            // The box as painted before, compared once the text child has
            // copied its runs in: a change stamps the host for the paint cache.
            auto& hostBox = pseudoHost_->pseudoBoxMut(pseudoWhich_);
            htmlayout::layout::LayoutBox before = std::move(hostBox);
            hostBox = box;
            for (auto& child : children_) written += child->syncBoxToElement();
            if (dom::paintGeometryDiffers(before, pseudoHost_->pseudoBox(pseudoWhich_)))
                pseudoHost_->notePaintChanged();
            if (pseudoBeforeAdapter_) written += pseudoBeforeAdapter_->syncBoxToElement();
            if (pseudoAfterAdapter_)  written += pseudoAfterAdapter_->syncBoxToElement();
            return written;
        } else if (pseudoHost_ && pseudoIsText_) {
            // Pseudo-text: lift placed text runs onto the host's pseudoBox
            // so the draw traversal can render them without walking into
            // the synthetic layout subtree.
            auto& hostBox = pseudoHost_->pseudoBoxMut(pseudoWhich_);
            hostBox.textRuns = box.textRuns;
        } else if (elem_) {
            elem_->setLayoutBox(box);
        } else if (textNode_) {
            textNode_->setLayoutBox(box);
        }
        for (auto& child : children_) written += child->syncBoxToElement();
        for (auto& call : calls_) written += call->syncBoxToElement();
        if (pseudoBeforeAdapter_) written += pseudoBeforeAdapter_->syncBoxToElement();
        if (pseudoAfterAdapter_)  written += pseudoAfterAdapter_->syncBoxToElement();
        return written;
    }

    // Map a layout-tree node back to its backing DOM element. All nodes in
    // the tree are LayoutNodeAdapter instances (bro is the sole LayoutNode
    // instantiator), so a static_cast is safe.
    //
    // For text-node adapters, returns the parent element — text nodes aren't
    // event targets in the DOM model, so a hit on a text run resolves to the
    // containing element (matches browser elementFromPoint semantics).
    static dom::Element* elementFor(htmlayout::layout::LayoutNode* node) {
        if (!node) return nullptr;
        auto* a = static_cast<LayoutNodeAdapter*>(node);
        if (a->pseudoHost_) return a->pseudoHost_;
        if (a->elem_) return a->elem_;
        return a->parentElem_;
    }

    // Build a layout tree from a DOM element tree.
    // This handles shadow DOM composed children and slot distribution.
    static std::unique_ptr<LayoutNodeAdapter> buildTree(dom::Element* root) {
        auto node = std::make_unique<LayoutNodeAdapter>(root);
        node->stampFresh();
        buildChildren(node.get(), root);
        return node;
    }

private:
    // Private constructor for synthetic pseudo-element adapters.
    LayoutNodeAdapter(dom::Element* host, const std::string& which, bool isText)
        : pseudoHost_(host), pseudoWhich_(which), pseudoTag_("::" + which), pseudoIsText_(isText) {}

    // Lazily build / tear down the synthetic pseudo wrapper on each layout
    // pass. Pseudo content can appear or disappear when classes change (e.g.
    // .selected moving between menu items toggles ::before/::after rules);
    // checking elem_->pseudoContent at access time keeps the layout tree in
    // sync without requiring a structural rebuild.
    LayoutNode* ensurePseudo(const std::string& which) const {
        if (!elem_) return nullptr;
        bool want = elem_->hasPseudo(which);
        auto& slot = (which == "before") ? pseudoBeforeAdapter_ : pseudoAfterAdapter_;
        if (want && !slot) {
            slot = makePseudo(elem_, which);
            slot->parent_ = const_cast<LayoutNodeAdapter*>(this);
        } else if (!want && slot) {
            slot.reset();
        }
        return slot.get();
    }

    // Get the containing shadow root for an element (walk up parents)
    static dom::ShadowRoot* containingShadow(dom::Element* elem) {
        return elem ? elem->containingShadowRoot() : nullptr;
    }

    using AdapterList = std::vector<std::unique_ptr<LayoutNodeAdapter>>;

    // The layout nodes of some of the element's own children. False when one
    // has none here, or the two lists do not run alike.
    bool childrenFor(const std::vector<const dom::Node*>& nodes, std::vector<LayoutNodeAdapter*>& out) const {
        const auto& kids = elem_->childNodes();
        for (const dom::Node* n : nodes) {
            const auto it = std::find(kids.begin(), kids.end(), n);
            if (it == kids.end()) return false;
            // Its place here is its place there less the empty texts before it.
            size_t i = std::min(static_cast<size_t>(it - kids.begin()) + 1, children_.size());
            while (i > 0 && children_[i - 1]->elem_ != n) --i;
            if (i == 0) return false;
            out.push_back(children_[i - 1].get());
        }
        return true;
    }

    // A fresh layout node for this element: give it a generation of its own
    // and drop whatever the element had parked, which is now stale.
    void stampFresh() {
        if (!elem_) return;
        gen_ = ++nextGen();
        elem_->setLayoutGen(gen_);
        elem_->setRetainedLayout(nullptr);
    }
    static std::atomic<uint64_t>& nextGen() { static std::atomic<uint64_t> g{0}; return g; }

    // The parent's previous layout children, during a rebuild, and where in
    // them the next match is expected (children usually keep their order).
    struct OldChildren {
        AdapterList* list = nullptr;
        size_t cursor = 0;
        std::unordered_map<const dom::Element*, size_t> index;   // built on the first out-of-order miss

        std::unique_ptr<LayoutNodeAdapter> take(dom::Element* e) {
            if (!list) return nullptr;
            auto& v = *list;
            auto matches = [&](size_t i) {
                // Pointer compare first: an entry whose element is gone is never
                // dereferenced, and one whose address was reused fails the gen.
                return v[i] && v[i]->elem_ == e && v[i]->gen_ == e->layoutGen();
            };
            if (cursor < v.size() && matches(cursor)) {
                auto r = std::move(v[cursor]);
                ++cursor;
                return r;
            }
            if (index.empty() && !v.empty()) {
                for (size_t i = 0; i < v.size(); i++)
                    if (v[i] && v[i]->elem_) index.emplace(v[i]->elem_, i);
            }
            auto it = index.find(e);
            if (it == index.end() || !matches(it->second)) return nullptr;
            cursor = it->second + 1;
            return std::move(v[it->second]);
        }
    };

    // The layout node for one element child: the one it had under this parent,
    // else the subtree it parked when it was taken out, else a new one.
    static std::unique_ptr<LayoutNodeAdapter> childFor(LayoutNodeAdapter* parent,
                                                       dom::Element* childElem,
                                                       OldChildren* old,
                                                       RebuildContext* ctx) {
        if (ctx) {
            if (auto kept = old ? old->take(childElem) : nullptr) {
                kept->parent_ = parent;
                ctx->subtreesKept++;
                return kept;
            }
            if (auto parked = childElem->takeRetainedLayout()) {
                auto* a = static_cast<LayoutNodeAdapter*>(parked.get());
                if (a->gen_ == childElem->layoutGen()) {
                    parked.release();
                    std::unique_ptr<LayoutNodeAdapter> kept(a);
                    // Its geometry was computed under another parent, or before
                    // the viewport or root font size moved: keep the nodes, not
                    // the boxes.
                    if (kept->parkedParentGen_ != parent->gen_ || kept->parkedEpoch_ != ctx->epoch)
                        htmlayout::layout::markSubtreeDirty(kept.get());
                    kept->parent_ = parent;
                    ctx->subtreesKept++;
                    return kept;
                }
            }
        }
        auto child = std::make_unique<LayoutNodeAdapter>(childElem);
        child->stampFresh();
        child->parent_ = parent;
        buildChildren(child.get(), childElem, nullptr, ctx);
        return child;
    }

    // The previous children no element claimed: park each one still alive and
    // current on its element, for when it is put back; drop the rest.
    void parkLeftovers(AdapterList& old, RebuildContext& ctx) {
        for (auto& a : old) {
            if (!a || !a->elem_) continue;
            dom::Element* e = a->elem_;
            if (!ctx.isLive || !ctx.isLive(e)) continue;     // freed or adopted: never touched
            if (a->gen_ != e->layoutGen()) continue;         // rebuilt somewhere already
            a->parkedParentGen_ = gen_;
            a->parkedEpoch_ = ctx.epoch;
            a->parent_ = nullptr;
            e->setRetainedLayout(std::move(a));
        }
    }

    // What was laid out in `elem` no longer is (an <object>'s fallback, once
    // its page has loaded): no box, and no layout node to come back to.
    static void dropBoxesBelow(dom::Element* elem) {
        for (dom::Node* kid : elem->childNodes()) {
            if (kid->nodeType() != dom::NodeType::Element) continue;
            auto* e = static_cast<dom::Element*>(kid);
            e->setLayoutBox({});
            e->setLayoutGen(++nextGen());
            dropBoxesBelow(e);
        }
    }

    static void buildChildren(LayoutNodeAdapter* parent, dom::Element* elem,
                              AdapterList* oldList = nullptr, RebuildContext* ctx = nullptr) {
        // Building an element's layout children straight from the DOM is exactly
        // what a pending structural mark is asking for, so consume it here. This
        // is what keeps an innerHTML of N nodes from rebuilding N nested
        // subtrees: the parser marks every element it gives children to, and
        // without this each of those marks would trigger its own rebuild of a
        // subtree that was just built.
        elem->takeStructureDirty();

        // SVG is a replaced element — its content is painted by the SVG
        // traversal (layout/svg_paint.h), not by CSS layout. Don't descend
        // into SVG children.
        if (elem->controlKind() == dom::ControlKind::Svg) return;

        // <select> and <textarea> are widget-replaced: their children
        // (<option>s, the initial text) belong to the control, not the
        // document flow. The control reads them directly from the DOM
        // (ElSelect::getOptions / ElTextarea::readCurrentValue), so they
        // must not become layout boxes — otherwise a grid/flex/block that
        // doesn't short-circuit replaced elements would lay the options out
        // as visible blocks. Their computed style still resolves (matching
        // the browser's `option { display: block }`), but they stay 0×0.
        // Match on tag, not the ElSelect/ElTextarea control pointer: the
        // control is attached lazily (replaced_elements.cpp) and may still be
        // null on the layout pass that first builds this subtree.
        {
            std::string_view tag = elem->tagName();
            // (A base select is laid out from elements: base_select.h.)
            if (widgetHidesChildren(elem)) return;
            // <iframe> hosts an isolated sub-document rendered into its box; its
            // markup children (fallback content) are not laid out by the host.
            // A stopped one with a shadow root lays that out instead: bro's
            // error card for an app it stopped (host_appview.cpp).
            if (elem->isFrameHost() && (elem->iframeDoc() || !elem->hasShadow())) {
                dropBoxesBelow(elem);
                return;
            }
            // <terminal> paints its own screen; markup inside it is not content.
            if (tag == "terminal" || tag == "TERMINAL") return;
            // <remoteview> shows a remote screen; markup inside it neither.
            if (tag == "remoteview" || tag == "REMOTEVIEW") return;
            // <canvas> children are fallback content, never laid out as boxes.
            if (tag == "canvas" || tag == "CANVAS") return;
        }

        // If element has shadow DOM, use composed children (top-level slot replacement)
        std::vector<dom::Node*> childNodes;
        dom::ShadowRoot* sr = nullptr;
        if (elem->hasShadow()) {
            sr = elem->shadowRoot();
            if (!sr->slotsValid()) sr->distributeSlots();
            childNodes = sr->composedChildren();
        } else {
            childNodes = elem->childNodes();
        }
        dom::insertScrollControls(childNodes);

        // Check if we're inside a shadow tree — needed for nested slot replacement
        dom::ShadowRoot* enclosingSR = containingShadow(elem);

        // Nothing is kept across a rebuild in a shadow tree: a <slot>'s assigned
        // nodes are spliced in by its parent's rebuild, and a change to them
        // marks only the host, so a node kept there could hold slot content
        // that has since moved.
        RebuildContext* reuseCtx = (sr || enclosingSR) ? nullptr : ctx;
        OldChildren old;
        if (reuseCtx) old.list = oldList;

        for (auto* childNode : childNodes) {
            if (childNode->nodeType() == dom::NodeType::Element) {
                auto* childElem = static_cast<dom::Element*>(childNode);

                // Replace <slot> elements with their assigned nodes or fallback
                if (enclosingSR && dom::ShadowRoot::isSlot(childElem)) {
                    std::vector<dom::Node*> shown = dom::ShadowRoot::flattenedNodes(childElem);
                    dom::insertScrollControls(shown);
                    for (auto* n : shown) addNodeToParent(parent, n, childElem);
                    continue;
                }

                // Include display:none subtrees in the layout tree.
                // layoutNode() zero-sizes them and skips children, and the
                // various layout containers (block, flex, grid, table)
                // re-check display dynamically before measuring children.
                // Skipping at build time would mean a `display:none` →
                // `display:block` transition (e.g. a collapsible panel
                // expanding) leaves the subtree without LayoutNodes — its
                // computed style updates correctly but layout never runs,
                // so descendants stay 0×0 and absolutely-positioned ones
                // resolve their containing block up past the now-orphan
                // ancestors to the viewport, painting full-width streaks.
                parent->children_.push_back(childFor(parent, childElem, &old, reuseCtx));
            } else if (childNode->nodeType() == dom::NodeType::Text) {
                auto* textNode = static_cast<dom::TextNode*>(childNode);
                if (textNode->data().empty()) continue;
                auto child = std::make_unique<LayoutNodeAdapter>(textNode, elem);
                child->parent_ = parent;
                parent->children_.push_back(std::move(child));
            }
        }
    }

    // Slot-distributed (or slot-fallback) children. Same rules as buildChildren:
    // the tree's *shape* is a function of the DOM alone, never of computed style.
    // A `display: none` child gets a layout node like any other — layoutNode()
    // zero-sizes it and skips its subtree — so that flipping it back to `block`
    // is a style change and nothing more. Dropping it here instead would make
    // the shape style-dependent, which means every display toggle anywhere would
    // have to throw the layout tree away to stay correct.
    static void addNodeToParent(LayoutNodeAdapter* parent, dom::Node* node,
                                 dom::Element* contextElem) {
        if (node->nodeType() == dom::NodeType::Element) {
            auto* elem = static_cast<dom::Element*>(node);
            parent->children_.push_back(childFor(parent, elem, nullptr, nullptr));
        } else if (node->nodeType() == dom::NodeType::Text) {
            auto* textNode = static_cast<dom::TextNode*>(node);
            if (textNode->data().empty()) return;
            auto child = std::make_unique<LayoutNodeAdapter>(textNode, contextElem);
            child->parent_ = parent;
            parent->children_.push_back(std::move(child));
        }
    }

    dom::Element* elem_ = nullptr;
    dom::TextNode* textNode_ = nullptr;
    dom::Element* parentElem_ = nullptr;  // for text nodes: their parent element
    LayoutNodeAdapter* parent_ = nullptr;
    std::vector<std::unique_ptr<LayoutNodeAdapter>> children_;
    // Layout retention (see markDirtyFromElements): this node's generation,
    // matched against its element's; and, while parked, the generation of the
    // parent it was laid out under and the document's layout epoch then.
    uint64_t gen_ = 0;
    uint64_t parkedParentGen_ = 0;
    uint64_t parkedEpoch_ = 0;
    mutable size_t lastFound_ = 0;   // childStanding's
    mutable std::vector<LayoutNode*> childrenView_;
    mutable bool childrenStale_ = true;   // childrenView_ is not children_
    // The ::footnote-call boxes among the children, and the count of all such
    // when childrenView_ was made.
    mutable std::vector<std::unique_ptr<LayoutNodeAdapter>> calls_;
    mutable uint32_t callEpoch_ = 0;
    // For syncChangedBoxes: whether this node's box was ever written to its
    // element, and whether one below it may not have been.
    bool synced_ = false;
    bool unsyncedBelow_ = false;

    // Synthetic ::before / ::after wrappers (only set on element-kind adapters
    // whose host has resolved pseudo content). The wrappers live outside
    // children_ so getLayoutChildren() can return them via pseudoBefore/After.
    // Mutable: ensurePseudo creates/destroys them on demand from a const
    // accessor when the host's pseudo content turns on or off between layouts.
    mutable std::unique_ptr<LayoutNodeAdapter> pseudoBeforeAdapter_;
    mutable std::unique_ptr<LayoutNodeAdapter> pseudoAfterAdapter_;

    // Pseudo-element identification (set on synthetic adapters only).
    dom::Element* pseudoHost_ = nullptr;
    std::string pseudoWhich_;       // "before" or "after"
    std::string pseudoTag_;         // "::before" or "::after" (stable backing for tagName view)
    bool pseudoIsText_ = false;     // false: pseudo wrapper; true: pseudo's text child
};

} // namespace bro::dom
