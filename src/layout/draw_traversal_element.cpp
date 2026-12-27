// drawElementContent: paints one element box — transform / opacity / filter /
// clip-path wrappers, box shadows, background, borders, outline, column rules,
// list markers, the overflow clip, layer breaks, children and pseudo-elements,
// and replaced content (form controls, <video>, <img>).

#include "layout/draw_traversal_internal.h"
#include "layout/counter_style.h"
#include "layout/el_input.h"
#include "layout/el_textarea.h"
#include "layout/el_select.h"
#include "layout/el_svg.h"
#include "layout/svg_common.h"
#include "layout/svg_image.h"
#include "layout/el_video.h"
#include "layout/el_terminal.h"
#include "layout/el_remote_view.h"
#include "layout/formatting_context.h"
#include "layout/line_clamp.h"
#include "render/image_store.h"
#include "canvas/canvas_scene.h"
#include "dom/accessibility.h"
#include "dom/element_geometry.h"
#include "dom/element_scroll.h"
#include "dom/node.h"
#include "dom/text_node.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <optional>
#include <sstream>

namespace bro::layout {
namespace {

// Where a block's first line has its baseline, from the top of its content:
// its own line's, else that of the first block in it that has one.
std::optional<float> firstLineBaseline(dom::Element* block) {
    const auto& box = block->layoutBox();
    if (htmlayout::layout::hasBaseline(box.firstBaselineOffset)) return box.firstBaselineOffset;
    for (dom::Element* child : block->children()) {
        const auto& style = child->computedStyle();
        const auto is = [&](const char* prop, const char* value) {
            const auto it = style.find(prop);
            return it != style.end() && it->second == value;
        };
        if (is("display", "none") || is("position", "absolute") || is("position", "fixed") || is("float", "left") ||
            is("float", "right"))
            continue;
        if (const auto at = firstLineBaseline(child)) return child->layoutBox().contentRect.y + *at;
        if (child->layoutBox().fullHeight() > 0) return std::nullopt;
    }
    return std::nullopt;
}

}  // namespace

DrawTraversal::PaintBox DrawTraversal::paintBoxOf(dom::Element* elem) {
    return PaintBox{elem->computedStyle(), elem->layoutBox(), elem, elem};
}

namespace {

// The text runs an inline element's lines are made of: its own text and that of
// inline descendants, in the same space as layoutBox().contentRect. Atomic
// inlines (inline-block, replaced) are left out — they are boxes of their own.
void collectInlineRuns(const dom::Element* el, std::vector<htmlayout::layout::Rect>& out) {
    for (const dom::Node* child : el->childNodes()) {
        if (child->nodeType() == dom::NodeType::Text) {
            for (const auto& r : static_cast<const dom::TextNode*>(child)->layoutBox().textRuns)
                if (r.width > 0 && r.height > 0) out.push_back({r.x, r.y, r.width, r.height});
        } else if (child->nodeType() == dom::NodeType::Element) {
            auto* ce = static_cast<const dom::Element*>(child);
            auto& cs = ce->computedStyle();
            auto d = cs.find("display");
            if (d == cs.end() || d->second == "inline" || d->second == "ruby") collectInlineRuns(ce, out);
        }
    }
}

// A `display: inline` element's border-box fragments, one per line it sits on
// (box-decoration-break: slice): each line's text extent, widened by the
// element's vertical padding + border on every fragment and its inline-start /
// inline-end padding + border on the first / last. The same construction as
// `inlineFragmentRects` (selection_geometry.cpp), which getClientRects uses,
// read off the placed runs so painting needs no text metrics. Fewer than two
// fragments means the element's one box is already right.
std::vector<htmlayout::layout::Rect> inlinePaintFragments(const dom::Element* el) {
    std::vector<htmlayout::layout::Rect> runs, lines;
    collectInlineRuns(el, runs);
    for (const auto& b : runs) {
        const float mid = b.y + b.height * 0.5f;
        bool merged = false;
        for (auto& l : lines) {
            if (mid >= l.y && mid <= l.y + l.height) {
                const float x0 = std::min(l.x, b.x), y0 = std::min(l.y, b.y);
                const float x1 = std::max(l.x + l.width, b.x + b.width);
                const float y1 = std::max(l.y + l.height, b.y + b.height);
                l = {x0, y0, x1 - x0, y1 - y0};
                merged = true;
                break;
            }
        }
        if (!merged) lines.push_back(b);
    }
    if (lines.size() < 2) return {};
    std::sort(lines.begin(), lines.end(),
              [](const auto& a, const auto& b) { return a.y < b.y; });
    const auto& box = el->layoutBox();
    const float top = box.padding.top + box.border.top;
    const float bottom = box.padding.bottom + box.border.bottom;
    for (auto& l : lines) { l.y -= top; l.height += top + bottom; }
    const auto is = [&](const char* name, const char* value) {
        const auto it = el->computedStyle().find(name);
        return it != el->computedStyle().end() && it->second == value;
    };
    const bool clone = is("box-decoration-break", "clone"), rtl = is("direction", "rtl");
    const float left = box.padding.left + box.border.left, right = box.padding.right + box.border.right;
    for (size_t i = 0; i < lines.size(); ++i) {
        const bool first = i == 0, last = i + 1 == lines.size();
        if (clone || (rtl ? last : first)) { lines[i].x -= left; lines[i].width += left; }
        if (clone || (rtl ? first : last)) lines[i].width += right;
    }
    return lines;
}

} // namespace

void DrawTraversal::paintBoxDecorations(const PaintBox& pb, float bx, float by, float bw, float bh) {
    auto& style = pb.style;
    const PaintFont font(style);
    dom::Element* elem = pb.elem;  // null for a pseudo-element
    // A table's go around its grid, not its captions.
    by += pb.box.captionsAbove;
    bh -= pb.box.captionsAbove + pb.box.captionsBelow;

    // Box shadows. CSS paint order:
    //   1. outset shadows (drawn before background, behind the element)
    //   2. background
    //   3. inset shadows (drawn over background, under content, inside the border)
    // Within outset/inset groups, the first shadow in the list paints on
    // top of later ones, so we draw in reverse list order.
    auto bsIt = style.find("box-shadow");
    std::vector<CssShadow> shadows;
    render::Radii shadowRadii = {{0, 0, 0, 0}, {0, 0, 0, 0}};
    bool hasShadows = (bsIt != style.end() && !bsIt->second.empty() && bsIt->second != "none");
    if (hasShadows) {
        shadowRadii = getRadii(style, bw, bh);
        // A shadow with no colour is currentcolor.
        shadows = parseCssShadowList(bsIt->second, styleCurrentColor(style), 4,
                                     shadowLengthContext(pb.host, style, viewportW_, viewportH_));
    }

    // An inset shadow is cast by the inside of the border, and stays there.
    const auto& edge = pb.box.border;
    render::Radii innerRadii = shadowRadii;
    const float cutX[4] = {edge.left, edge.right, edge.right, edge.left};  // TL, TR, BR, BL
    const float cutY[4] = {edge.top, edge.top, edge.bottom, edge.bottom};
    for (int i = 0; i < 4; ++i) {
        innerRadii.x[i] = std::max(0.0f, shadowRadii.x[i] - cutX[i]);
        innerRadii.y[i] = std::max(0.0f, shadowRadii.y[i] - cutY[i]);
    }

    auto drawShadows = [&](bool wantInset) {
        for (int si = static_cast<int>(shadows.size()) - 1; si >= 0; --si) {
            const CssShadow& s = shadows[si];
            if (s.inset != wantInset) continue;
            if (wantInset)
                renderer_->drawBoxShadowRadii(bx + edge.left, by + edge.top, std::max(0.0f, bw - edge.left - edge.right),
                                              std::max(0.0f, bh - edge.top - edge.bottom), innerRadii,
                                              s.dx, s.dy, s.blur, s.spread, s.color, true);
            else
                renderer_->drawBoxShadowRadii(bx, by, bw, bh, shadowRadii,
                                              s.dx, s.dy, s.blur, s.spread, s.color, false);
        }
    };

    // Outset shadows first (behind background).
    if (hasShadows) drawShadows(false);

    // For html/body elements, background covers the entire viewport (CSS2.1 spec).
    // viewportTop_ offsets for engine-reserved insets (e.g. menu bar).
    std::string tag = elem ? elem->tagName() : std::string();
    if ((tag == "html" || tag == "HTML" || tag == "body" || tag == "BODY") &&
        viewportW_ > 0 && viewportH_ > 0) {
        spanPinned_ = true;  // the viewport's rect, whatever the scroll
        if (viewportCb_) viewportCb_(true);
        drawBackground(pb, 0, static_cast<float>(viewportTop_),
                       static_cast<float>(viewportW_), static_cast<float>(viewportH_));
        if (viewportCb_) viewportCb_(false);
    } else {
        // A fieldset's background starts at its painted border-box top
        // (the legend's vertical center), not the layout box top.
        float fsShift = fieldsetTopShift(elem, bx, by);
        drawBackground(pb, bx, by + fsShift, bw, bh - fsShift);
    }

    // Inset shadows after background (so they're visible on top of it).
    if (hasShadows) drawShadows(true);

    // Draw borders (skipped here for border-collapse tables — they
    // repaint after children so the table border wins on the gridline)
    if (!isCollapsedTable(elem)) {
        drawBorders(pb, bx, by, bw, bh);
    }
}

void DrawTraversal::paintOutline(const PaintBox& pb, float bx, float by, float bw, float bh) {
    auto& style = pb.style;
    const PaintFont font(style);
    // (outside the border box)
    auto olwIt = style.find("outline-width");
    auto olsIt = style.find("outline-style");
    if (olwIt != style.end() && olsIt != style.end() && olsIt->second != "none") {
        float olw = parseLengthPx(olwIt->second);
        if (olw > 0) {
            bromath::Color olc = cfromColor8({0, 0, 0, 255});
            auto olcIt = style.find("outline-color");
            if (olcIt != style.end()) tryParseColor(olcIt->second, olc);
            float olOff = 0;
            auto oloIt = style.find("outline-offset");
            if (oloIt != style.end()) olOff = parseLengthPx(oloIt->second);
            float ox = bx - olw - olOff;
            float oy = by - olw - olOff;
            float ow = bw + 2 * (olw + olOff);
            float oh = bh + 2 * (olw + olOff);
            // Round corners go round with it, that much further out.
            const render::Radii r = getRadii(style, bw, bh);
            bool rounded = false;
            for (int i = 0; i < 4; ++i) rounded = rounded || (r.x[i] > 0 && r.y[i] > 0);
            if (rounded) {
                render::Radii out = r;
                for (int i = 0; i < 4; ++i) {
                    const float grow = r.x[i] > 0 && r.y[i] > 0 ? olOff + olw / 2 : 0.0f;
                    out.x[i] = std::max(0.0f, r.x[i] + grow);
                    out.y[i] = std::max(0.0f, r.y[i] + grow);
                }
                renderer_->drawRoundRectRadii(ox + olw / 2, oy + olw / 2, ow - olw, oh - olw, out, olw, olc);
                return;
            }
            // Top, Bottom, Left, Right as filled rects
            renderer_->fillRect(ox, oy, ow, olw, olc);
            renderer_->fillRect(ox, oy + oh - olw, ow, olw, olc);
            renderer_->fillRect(ox, oy + olw, olw, oh - 2*olw, olc);
            renderer_->fillRect(ox + ow - olw, oy + olw, olw, oh - 2*olw, olc);
        }
    }
}

void DrawTraversal::paintElement(dom::Element* elem, float offsetX, float offsetY) {
    if (!elem) return;

    auto& style = elem->computedStyle();

    // Check display:none
    auto dispIt = style.find("display");
    if (dispIt != style.end() && dispIt->second == "none") return;

    // Flow-collapsed content (closed <details> body — UA -x-flow-collapse):
    // laid out with real geometry but never painted, whole subtree.
    auto fcIt = style.find("-x-flow-collapse");
    if (fcIt != style.end() && fcIt->second == "collapse") return;

    // Past a line-clamp container's clamp point (htmlayout line_clamp.h):
    // laid out, not hit-testable, and not painted — background, border and
    // subtree alike. The clamped text needs no check; its runs are gone.
    if (elem->layoutBox().clampHidden) return;

    // Fully transparent (a stacking-context root's was checked, and its
    // wrappers applied, by paintStackingContext): nothing of it shows.
    if (!scRootSkipWrap_.count(elem) && opacityHidesAll(style)) return;

    // Check visibility:hidden (still occupies space but not drawn)
    bool visible = true;
    auto visIt = style.find("visibility");
    if (visIt != style.end() && visIt->second == "hidden") visible = false;

    auto& box = elem->layoutBox();
    float x = box.contentRect.x + offsetX;
    float y = box.contentRect.y + offsetY;
    float w = box.contentRect.width;
    float h = box.contentRect.height;

    // Border box for background/border drawing
    float bx = x - box.padding.left - box.border.left;
    float by = y - box.padding.top - box.border.top;
    float bw = box.fullWidth();
    float bh = box.fullHeight();

    // CSS Transform / opacity / filter: wrap entire element drawing.
    // For stacking-context roots, paintStackingContext has already wrapped
    // these around the full SC subtree (so positioned descendants inherit the
    // transform); skip re-applying them here in that case.
    bool skipWrap = scRootSkipWrap_.count(elem) > 0;

    // Off-screen culling. When an ancestor clips its overflow (a scroll
    // container), any in-flow descendant whose border box lies entirely outside
    // that clip paints nothing, so skip recording it and its whole subtree. This
    // is what keeps the base re-record O(visible) instead of O(total DOM): a long
    // list (e.g. a 300-row model picker) re-records on every hover/scroll frame,
    // and without this every row is recorded even when only ~15 are on screen —
    // the source of hover/scroll lag on big lists.
    //
    // Kept conservative to never drop visible paint:
    //   * only inside an active clip (clipRectStack_ non-empty) — the clip
    //     guarantees in-flow descendants can't paint beyond it — and with no
    //     transform between the two, which puts them in other coordinates;
    //   * only in-flow, untransformed boxes. absolute/fixed can escape the clip,
    //     sticky is repositioned at paint time, and a transform can map the box
    //     back on screen — layoutBox already bakes in relative/sticky offsets;
    //   * overscan the clip by a slack margin so a just-off-screen element's
    //     box-shadow/outline spilling toward the viewport still records.
    if (!clipRectStack_.empty() && !skipWrap && clipRectStack_.back().depth == transformDepth_) {
        const ClipBox& clip = clipRectStack_.back();
        constexpr float kCullSlack = SpanKey::kCullSlack;  // covers typical shadow/outline spill
        bool outside = by + bh < clip.y - kCullSlack ||
                       by      > clip.y + clip.h + kCullSlack ||
                       bx + bw < clip.x - kCullSlack ||
                       bx      > clip.x + clip.w + kCullSlack;
        if (outside) {
            auto posIt = style.find("position");
            bool inFlow = posIt == style.end() ||
                          posIt->second == "static" ||
                          posIt->second == "relative";
            bool noTransform = !hasAnyTransform(style);
            if (inFlow && noTransform) return;
        }
    }

    bool hasTransform = false;
    if (!skipWrap) {
        const std::string trStr = boxTransform(elem, style, bw, bh);
        const bool hasT = !trStr.empty();
        float persp = parentPerspective(elem);
        bool wants3D = (persp > 0) || (hasT && transformHas3D(trStr));

        if (wants3D) {
            // 4x4 path (3D transforms or ancestor perspective).
            // Parent border box in absolute coords:
            float pbx = 0, pby = 0, pbw = 0, pbh = 0;
            const htmlayout::css::ComputedStyle* perspStyle = nullptr;
            if (auto* parent = elem->layoutParent()) {
                auto& pb = parent->layoutBox();
                pbx = offsetX - pb.padding.left - pb.border.left;
                pby = offsetY - pb.padding.top - pb.border.top;
                pbw = pb.fullWidth();
                pbh = pb.fullHeight();
                perspStyle = &parent->computedStyle();
            }
            bool is3D = false;
            auto m4 = buildElementTransform4x4(style, trStr, bx, by, bw, bh,
                                               persp, pbx, pby, pbw, pbh,
                                               perspStyle, is3D);
            if (!m4.isIdentity()) {
                hasTransform = true;
                renderer_->save();
                if (is3D) {
                    renderer_->concat4x4(m4.m);
                } else {
                    auto m2 = m4.to2D();
                    renderer_->concat(m2.a, m2.b, m2.c, m2.d, m2.e, m2.f);
                }
            }
        } else if (hasT) {
            auto mat = htmlayout::css::parseTransform(trStr, bw, bh);
            if (!mat.isIdentity()) {
                hasTransform = true;
                float ox, oy;
                auto toIt = style.find("transform-origin");
                std::string_view originVal =
                    (toIt != style.end()) ? std::string_view(toIt->second)
                                          : std::string_view();
                htmlayout::css::parseTransformOrigin(originVal, bw, bh, ox, oy);
                // Apply: translate to origin, concat matrix, translate back
                renderer_->save();
                renderer_->translate(bx + ox, by + oy);
                renderer_->concat(mat.a, mat.b, mat.c, mat.d, mat.e, mat.f);
                renderer_->translate(-(bx + ox), -(by + oy));
            }
        }
    }

    // No clip under it is snapped to device pixels (snapClip).
    const TransformScope transformScope(transformDepth_, hasTransform);

    // Opacity: wrap entire element in a layer
    float opacity = 1.0f;
    if (!skipWrap) {
        auto opIt = style.find("opacity");
        if (opIt != style.end()) opacity = std::clamp(std::strtof(opIt->second.c_str(), nullptr), 0.0f, 1.0f);
    }
    const bool hasOpacity = opacity < 1.0f;
    if (hasOpacity) renderer_->saveLayerAlpha(static_cast<uint8_t>(opacity * 255));
    const AlphaScope alphaScope(layerAlpha_, opacity);

    // CSS filter: wrap element drawing in a filter layer
    int filterLayers = 0;
    if (!skipWrap) {
        auto fIt = style.find("filter");
        if (fIt != style.end() && !fIt->second.empty() && fIt->second != "none") {
            filterLayers = pushFilterLayers(
                renderer_, elem, fIt->second, gfx::Rect::xywh(bx, by, bw, bh), styleCurrentColor(style),
                shadowLengthContext(elem, style, viewportW_, viewportH_),
                [this, elem](const std::string& href) { return paintImage(href, true, elem); });
            if (fIt->second.find("url(") != std::string::npos) noteVolatile(SpanMiss::SvgReference);
        }
    }
    const auto endFilter = [&] {
        for (int i = 0; i < filterLayers; ++i) renderer_->restore();
    };

    // CSS clip-path: clip the element (background, border, in-flow content)
    // to the specified shape. Restored after children paint. A stacking-context
    // root's is applied by paintStackingContext around its whole subtree,
    // positioned descendants included (scRootClipped_).
    const bool hasClipPath = !scRootClipped_.count(elem) && pushClipPath(*renderer_, style, bx, by, bw, bh);

    const bool ownPicture = elem->controlKind() != dom::ControlKind::None || elem->tagName() == "IMG" || dom::isFormula(elem) ||
                            elem->canvasScene() || elem->sceneGraph() || elem->webglContext() || elem->kernelCanvas() ||
                            elem->webgpuContext();
    const SubjectScope subject(*this, ownPicture ? elem : nullptr);

    std::vector<htmlayout::layout::Rect> frags;
    bool acrossLines = false;
    const auto paintBox = [&](BoxPainter paint) {
        if (frags.empty()) (this->*paint)(paintBoxOf(elem), bx, by, bw, bh);
        else paintFragments(paint, paintBoxOf(elem), frags, acrossLines);
    };

    bool needsClip = false;
    // What every way out of here does: the outline goes over the content,
    // outside its clip, and the wrappers opened above are closed.
    const auto finish = [&] {
        if (needsClip) {
            renderer_->restore();
            popClipRect();
        }
        if (visible) paintBox(&DrawTraversal::paintOutline);
        if (hasClipPath) renderer_->restore();
        endFilter();
        if (hasOpacity) renderer_->restore();
        if (hasTransform) renderer_->restore();
    };

    if (visible) {
        // A `display: inline` element that wraps is a box per line, not one
        // box around all of them: painted as its union, a wrapped badge's
        // background covered whole lines of the text beside it.
        {
            auto dIt = style.find("display");
            if (dIt == style.end() || dIt->second == "inline" || dIt->second == "ruby")
                frags = inlinePaintFragments(elem);
        }
        // A block divided over columns has its pieces from layout, about its
        // border box.
        acrossLines = !frags.empty();
        if (!acrossLines) frags = box.fragments;
        for (auto& f : frags) {
            f.x += acrossLines ? offsetX : bx;
            f.y += acrossLines ? offsetY : by;
        }
        paintBox(&DrawTraversal::paintBoxDecorations);

        // Column rules for multicol containers: one rule centered in each
        // column gap, spanning the content height. Geometry mirrors the
        // layout's column computation (block.cpp multicol path) so rules land
        // exactly between the laid-out columns. All rule styles render solid.
        {
            auto ccIt = style.find("column-count");
            auto cwIt = style.find("column-width");
            bool hasCount = ccIt != style.end() && !ccIt->second.empty() &&
                            ccIt->second != "auto";
            bool hasWidth = cwIt != style.end() && !cwIt->second.empty() &&
                            cwIt->second != "auto";
            auto crsIt = style.find("column-rule-style");
            if ((hasCount || hasWidth) && crsIt != style.end() &&
                crsIt->second != "none" && crsIt->second != "hidden" &&
                w > 0 && h > 0) {
                float rw = 3.0f;  // medium
                auto crwIt = style.find("column-rule-width");
                if (crwIt != style.end()) {
                    const std::string& v = crwIt->second;
                    if (v == "thin") rw = 1.0f;
                    else if (v == "medium") rw = 3.0f;
                    else if (v == "thick") rw = 5.0f;
                    else rw = parseLengthPx(v);
                }
                if (rw > 0) {
                    // column-rule-color defaults to currentColor.
                    bromath::Color rc = cfromColor8({0, 0, 0, 255});
                    auto crcIt = style.find("column-rule-color");
                    if (crcIt == style.end()) crcIt = style.find("color");
                    if (crcIt != style.end()) tryParseColor(crcIt->second, rc);

                    const auto text = [&](const char* prop) {
                        const auto it = style.find(prop);
                        return it == style.end() ? std::string() : it->second;
                    };
                    const auto [count, colW, gap] = htmlayout::layout::columnGeometry(
                        text("column-count"), text("column-width"), text("column-gap"), w, paintFontSize);
                    // Beside the columns only: a column-span: all child
                    // crosses the rules' line, so they stop at it.
                    std::vector<std::pair<float, float>> runs;
                    float from = y;
                    for (dom::Element* child : elem ? elem->children() : std::vector<dom::Element*>{}) {
                        const auto& cs = child->computedStyle();
                        const auto is = [&](const char* prop, const char* value) {
                            const auto it = cs.find(prop);
                            return it != cs.end() && it->second == value;
                        };
                        if (!is("column-span", "all") || is("display", "none") || is("position", "absolute") ||
                            is("position", "fixed")) continue;
                        const auto& cb = child->layoutBox();
                        const float top = y + cb.contentRect.y - cb.padding.top - cb.border.top - cb.margin.top;
                        if (top > from) runs.emplace_back(from, top - from);
                        from = std::max(from, top + cb.fullHeight() + cb.margin.top + cb.margin.bottom);
                    }
                    if (y + h > from) runs.emplace_back(from, y + h - from);
                    for (int i = 1; i < count; ++i) {
                        float gapLeft = x + colW * i + gap * (i - 1);
                        float rx = gapLeft + gap * 0.5f - rw * 0.5f;
                        for (const auto& [top, height] : runs) renderer_->fillRect(rx, top, rw, height, rc);
                    }
                }
            }
        }

        // Draw list marker for display:list-item boxes (<li>, <summary>…).
        // Outside markers hang left of the content box, aligned to the first
        // line's baseline. Inside markers are inline content at the start of
        // the first line: layout reserves their inline size (htmlayout's
        // insideMarkerInlineSize — Blink geometry: symbol box + 1em margin
        // for symbolic bullets, text + one space for ordinals) and the
        // painter fills the reserved box here.
        {
            auto dispIt = style.find("display");
            auto lstIt = style.find("list-style-type");
            std::string listType = (lstIt != style.end()) ? lstIt->second : "disc";
            auto lspIt = style.find("list-style-position");
            bool outside = (lspIt == style.end() || lspIt->second != "inside");
            const auto lsiIt = style.find("list-style-image");
            const bool pictured = lsiIt != style.end() && !lsiIt->second.empty() && lsiIt->second != "none";
            if (dispIt != style.end() && dispIt->second == "list-item" &&
                (listType != "none" || pictured)) {
                const SubjectScope marker(*this, elem, "marker");
                bromath::Color mc = cfromColor8({0, 0, 0, 255});
                auto mcIt = style.find("color");
                if (mcIt != style.end()) tryParseColor(mcIt->second, mc);

                render::FontRef font = getFontRef(elem);
                // On the first line's baseline. An outside one hangs before the
                // border box, so that padding stands between it and the text;
                // an inside one begins the content.
                auto am = renderer_->measureText("0", font);
                const float baselineY = y + firstLineBaseline(elem).value_or(am.ascent);
                const float bx = outside ? x - box.padding.left - box.border.left : x;
                float gap = 7.0f;   // Blink's marker padding

                if ((pictured && drawMarkerImage(elem, bx, baselineY, outside)) || listType == "none") {
                    // (the picture is the marker)
                } else if (listType == "disclosure-open" ||
                    listType == "disclosure-closed") {
                    // <summary> disclosure triangle. Blink: symbol box is
                    // 0.66em (DisclosureSymbolSize) with a 0.4em end margin;
                    // closed points right, open points down.
                    float fs = 16.0f;
                    auto fsIt = style.find("font-size");
                    if (fsIt != style.end()) {
                        float v = parseLengthPx(fsIt->second);
                        if (v >= 0) fs = v;
                    }
                    float s = 0.66f * fs;
                    float x0 = outside ? (bx - 0.4f * fs - s) : bx;
                    float top = baselineY - am.ascent * 0.35f - s * 0.5f;
                    bromath::Color none = cfromColor8({0, 0, 0, 0});
                    if (listType == "disclosure-closed") {
                        render::PointF pts[3] = {
                            {x0, top}, {x0 + s, top + s * 0.5f}, {x0, top + s}};
                        renderer_->drawPolygon(pts, mc, none, 0);
                    } else {
                        render::PointF pts[3] = {
                            {x0, top}, {x0 + s, top}, {x0 + s * 0.5f, top + s}};
                        renderer_->drawPolygon(pts, mc, none, 0);
                    }
                } else if (listType == "disc" || listType == "circle" ||
                    listType == "square") {
                    // Blink's symbol (list_marker.cc), in whole pixels of the
                    // rounded ascent, so that it grows with the font. Outside:
                    // its left edge stands two thirds of the ascent and the
                    // padding before the box. Inside: at the content-box left,
                    // within the space layout reserved.
                    const int ascent = static_cast<int>(std::lround(am.ascent));
                    const int offset = ascent * 2 / 3;
                    const float r = static_cast<float>((offset + 1) / 2) * 0.5f;
                    const float cy = baselineY - static_cast<float>(ascent - 3 * (ascent - offset) / 2) + r;
                    const float cx = (outside ? bx - gap - static_cast<float>(offset) : bx) + r;
                    if (listType == "disc") {
                        renderer_->drawCircle(cx, cy, r, mc, mc, 0);
                    } else if (listType == "circle") {
                        bromath::Color none = cfromColor8({0, 0, 0, 0});
                        renderer_->drawCircle(cx, cy, r, none, mc, 1.0f);
                    } else {
                        renderer_->fillRect(cx - r, cy - r, 2 * r, 2 * r, mc);
                    }
                } else {
                    // Ordinal marker: position among list-item siblings,
                    // honoring <ol start> and <li value>. What it counts is
                    // the parent's (its children, its start), so the span
                    // stands only while the parent is unchanged too.
                    spanReadsParent_ = true;
                    auto isListItem = [](dom::Node* n) {
                        if (n->nodeType() != dom::NodeType::Element) return false;
                        auto* e = static_cast<dom::Element*>(n);
                        auto& st = e->computedStyle();
                        auto dIt = st.find("display");
                        return dIt != st.end() && dIt->second == "list-item";
                    };
                    int idx = 1;
                    auto* parent = elem->parentNode();
                    if (parent && parent->nodeType() == dom::NodeType::Element) {
                        auto* pe = static_cast<dom::Element*>(parent);
                        const std::string& startAttr = pe->getAttribute("start");
                        if (!startAttr.empty()) idx = std::atoi(startAttr.c_str());
                        for (auto* sib : parent->childNodes()) {
                            if (!isListItem(sib)) continue;
                            auto* se = static_cast<dom::Element*>(sib);
                            const std::string& valAttr = se->getAttribute("value");
                            if (!valAttr.empty()) idx = std::atoi(valAttr.c_str());
                            if (sib == elem) break;
                            ++idx;
                        }
                    }

                    std::string text = htmlayout::layout::counterText(idx, listType);
                    text += ".";
                    // An outside one is followed by a space of its font, not by
                    // the padding bullets have (Blink's suffix is ". ").
                    float tx = outside ? (bx - renderer_->measureText(text + " ", font).width) : bx;
                    renderer_->drawText(text, tx, baselineY, font, mc);
                }
            }
        }
    }

    // Check for overflow clipping. Per CSS spec, when one axis is non-visible
    // and the other is visible, the visible axis is treated as auto — i.e. both
    // axes effectively clip. So clip if EITHER axis is non-visible.
    std::string overflowY = getOverflowY(style);
    std::string overflowX = getOverflowX(style);
    const auto& axisClips = overflowAxisClips;
    if ((axisClips(overflowX) || axisClips(overflowY)) &&
        !overflowBelongsToViewport(elem)) {
        needsClip = true;
        renderer_->save();
        render::Radii clipRadii = getRadii(style, bw, bh);
        float cx = bx, cy = by, cw = bw, ch = bh;
        if (!clipRadii.isZero()) {
            renderer_->setClipRRect(cx, cy, cw, ch, clipRadii);
        } else {
            // On whole device pixels (snapClip), as a scroll layer's
            // compositor clip is.
            snapClip(cx, cy, cw, ch);
            renderer_->setClip(cx, cy, cw, ch);
        }
        // Track the rect so a canvas/WebGL layer break in this subtree can
        // report the clip the compositor must cut it to.
        pushClipRect(cx, cy, cw, ch, clipRadii);
    }

    // SVG elements render their own children via the SVG pipeline — skip DOM traversal
    if (elem->svgControl()) {
        // Its paint is its subtree's (references resolve inside it), styles
        // and box: every change to those stamps it, so it is cached like any
        // other box. Draw the SVG control, then return (no child traversal)
        if (visible) {
            // An <image> inside it decodes through the same store as <img>.
            const SvgImageResolver images = [this, elem](const std::string& href) {
                return paintImage(href, true, elem);
            };
            svgcommon::takeReadOutside();
            elem->svgControl()->draw(renderer_, elem, box, offsetX, offsetY, images);
            if (svgcommon::takeReadOutside()) noteVolatile(SpanMiss::SvgReference);
        }
        finish();
        return;
    }

    // Canvas/WebGL/scene/iframe elements: a layer break, so the compositor
    // interleaves their separately composited layers with the HTML in
    // document order. Their content isn't drawn through renderer_, so it
    // picks up neither the CTM concat above nor the clip stack: the quad
    // is the content box projected through the element's own ancestor
    // transforms (the math getBoundingClientRect() uses, so a zoomed/panned
    // ancestor positions it), plus the pass's root offset (document scroll;
    // the compositor shifts HTML and quads together by the engine inset), and
    // carries the active overflow/scroll clip, the rounded corners and the opacity of the layers
    // open here for the compositor to re-apply.
    if ((elem->sceneGraph() || elem->canvasScene() || elem->webglContext() || elem->kernelCanvas() ||
         elem->webgpuContext() || elem->iframeDoc()) &&
        visible) {
        noteVolatile(SpanMiss::LayerBreak);
        auto emit = [&](const render::LayerSource& source) { breakLayer(elem, {x, y, w, h}, source); };
        // A scene element also has a canvasScene (its 2D ShapeNode/SpriteNode
        // content), composited over the 3D image.
        if (elem->sceneGraph()) {
            if (elem->sceneLayerReady()) emit(render::SceneLayerSource{elem->nodeId()});
            if (elem->canvasScene())
                emit(render::CanvasLayerSource{static_cast<canvas::CanvasScene*>(elem->canvasScene())->sceneId()});
        } else if (elem->canvasScene()) {
            emit(render::CanvasLayerSource{static_cast<canvas::CanvasScene*>(elem->canvasScene())->sceneId()});
        } else if (elem->webglContext()) {
            emit(render::WebGLLayerSource{elem->nodeId()});
        } else if (elem->kernelCanvas()) {
            emit(render::KernelCanvasLayerSource{elem->nodeId()});
        } else if (elem->webgpuContext()) {
            emit(render::WebGPULayerSource{elem->nodeId()});
        } else {
            emit(render::IframeLayerSource{elem->iframeDocId()});
        }
        finish();
        return;
    }

    // <canvas> fallback DOM children are never painted (even before a context is acquired).
    if (elem->tagName() == "canvas" || elem->tagName() == "CANVAS") {
        finish();
        return;
    }

    // A scroll container composited as a scroll layer (layout/scroll_layer.h):
    // its content is recorded into the layer, and what follows it here (its
    // replaced content, a collapsed table's border) it cannot have.
    if (needsClip && scrollLayerHost_ && paintScrollLayer(elem, style, box, visible, x, y, bw, bh)) {
        finish();
        return;
    }

    // Children's offset is the parent's absolute content position
    // (so child positions, which are relative to parent content area, become absolute)
    // Scroll offsets clamped to the valid range — JS may have set them before
    // layout updated.
    paintContent(elem, style, box, visible, x - dom::clampedScrollLeftOf(elem), y - dom::clampedScrollTopOf(elem));

    // Draw replaced element content (input, textarea, select, video, terminal, remote, img)
    if (visible) {
        paintReplacedContent(elem, style, box, offsetX, offsetY);
    }

    // For tables in border-collapse mode, paint the entire resolved collapsed
    // border grid once AFTER cell backgrounds and content (CSS 2.1 §17.6.2.1).
    if (visible && isCollapsedTable(elem)) {
        drawCollapsedTableBorders(elem, x - dom::clampedScrollLeftOf(elem),
                                  y - dom::clampedScrollTopOf(elem));
    }
    finish();
}

} // namespace bro::layout
