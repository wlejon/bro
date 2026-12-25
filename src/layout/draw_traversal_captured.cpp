// Painting for view transitions (engine/view_transitions.h): the page with
// each captured element recorded into a picture of its own, and the
// ::view-transition pseudo-element tree that shows those pictures. And one
// element drawn alone, as such a picture, for a canvas.

#include "layout/draw_traversal_internal.h"
#include "layout/transition_box.h"
#include "dom/document.h"
#include "dom/element_geometry.h"
#include "dom/highlight_registry.h"
#include "render/recording_renderer.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace bro::layout {

namespace {

using Style = htmlayout::css::ComputedStyle;

const std::string& valueOf(const Style& s, const char* prop) {
    static const std::string none;
    const auto it = s.find(prop);
    return it == s.end() ? none : it->second;
}

// A length or percentage of `ref`; nothing for auto and the other keywords.
std::optional<float> lengthOf(const Style& s, const char* prop, float ref) {
    const std::string& v = valueOf(s, prop);
    if (v.empty() || v == "auto" || v == "none") return std::nullopt;
    const char c = v[0];
    const bool number = (c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.';
    if (!number && v.find('(') == std::string::npos) return std::nullopt;
    return parseLengthPx(v, ref);
}

float borderOf(const Style& s, const char* width, const char* style) {
    const std::string& line = valueOf(s, style);
    if (line.empty() || line == "none" || line == "hidden") return 0.0f;
    const std::string& w = valueOf(s, width);
    if (w == "thin") return 1.0f;
    if (w == "medium") return 3.0f;
    if (w == "thick") return 5.0f;
    return std::max(0.0f, parseLengthPx(w));
}

// One axis of an out-of-flow box: its border-box start and content size.
struct Axis {
    const char *start, *end, *size, *min, *max, *marginStart, *marginEnd;
};
constexpr Axis kHorizontal{"left", "right", "width", "min-width", "max-width", "margin-left", "margin-right"};
constexpr Axis kVertical{"top", "bottom", "height", "min-height", "max-height", "margin-top", "margin-bottom"};

struct Placed {
    float start = 0;   // of the border box, from the containing block's
    float size = 0;    // of the content box
};

// `edges`: its padding and border along the axis. `natural`: the content size
// of `auto` when the insets do not decide it; `replaced`: they never do.
// Percentages of margins are the containing block's width (`marginRef`).
Placed placeOnAxis(const Style& s, const Axis& a, float containing, float marginRef, float edges, float natural,
                   bool replaced) {
    const bool borderBox = valueOf(s, "box-sizing") == "border-box";
    const auto content = [&](float v) { return std::max(0.0f, borderBox ? v - edges : v); };
    const auto start = lengthOf(s, a.start, containing), end = lengthOf(s, a.end, containing);
    const auto size = lengthOf(s, a.size, containing);
    const auto m0 = lengthOf(s, a.marginStart, marginRef), m1 = lengthOf(s, a.marginEnd, marginRef);

    Placed p;
    if (size) p.size = content(*size);
    else if (!replaced && start && end)
        p.size = std::max(0.0f, containing - *start - *end - m0.value_or(0) - m1.value_or(0) - edges);
    else p.size = natural;
    if (const auto v = lengthOf(s, a.max, containing)) p.size = std::min(p.size, content(*v));
    if (const auto v = lengthOf(s, a.min, containing)) p.size = std::max(p.size, content(*v));

    const float outer = p.size + edges;
    if (start && end) {
        // Auto margins share what is left over.
        const float room = containing - *start - *end - outer - m0.value_or(0) - m1.value_or(0);
        const bool auto0 = valueOf(s, a.marginStart) == "auto", auto1 = valueOf(s, a.marginEnd) == "auto";
        p.start = *start + m0.value_or(0);
        if (room > 0 && auto0) p.start += auto1 ? room / 2 : room;
    } else if (end && !start) {
        p.start = containing - *end - m1.value_or(0) - outer;
    } else {
        p.start = start.value_or(0) + m0.value_or(0);
    }
    return p;
}

}  // namespace

std::vector<DrawTraversal::CapturedPicture> DrawTraversal::drawCaptured(
    dom::Element* root, float scrollX, float scrollY, int viewportW, int viewportH,
    const std::unordered_set<dom::Element*>& captured) {
    std::vector<CapturedPicture> out;
    if (!root || !recorder_) return out;
    viewportW_ = viewportW;
    viewportH_ = viewportH;
    viewportTop_ = 0;
    rootOffsetX_ = scrollX;
    rootOffsetY_ = scrollY;
    skipSet_.clear();
    clipRectStack_.clear();
    passScrollLayers_.clear();
    pieceScroller_ = nullptr;
    // The span cache keeps what the page paints as a whole, which this is not.
    activeCache_ = nullptr;
    dom::Element::advancePaintEpoch();

    capturedSet_ = &captured;
    capturedFound_.clear();
    auto rootSC = buildStackingContextTree(root, scrollX, scrollY);
    spanPinned_ = false;
    spanSnapped_ = false;
    snapOriginX_ = snapOriginY_ = 0.0f;
    transformDepth_ = 0;
    ownedBars_.clear();

    out.push_back({root, std::make_shared<render::CommandBuffer>(), 0.0f, 0.0f, static_cast<float>(viewportW),
                   static_cast<float>(viewportH), true});
    if (rootSC) {
        if (scrollbarPaint_) assignScrollbars(rootSC.get());
        render::CommandBuffer* outer = recorder_->buffer();
        // Each picture, and right after it those of the captured elements the
        // walk came to in it: paint order, one in another above it.
        std::vector<StackingContext*> contexts{rootSC.get()};
        for (size_t i = 0; i < contexts.size(); ++i) {
            StackingContext* sc = contexts[i];
            recorder_->setBuffer(out[i].commands.get());
            spanVolatile_ = SpanMiss::Count;
            clipRectStack_.clear();
            transformDepth_ = 0;
            capturedFound_.clear();
            capturedRoot_ = i == 0 ? nullptr : sc;
            paintStackingContext(sc, false, i == 0);
            if (i == 0) paintTopLayer(root);
            out[i].still = spanVolatile_ == SpanMiss::Count;

            const std::vector<StackingContext*> found = std::exchange(capturedFound_, {});
            contexts.insert(contexts.begin() + static_cast<std::ptrdiff_t>(i) + 1, found.begin(), found.end());
            std::vector<CapturedPicture> pictures;
            pictures.reserve(found.size());
            for (const StackingContext* c : found) {
                const auto& box = c->root->layoutBox();
                pictures.push_back({c->root, std::make_shared<render::CommandBuffer>(),
                                    box.contentRect.x + c->offsetX - box.padding.left - box.border.left,
                                    box.contentRect.y + c->offsetY - box.padding.top - box.border.top, box.fullWidth(),
                                    box.fullHeight(), true});
            }
            out.insert(out.begin() + static_cast<std::ptrdiff_t>(i) + 1, std::make_move_iterator(pictures.begin()),
                       std::make_move_iterator(pictures.end()));
        }
        recorder_->setBuffer(outer);
    }
    capturedRoot_ = nullptr;
    capturedSet_ = nullptr;
    spanVolatile_ = SpanMiss::Count;
    clipRectStack_.clear();
    ownedBars_.clear();
    topLayerSCs_.clear();
    frameSCs_.clear();
    frameOverlaySCs_.clear();
    return out;
}

void DrawTraversal::drawAlone(dom::Element* elem) {
    if (!elem || !renderer_) return;
    const dom::AbsoluteRect at = dom::absoluteBorderBox(elem);
    rootOffsetX_ = -at.x;
    rootOffsetY_ = -at.y;
    skipSet_.clear();
    clipRectStack_.clear();
    passScrollLayers_.clear();
    pieceScroller_ = nullptr;
    activeCache_ = nullptr;
    snapOriginX_ = snapOriginY_ = 0.0f;
    transformDepth_ = 0;
    ownedBars_.clear();
    dom::HighlightRegistry::refresh(elem->document());

    const auto& box = elem->layoutBox();
    const auto sc = buildStackingContextTree(elem, box.border.left + box.padding.left - box.contentRect.x,
                                             box.border.top + box.padding.top - box.contentRect.y);
    sc->captured = true;
    capturedRoot_ = sc.get();
    paintStackingContext(sc.get());
    capturedRoot_ = nullptr;
    topLayerSCs_.clear();
}

void DrawTraversal::paintTransitionTree(dom::Element* host, const TransitionBox& tree, int viewportW, int viewportH) {
    if (!host || !renderer_) return;
    viewportW_ = viewportW;
    viewportH_ = viewportH;
    viewportTop_ = 0;
    paintTransitionBox(host, tree, 0.0f, 0.0f, static_cast<float>(viewportW), static_cast<float>(viewportH));
}

void DrawTraversal::paintTransitionBox(dom::Element* host, const TransitionBox& tb, float cbX, float cbY, float cbW,
                                       float cbH) {
    const Style& style = tb.style;
    if (style.empty() || valueOf(style, "display") == "none" || opacityHidesAll(style)) return;

    const PaintFont font(style);
    htmlayout::layout::LayoutBox box;
    float bx, by, bw, bh;
    {
        box.border.left = borderOf(style, "border-left-width", "border-left-style");
        box.border.right = borderOf(style, "border-right-width", "border-right-style");
        box.border.top = borderOf(style, "border-top-width", "border-top-style");
        box.border.bottom = borderOf(style, "border-bottom-width", "border-bottom-style");
        box.padding.left = std::max(0.0f, lengthOf(style, "padding-left", cbW).value_or(0));
        box.padding.right = std::max(0.0f, lengthOf(style, "padding-right", cbW).value_or(0));
        box.padding.top = std::max(0.0f, lengthOf(style, "padding-top", cbW).value_or(0));
        box.padding.bottom = std::max(0.0f, lengthOf(style, "padding-bottom", cbW).value_or(0));
        const float edgesX = box.border.left + box.border.right + box.padding.left + box.padding.right;
        const float edgesY = box.border.top + box.border.bottom + box.padding.top + box.padding.bottom;

        // A picture keeps its shape: an auto side follows the other.
        const bool replaced = tb.picture != nullptr;
        float naturalW = replaced ? tb.picW : 0.0f;
        if (replaced && tb.picH > 0 && !lengthOf(style, "width", cbW))
            if (const auto h = lengthOf(style, "height", cbH)) naturalW = *h * tb.picW / tb.picH;
        const Placed x = placeOnAxis(style, kHorizontal, cbW, cbW, edgesX, naturalW, replaced);
        const float naturalH = replaced && tb.picW > 0 ? x.size * tb.picH / tb.picW : 0.0f;
        const Placed y = placeOnAxis(style, kVertical, cbH, cbW, edgesY, naturalH, replaced);
        bx = cbX + x.start;
        by = cbY + y.start;
        bw = x.size + edgesX;
        bh = y.size + edgesY;
        box.contentRect.x = bx + box.border.left + box.padding.left;
        box.contentRect.y = by + box.border.top + box.padding.top;
        box.contentRect.width = x.size;
        box.contentRect.height = y.size;
    }

    int open = 0;
    if (const render::BlendMode mode = parseBlendMode(valueOf(style, "mix-blend-mode"));
        mode != render::BlendMode::Normal) {
        renderer_->saveLayerWithBlend(mode);
        ++open;
    } else if (valueOf(style, "isolation") == "isolate") {
        // What blends inside it blends with nothing outside it.
        renderer_->saveLayerAlpha(255);
        ++open;
    }
    // The backdrop is what is under it now, inside its transform and before
    // its opacity and filter open a layer.
    if (const std::string& bf = valueOf(style, "backdrop-filter"); !bf.empty() && bf != "none") {
        const auto filters = parseCSSFilter(bf, styleCurrentColor(style),
                                            shadowLengthContext(host, style, viewportW_, viewportH_));
        if (!filters.empty()) {
            Style placed(static_cast<const htmlayout::css::StyleMap&>(style));
            placed["opacity"] = "1";
            placed["filter"] = "none";
            placed["clip-path"] = "none";
            int saved = beginPseudoEffects(host, placed, bx, by, bw, bh);
            const std::string& o = valueOf(style, "opacity");
            const float opacity = o.empty() ? 1.0f : std::clamp(std::strtof(o.c_str(), nullptr), 0.0f, 1.0f);
            renderer_->drawBackdropFilter(filters, bx, by, bw, bh, getRadii(style, bw, bh), opacity);
            while (saved-- > 0) renderer_->restore();
        }
    }
    open += beginPseudoEffects(host, style, bx, by, bw, bh);

    const bool visible = valueOf(style, "visibility") != "hidden";
    if (visible && bw > 0 && bh > 0) {
        const PaintBox paint{style, box, nullptr, host};
        paintBoxDecorations(paint, bx, by, bw, bh);
        paintOutline(paint, bx, by, bw, bh);
    }

    if (overflowAxisClips(valueOf(style, "overflow-x")) || overflowAxisClips(valueOf(style, "overflow-y"))) {
        renderer_->save();
        ++open;
        const render::Radii radii = getRadii(style, bw, bh);
        if (radii.isZero()) renderer_->setClip(bx, by, bw, bh);
        else renderer_->setClipRRect(bx, by, bw, bh, radii);
    }

    if (tb.picture && visible) paintTransitionPicture(tb, box);

    // Those with a z-index in its order, the rest in the tree's.
    std::vector<std::pair<int, const TransitionBox*>> order;
    order.reserve(tb.children.size());
    for (const TransitionBox& c : tb.children) {
        int z = 0;
        getZIndex(c.style, z);
        order.emplace_back(z, &c);
    }
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [z, c] : order)
        paintTransitionBox(host, *c, bx + box.border.left, by + box.border.top,
                           bw - box.border.left - box.border.right, bh - box.border.top - box.border.bottom);

    while (open-- > 0) renderer_->restore();
}

void DrawTraversal::paintTransitionPicture(const TransitionBox& tb, const htmlayout::layout::LayoutBox& box) {
    const auto& r = box.contentRect;
    if (tb.picture->commandCount() == 0 || r.width <= 0 || r.height <= 0 || tb.picW <= 0 || tb.picH <= 0) return;

    float w = r.width, h = r.height;
    const std::string& fit = valueOf(tb.style, "object-fit");
    const float sx = r.width / tb.picW, sy = r.height / tb.picH;
    float scale = 0.0f;  // 0: stretched to the box
    if (fit == "contain") scale = std::min(sx, sy);
    else if (fit == "cover") scale = std::max(sx, sy);
    else if (fit == "none") scale = 1.0f;
    else if (fit == "scale-down") scale = std::min(1.0f, std::min(sx, sy));
    if (scale > 0.0f) {
        w = tb.picW * scale;
        h = tb.picH * scale;
    }
    // object-position is a point of the room left, as transform-origin is a
    // point of a box.
    float px = (r.width - w) / 2, py = (r.height - h) / 2;
    if (const std::string& at = valueOf(tb.style, "object-position"); !at.empty())
        htmlayout::css::parseTransformOrigin(at, r.width - w, r.height - h, px, py);

    renderer_->save();
    if (w > r.width + 0.01f || h > r.height + 0.01f) renderer_->setClip(r.x, r.y, r.width, r.height);
    renderer_->translate(r.x + px, r.y + py);
    if (w != tb.picW || h != tb.picH) renderer_->scale(w / tb.picW, h / tb.picH);
    if (tb.picClipped) renderer_->setClip(0, 0, tb.picW, tb.picH);
    if (tb.picX != 0 || tb.picY != 0) renderer_->translate(-tb.picX, -tb.picY);
    if (recorder_) recorder_->recordSpan(tb.picture);
    renderer_->restore();
}

}  // namespace bro::layout
