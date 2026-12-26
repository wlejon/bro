// Borders: the border-collapse table grid, the <fieldset> legend gap, and the
// separated-border painters (uniform rects, rounded strokes and rings, per-side
// colour wedges, trapezoids, and the dashed / dotted / double / 3D styles).
// border-image is in draw_traversal_border_image.cpp.

#include "layout/css_shape.h"
#include "layout/draw_traversal_internal.h"
#include "dom/node.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace bro::layout {

// Return true if `elem` is a table interior part (cell/row/row-group/col/col-group)
// whose enclosing table has `border-collapse: collapse`. In that case, its borders
// participate in CSS 2.1 §17.6.2.1 grid resolution at the table level rather than
// painting per-element.
static bool isPartOfCollapsedTable(dom::Element* elem) {
    if (!elem) return false;
    auto& cs = elem->computedStyle();
    auto dIt = cs.find("display");
    if (dIt == cs.end()) return false;
    const std::string& d = dIt->second;
    if (d != "table-cell" && d != "table-row" &&
        d != "table-row-group" && d != "table-header-group" && d != "table-footer-group" &&
        d != "table-column" && d != "table-column-group") {
        return false;
    }
    auto* p = elem->layoutParent();
    while (p) {
        auto& ps = p->computedStyle();
        auto pdIt = ps.find("display");
        const std::string& pd = (pdIt != ps.end()) ? pdIt->second : std::string{};
        if (pd == "table" || pd == "inline-table") {
            auto bcIt = ps.find("border-collapse");
            return (bcIt != ps.end() && bcIt->second == "collapse");
        }
        p = p->layoutParent();
    }
    return false;
}

namespace {

struct CollapsedEdge {
    float width = 0.0f;
    std::string style = "none";
    bromath::Color color{};
    int styleRank = 0;
    int specificity = 0; // cell=6, row=5, rowgroup=4, col=3, colgroup=2, table=1
    bool hidden = false;
};

int collapsedStyleRank(const std::string& st) {
    if (st == "double") return 8;
    if (st == "solid")  return 7;
    if (st == "dashed") return 6;
    if (st == "dotted") return 5;
    if (st == "ridge")  return 4;
    if (st == "outset") return 3;
    if (st == "groove") return 2;
    if (st == "inset")  return 1;
    return 0;
}

CollapsedEdge readCollapsedSide(const dom::Element* elem, int side, int specificity) {
    static const char* kWidthProps[4] = {"border-top-width", "border-right-width",
                                         "border-bottom-width", "border-left-width"};
    static const char* kStyleProps[4] = {"border-top-style", "border-right-style",
                                         "border-bottom-style", "border-left-style"};
    static const char* kColorProps[4] = {"border-top-color", "border-right-color",
                                         "border-bottom-color", "border-left-color"};
    CollapsedEdge e;
    e.specificity = specificity;
    if (!elem) return e;
    const auto& s = elem->computedStyle();
    auto stIt = s.find(kStyleProps[side]);
    if (stIt == s.end() || stIt->second.empty() || stIt->second == "none") return e;
    e.style = stIt->second;
    if (e.style == "hidden") {
        e.hidden = true;
        return e;
    }
    e.styleRank = collapsedStyleRank(e.style);
    if (e.styleRank == 0) return e;

    float wpx = 3.0f; // CSS medium default
    auto wIt = s.find(kWidthProps[side]);
    if (wIt != s.end() && !wIt->second.empty()) {
        const std::string& wv = wIt->second;
        if (wv == "thin") wpx = 1.0f;
        else if (wv == "medium") wpx = 3.0f;
        else if (wv == "thick") wpx = 5.0f;
        else wpx = styleLengthPx(s, kWidthProps[side]);
    }
    if (wpx <= 0.0f) {
        e.style = "none";
        e.styleRank = 0;
        return e;
    }
    e.width = wpx;
    e.color = cfromColor8({0, 0, 0, 255});
    auto cIt = s.find(kColorProps[side]);
    if (cIt == s.end() || cIt->second.empty() ||
        cIt->second == "currentcolor" || cIt->second == "currentColor") {
        auto fgIt = s.find("color");
        if (fgIt != s.end()) DrawTraversal::tryParseColor(fgIt->second, e.color);
    } else {
        DrawTraversal::tryParseColor(cIt->second, e.color);
    }
    return e;
}

// CSS 2.1 §17.6.2.1 border conflict resolution: true iff `cand` beats `cur`.
bool collapsedEdgeBeats(const CollapsedEdge& cand, const CollapsedEdge& cur) {
    if (cur.hidden) return false;
    if (cand.hidden) return true;
    if (cand.width <= 0.0f) return false;
    if (cur.width <= 0.0f) return true;
    if (std::abs(cand.width - cur.width) > 0.01f) return cand.width > cur.width;
    if (cand.styleRank != cur.styleRank) return cand.styleRank > cur.styleRank;
    if (cand.specificity != cur.specificity) return cand.specificity > cur.specificity;
    return false; // tie keeps earlier-submitted (top/left in LTR)
}

void mergeCollapsedEdge(CollapsedEdge& dst, const CollapsedEdge& cand) {
    if (collapsedEdgeBeats(cand, dst)) dst = cand;
}

size_t snapGridCoord(const std::vector<float>& coords, float v) {
    size_t best = 0;
    float bestDist = std::abs(coords[0] - v);
    for (size_t i = 1; i < coords.size(); ++i) {
        float d = std::abs(coords[i] - v);
        if (d < bestDist) { bestDist = d; best = i; }
    }
    return best;
}

} // namespace

void DrawTraversal::drawCollapsedTableBorders(dom::Element* table, float tableContentX, float tableContentY) {
    if (!table) return;
    struct PlacedBox {
        dom::Element* elem = nullptr;
        float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        int specificity = 0;
    };
    std::vector<PlacedBox> cells, rows, rowGroups, cols, colGroups;

    auto displayOf = [](const dom::Element* el) -> std::string {
        auto& cs = el->computedStyle();
        auto it = cs.find("display");
        return (it != cs.end()) ? it->second : std::string{};
    };

    auto collect = [&](auto&& self, dom::Element* parent, float ox, float oy) -> void {
        for (auto* child : parent->composedChildNodes()) {
            if (!child || child->nodeType() != dom::NodeType::Element) continue;
            auto* el = static_cast<dom::Element*>(child);
            const std::string d = displayOf(el);
            if (d == "none" || d == "table-caption") continue;
            if (d == "table" || d == "inline-table") continue; // nested table paints its own borders
            const auto& lb = el->layoutBox();
            float ex0 = ox + lb.contentRect.x - lb.padding.left - lb.border.left;
            float ey0 = oy + lb.contentRect.y - lb.padding.top - lb.border.top;
            float ex1 = ex0 + lb.fullWidth();
            float ey1 = ey0 + lb.fullHeight();
            float childOx = ox + lb.contentRect.x;
            float childOy = oy + lb.contentRect.y;

            if (d == "table-cell") {
                if (lb.fullWidth() > 0.0f && lb.fullHeight() > 0.0f)
                    cells.push_back({el, ex0, ey0, ex1, ey1, 6});
                continue; // do not descend into cell contents
            }
            if (d == "table-row") {
                if (lb.fullWidth() > 0.0f && lb.fullHeight() > 0.0f)
                    rows.push_back({el, ex0, ey0, ex1, ey1, 5});
                self(self, el, childOx, childOy);
            } else if (d == "table-row-group" || d == "table-header-group" || d == "table-footer-group") {
                if (lb.fullWidth() > 0.0f && lb.fullHeight() > 0.0f)
                    rowGroups.push_back({el, ex0, ey0, ex1, ey1, 4});
                self(self, el, childOx, childOy);
            } else if (d == "table-column") {
                if (lb.fullWidth() > 0.0f && lb.fullHeight() > 0.0f)
                    cols.push_back({el, ex0, ey0, ex1, ey1, 3});
            } else if (d == "table-column-group") {
                if (lb.fullWidth() > 0.0f && lb.fullHeight() > 0.0f)
                    colGroups.push_back({el, ex0, ey0, ex1, ey1, 2});
                self(self, el, childOx, childOy);
            }
        }
    };
    collect(collect, table, tableContentX, tableContentY);
    if (cells.empty()) return;

    std::vector<float> xs, ys;
    xs.reserve(cells.size() * 2);
    ys.reserve(cells.size() * 2);
    for (const auto& c : cells) {
        xs.push_back(c.x0); xs.push_back(c.x1);
        ys.push_back(c.y0); ys.push_back(c.y1);
    }
    auto dedup = [](std::vector<float>& v) {
        std::sort(v.begin(), v.end());
        std::vector<float> out;
        for (float val : v) {
            if (out.empty() || std::abs(val - out.back()) > 0.35f) out.push_back(val);
        }
        v.swap(out);
    };
    dedup(xs);
    dedup(ys);
    if (xs.size() < 2 || ys.size() < 2) return;
    const size_t nCols = xs.size() - 1;
    const size_t nRows = ys.size() - 1;

    std::vector<CollapsedEdge> hEdges((nRows + 1) * nCols);
    std::vector<CollapsedEdge> vEdges(nRows * (nCols + 1));
    auto hAt = [&](size_t r, size_t c) -> CollapsedEdge& { return hEdges[r * nCols + c]; };
    auto vAt = [&](size_t r, size_t c) -> CollapsedEdge& { return vEdges[r * (nCols + 1) + c]; };

    // Sort cells visually top-to-bottom, left-to-right so ties keep top/left cell.
    std::sort(cells.begin(), cells.end(), [](const PlacedBox& a, const PlacedBox& b) {
        if (std::abs(a.y0 - b.y0) > 0.35f) return a.y0 < b.y0;
        return a.x0 < b.x0;
    });

    auto applyBox = [&](const PlacedBox& pb) {
        size_t c0 = snapGridCoord(xs, pb.x0);
        size_t c1 = snapGridCoord(xs, pb.x1);
        size_t r0 = snapGridCoord(ys, pb.y0);
        size_t r1 = snapGridCoord(ys, pb.y1);
        if (c1 <= c0 || r1 <= r0) return;
        CollapsedEdge topE = readCollapsedSide(pb.elem, 0, pb.specificity);
        CollapsedEdge rightE = readCollapsedSide(pb.elem, 1, pb.specificity);
        CollapsedEdge botE = readCollapsedSide(pb.elem, 2, pb.specificity);
        CollapsedEdge leftE = readCollapsedSide(pb.elem, 3, pb.specificity);
        for (size_t c = c0; c < c1; ++c) {
            mergeCollapsedEdge(hAt(r0, c), topE);
            mergeCollapsedEdge(hAt(r1, c), botE);
        }
        for (size_t r = r0; r < r1; ++r) {
            mergeCollapsedEdge(vAt(r, c0), leftE);
            mergeCollapsedEdge(vAt(r, c1), rightE);
        }
    };

    for (const auto& c : cells) applyBox(c);
    for (const auto& r : rows) applyBox(r);
    for (const auto& rg : rowGroups) applyBox(rg);
    for (const auto& col : cols) applyBox(col);
    for (const auto& cg : colGroups) applyBox(cg);

    // Table outer border (specificity = 1).
    {
        CollapsedEdge tTop = readCollapsedSide(table, 0, 1);
        CollapsedEdge tRight = readCollapsedSide(table, 1, 1);
        CollapsedEdge tBot = readCollapsedSide(table, 2, 1);
        CollapsedEdge tLeft = readCollapsedSide(table, 3, 1);
        for (size_t c = 0; c < nCols; ++c) {
            mergeCollapsedEdge(hAt(0, c), tTop);
            mergeCollapsedEdge(hAt(nRows, c), tBot);
        }
        for (size_t r = 0; r < nRows; ++r) {
            mergeCollapsedEdge(vAt(r, 0), tLeft);
            mergeCollapsedEdge(vAt(r, nCols), tRight);
        }
    }

    struct SegDraw {
        bool horizontal;
        size_t r, c;
        CollapsedEdge edge;
    };
    std::vector<SegDraw> segs;
    segs.reserve(hEdges.size() + vEdges.size());
    for (size_t r = 0; r <= nRows; ++r) {
        for (size_t c = 0; c < nCols; ++c) {
            const auto& e = hAt(r, c);
            if (!e.hidden && e.width > 0.0f) segs.push_back({true, r, c, e});
        }
    }
    for (size_t r = 0; r < nRows; ++r) {
        for (size_t c = 0; c <= nCols; ++c) {
            const auto& e = vAt(r, c);
            if (!e.hidden && e.width > 0.0f) segs.push_back({false, r, c, e});
        }
    }
    // Paint lower-priority segments first so higher-priority borders cleanly
    // win corner and T-junction pixels.
    std::stable_sort(segs.begin(), segs.end(), [](const SegDraw& a, const SegDraw& b) {
        if (std::abs(a.edge.width - b.edge.width) > 0.01f) return a.edge.width < b.edge.width;
        if (a.edge.styleRank != b.edge.styleRank) return a.edge.styleRank < b.edge.styleRank;
        return a.edge.specificity < b.edge.specificity;
    });

    auto perpVert = [&](size_t r, size_t c) -> CollapsedEdge {
        CollapsedEdge best;
        if (r > 0) mergeCollapsedEdge(best, vAt(r - 1, c));
        if (r < nRows) mergeCollapsedEdge(best, vAt(r, c));
        return best;
    };
    auto perpHoriz = [&](size_t r, size_t c) -> CollapsedEdge {
        CollapsedEdge best;
        if (c > 0) mergeCollapsedEdge(best, hAt(r, c - 1));
        if (c < nCols) mergeCollapsedEdge(best, hAt(r, c));
        return best;
    };

    auto paintSeg = [&](const SegDraw& s) {
        const auto& e = s.edge;
        const float w0 = e.width;
        float sx = 0, sy = 0, sw = 0, sh = 0;
        if (s.horizontal) {
            CollapsedEdge pL = perpVert(s.r, s.c);
            CollapsedEdge pR = perpVert(s.r, s.c + 1);
            float extL = (pL.width > 0.0f && pL.style == "double" && collapsedEdgeBeats(pL, e))
                             ? -pL.width * 0.5f
                             : pL.width * 0.5f;
            float extR = (pR.width > 0.0f && pR.style == "double" && collapsedEdgeBeats(pR, e))
                             ? -pR.width * 0.5f
                             : pR.width * 0.5f;
            sx = xs[s.c] - extL;
            sw = (xs[s.c + 1] + extR) - sx;
            sy = ys[s.r] - w0 * 0.5f;
            sh = w0;
        } else {
            CollapsedEdge pT = perpHoriz(s.r, s.c);
            CollapsedEdge pB = perpHoriz(s.r + 1, s.c);
            float extT = (pT.width > 0.0f && pT.style == "double" && collapsedEdgeBeats(pT, e))
                             ? -pT.width * 0.5f
                             : pT.width * 0.5f;
            float extB = (pB.width > 0.0f && pB.style == "double" && collapsedEdgeBeats(pB, e))
                             ? -pB.width * 0.5f
                             : pB.width * 0.5f;
            sx = xs[s.c] - w0 * 0.5f;
            sw = w0;
            sy = ys[s.r] - extT;
            sh = (ys[s.r + 1] + extB) - sy;
        }
        if (sw <= 0.0f || sh <= 0.0f) return;

        if (e.style == "double" && w0 >= 3.0f) {
            float t = std::max(1.0f, std::floor(w0 / 3.0f));
            if (s.horizontal) {
                renderer_->fillRect(sx, sy, sw, t, e.color);
                renderer_->fillRect(sx, sy + sh - t, sw, t, e.color);
            } else {
                renderer_->fillRect(sx, sy, t, sh, e.color);
                renderer_->fillRect(sx + sw - t, sy, t, sh, e.color);
            }
            return;
        }
        if (e.style == "dashed" || e.style == "dotted") {
            float dashLen = (e.style == "dotted") ? std::max(1.0f, w0) : std::max(2.0f, w0 * 3.0f);
            float gapLen = (e.style == "dotted") ? std::max(1.0f, w0) : std::max(2.0f, w0 * 2.0f);
            float step = dashLen + gapLen;
            if (s.horizontal) {
                for (float p = sx; p < sx + sw; p += step) {
                    renderer_->fillRect(p, sy, std::min(dashLen, sx + sw - p), sh, e.color);
                }
            } else {
                for (float p = sy; p < sy + sh; p += step) {
                    renderer_->fillRect(sx, p, sw, std::min(dashLen, sy + sh - p), e.color);
                }
            }
            return;
        }
        renderer_->fillRect(sx, sy, sw, sh, e.color);
    };

    for (const auto& s : segs) paintSeg(s);
}

float DrawTraversal::fieldsetTopShift(dom::Element* elem, float x, float y,
                                      float* gapX0, float* gapX1) {
    if (!elem) return 0.0f;  // a pseudo-element is never a fieldset
    std::string tag = elem->tagName();
    if (tag != "fieldset" && tag != "FIELDSET") return 0.0f;
    for (auto* child : elem->composedChildNodes()) {
        if (!child || child->nodeType() != dom::NodeType::Element) continue;
        auto* le = static_cast<dom::Element*>(child);
        std::string t = le->tagName();
        if (t != "legend" && t != "LEGEND") continue;
        auto& cs = le->computedStyle();
        auto dIt = cs.find("display");
        if (dIt != cs.end() && dIt->second == "none") break;
        auto& box = elem->layoutBox();
        auto& lb = le->layoutBox();
        float contentX = x + box.border.left + box.padding.left;
        float contentY = y + box.border.top + box.padding.top;
        float lx = contentX + lb.contentRect.x - lb.padding.left - lb.border.left;
        float ly = contentY + lb.contentRect.y - lb.padding.top - lb.border.top;
        float centerY = ly + lb.fullHeight() * 0.5f;
        if (gapX0) *gapX0 = lx;
        if (gapX1) *gapX1 = lx + lb.fullWidth();
        return std::max(0.0f, (centerY - box.border.top * 0.5f) - y);
    }
    return 0.0f;
}

void DrawTraversal::drawBorders(const PaintBox& pb, float x, float y, float w, float h) {
    dom::Element* elem = pb.elem;  // null for a pseudo-element
    auto& box = pb.box;
    auto& style = pb.style;
    render::Radii radii = getRadii(style, w, h);
    bool rounded = !radii.isZero();

    // --- border-collapse: collapse painting ---------------------------------
    // Collapsed table borders are resolved and painted once at the <table>
    // level after cell backgrounds/content via drawCollapsedTableBorders().
    if (isPartOfCollapsedTable(elem) || isCollapsedTable(elem)) {
        return;
    }

    // CSS border-image: when border-image-source names a loaded image it
    // REPLACES the normal border painting for this element (Backgrounds-3
    // §6). Absent, `none`, or failed sources fall through to the normal
    // border paint below.
    if (drawBorderImage(pb, x, y, w, h)) return;

    // <fieldset>: the painted border box starts at the legend's vertical
    // center and the top border skips the legend's horizontal extent.
    fieldsetGapActive_ = false;
    {
        float gx0 = 0, gx1 = 0;
        float shift = fieldsetTopShift(elem, x, y, &gx0, &gx1);
        if (shift > 0 || gx1 > gx0) {
            y += shift;
            h -= shift;
            fieldsetGapX0_ = gx0;
            fieldsetGapX1_ = gx1;
            fieldsetGapActive_ = true;
        }
    }

    auto getBorderColor = [&](const char* prop) -> bromath::Color {
        bromath::Color c = cfromColor8({0, 0, 0, 255});
        auto it = style.find(prop);
        // border-*-color initial value is currentcolor: resolve against the
        // element's color (e.g. the UA hr rule tints its border via color).
        if (it == style.end() || it->second == "currentcolor" ||
            it->second == "currentColor") {
            auto cIt = style.find("color");
            if (cIt != style.end()) tryParseColor(cIt->second, c);
            return c;
        }
        tryParseColor(it->second, c);
        return c;
    };
    auto isBorderVisible = [&](const char* styleProp) -> bool {
        auto it = style.find(styleProp);
        return it == style.end() || it->second != "none";
    };
    auto getBorderStyle = [&](const char* styleProp) -> std::string {
        auto it = style.find(styleProp);
        if (it == style.end()) return "solid";
        return it->second;
    };
    const char* sideStyleProps[4] = {"border-top-style", "border-right-style",
                                     "border-bottom-style", "border-left-style"};
    bool anyNonSolid = false;
    for (int i = 0; i < 4; ++i) {
        std::string s = getBorderStyle(sideStyleProps[i]);
        if (s != "solid" && s != "none" && !s.empty()) { anyNonSolid = true; break; }
    }

    // When all four borders have the same color AND the same width, draw as a
    // single rounded/rect stroke.  If only some sides are present (or widths
    // differ), fall through to per-side drawing — otherwise the stroke would
    // paint phantom borders on the missing sides.
    bool allSameColor = true;
    bool allSameWidth = true;
    bool allFourVisible = true;
    bool anyVisible = false;
    bromath::Color firstColor = cfromColor8({0, 0, 0, 255});
    float firstWidth = 0.0f;
    float sides[] = {box.border.top, box.border.right, box.border.bottom, box.border.left};
    const char* colorProps[] = {"border-top-color", "border-right-color",
                                "border-bottom-color", "border-left-color"};
    const char* styleProps[] = {"border-top-style", "border-right-style",
                                "border-bottom-style", "border-left-style"};
    bool firstSet = false;
    for (int i = 0; i < 4; ++i) {
        bool visible = (sides[i] > 0 && isBorderVisible(styleProps[i]));
        if (!visible) { allFourVisible = false; continue; }
        auto c = getBorderColor(colorProps[i]);
        if (!firstSet) { firstColor = c; firstWidth = sides[i]; firstSet = true; }
        else {
            if (c.r != firstColor.r || c.g != firstColor.g ||
                c.b != firstColor.b || c.a != firstColor.a) {
                allSameColor = false;
            }
            if (std::abs(sides[i] - firstWidth) > 0.01f) allSameWidth = false;
        }
        anyVisible = true;
    }

    if (!anyVisible) return;

    if (rounded && allSameColor && allSameWidth && allFourVisible && !anyNonSolid &&
        !fieldsetGapActive_ && !hasCornerShape(style, radii)) {
        // Draw a single rounded rect outline. Inset by half the (averaged)
        // border width so the centerline of the stroke lies on the border box
        // edge, matching CSS border placement.
        float avgWidth = 0; int count = 0;
        for (float s : sides) { if (s > 0) { avgWidth += s; ++count; } }
        if (count > 0) avgWidth /= count;
        float half = avgWidth / 2;
        // Shrink each corner radius by half the border width so the stroke
        // centerline traces a path with the requested outer radius.
        render::Radii inner = radii;
        for (int i = 0; i < 4; ++i) {
            inner.x[i] = std::max(0.0f, radii.x[i] - half);
            inner.y[i] = std::max(0.0f, radii.y[i] - half);
        }
        renderer_->drawRoundRectRadii(x + half, y + half, w - avgWidth, h - avgWidth,
                                      inner, avgWidth, firstColor);
        return;
    }

    float L = box.border.left;
    float R = box.border.right;
    float T = box.border.top;
    float B = box.border.bottom;

    // Every other rounded border: the ring between the rounded border box and the
    // padding box, whose corners are rounded by what the sides leave of the radii
    // (so a side alone tapers off round its corners). `ringStyle` is the one style
    // all the sides have: solid and double follow any widths, dashed and dotted
    // run along the middle of an even border.
    std::string ringStyle;
    bool oneStyle = true;
    for (int i = 0; i < 4; ++i) {
        if (!(sides[i] > 0 && isBorderVisible(styleProps[i]))) continue;
        std::string s = getBorderStyle(styleProps[i]);
        if (s.empty()) s = "solid";
        if (ringStyle.empty()) ringStyle = std::move(s);
        else if (ringStyle != s) oneStyle = false;
    }
    const bool even = allSameWidth && allFourVisible;
    if (rounded && oneStyle && !fieldsetGapActive_ &&
        (ringStyle == "solid" || ringStyle == "double" ||
         (even && (ringStyle == "dashed" || ringStyle == "dotted")))) {
        for (int i = 0; i < 4; ++i)
            if (!isBorderVisible(styleProps[i])) (i == 0 ? T : i == 1 ? R : i == 2 ? B : L) = 0;

        // The box `part` of each side's width in from the border box.
        auto insetRadii = [&](float part) {
            const float dx[4] = {L, R, R, L}, dy[4] = {T, T, B, B};  // TL, TR, BR, BL
            render::Radii r;
            for (int i = 0; i < 4; ++i) {
                r.x[i] = std::max(0.0f, radii.x[i] - dx[i] * part);
                r.y[i] = std::max(0.0f, radii.y[i] - dy[i] * part);
            }
            return r;
        };
        auto contour = [&](float part) {
            const float cw = w - (L + R) * part, ch = h - (T + B) * part;
            if (cw <= 0 || ch <= 0) return std::string();
            return cornerShapePath(style, x + L * part, y + T * part, cw, ch, insetRadii(part));
        };
        const float half = firstWidth / 2;
        std::string path;
        std::vector<float> dash;
        render::StrokeStyle line;
        if (ringStyle == "solid") {
            if (!even || hasCornerShape(style, radii)) path = contour(0) + contour(1);
        } else if (ringStyle == "double") {
            path = contour(0) + contour(1.0f / 3) + contour(2.0f / 3) + contour(1);
        } else {
            // Whole periods round the ring: dashes of two widths and gaps of
            // about one, or round dots about two widths apart.
            const render::Radii mid = insetRadii(0.5f);
            float around = 2 * (w - firstWidth + h - firstWidth);
            for (int i = 0; i < 4; ++i) {
                const float a = mid.x[i], b = mid.y[i];
                around += 0.7853982f * (3 * (a + b) - std::sqrt((3 * a + b) * (a + 3 * b))) - (a + b);
            }
            const bool dots = ringStyle == "dotted";
            const float period = (dots ? 2.0f : 3.0f) * firstWidth;
            const float step = around / std::max(1.0f, std::round(around / period));
            path = contour(0.5f);
            dash = {dots ? 0.0f : 2 * firstWidth, dots ? step : std::max(0.0f, step - 2 * firstWidth)};
            line.width = firstWidth;
            line.cap = dots ? render::StrokeStyle::Cap::Round : render::StrokeStyle::Cap::Butt;
        }
        auto paintRing = [&](bromath::Color c) {
            if (path.empty()) {
                renderer_->drawRoundRectRadii(x + half, y + half, w - firstWidth, h - firstWidth,
                                              insetRadii(0.5f), firstWidth, c);
                return;
            }
            render::GradientPaint paint, none;
            paint.color = c;
            none.kind = render::GradientPaint::Kind::None;
            const bool stroked = !dash.empty();
            renderer_->drawSvgPath(path, render::PathFillRule::EvenOdd, stroked ? none : paint, {},
                                   stroked ? paint : none, {}, line, dash);
        };
        if (allSameColor) { paintRing(firstColor); return; }

        // Sides of several colours: the ring once for each, clipped to that
        // side's outer-corner→inner-corner wedge, so that the corners split
        // along the diagonal (a CSS loading spinner).
        float ox0 = x,         oy0 = y;
        float ox1 = x + w,     oy1 = y + h;

        // How far each side's wedge reaches INWARD along the two corner split
        // lines, as a multiple of the border width. A square box needs exactly
        // 1 — the wedge is then the familiar outer-corner→inner-corner
        // trapezoid. A rounded corner needs more: its split line stays inside
        // the corner's rx×ry box for `min(rx/w, ry/w)` widths, and everything
        // the side owns of that arc lies along it. Clipping to the flat
        // trapezoid instead is what turned a spinner into four disconnected
        // chords with the corners missing — the arcs sweep a full radius deep
        // while the trapezoid is only one border-width tall.
        //
        // Never past where the two split lines cross, or the quad folds into a
        // bowtie and the clip means nothing. On a circle the crossing IS the
        // centre and the wedge is the exact quadrant, which is the whole point.
        // depth = the side's own width (how far in the split line travels per
        // unit); along = the adjacent side's width (how far sideways): where that
        // side has none, all of the corner is this side's. Radii are given along
        // the side first, then into the box.
        auto wedgeK = [](float alongRA, float depthRA, float alongA,
                         float alongRB, float depthRB, float alongB,
                         float depth, float extent) {
            if (depth <= 0.0f) return 1.0f;
            auto exitAt = [depth](float alongR, float depthR, float alongW) {
                return alongW > 0.0f ? std::min(alongR / alongW, depthR / depth) : depthR / depth;
            };
            float needed = std::max({1.0f, exitAt(alongRA, depthRA, alongA), exitAt(alongRB, depthRB, alongB)});
            return alongA + alongB > 0.0f ? std::min(extent / (alongA + alongB), needed) : needed;
        };
        // radii index order is TL, TR, BR, BL.
        float kT = wedgeK(radii.x[0], radii.y[0], L, radii.x[1], radii.y[1], R, T, w);
        float kR = wedgeK(radii.y[1], radii.x[1], T, radii.y[2], radii.x[2], B, R, h);
        float kB = wedgeK(radii.x[3], radii.y[3], L, radii.x[2], radii.y[2], R, B, w);
        float kL = wedgeK(radii.y[0], radii.x[0], T, radii.y[3], radii.x[3], B, L, h);

        struct Wedge { const char* colorProp; float width; render::PointF p[4]; };
        Wedge wedges[4] = {
            {"border-top-color", T, {{ox0, oy0}, {ox1, oy0},
                                     {ox1 - R * kT, oy0 + T * kT},
                                     {ox0 + L * kT, oy0 + T * kT}}},
            {"border-right-color", R, {{ox1, oy0}, {ox1, oy1},
                                     {ox1 - R * kR, oy1 - B * kR},
                                     {ox1 - R * kR, oy0 + T * kR}}},
            {"border-bottom-color", B, {{ox1, oy1}, {ox0, oy1},
                                     {ox0 + L * kB, oy1 - B * kB},
                                     {ox1 - R * kB, oy1 - B * kB}}},
            {"border-left-color", L, {{ox0, oy1}, {ox0, oy0},
                                     {ox0 + L * kL, oy0 + T * kL},
                                     {ox0 + L * kL, oy1 - B * kL}}},
        };
        for (auto& wd : wedges) {
            if (wd.width <= 0) continue;
            renderer_->save();
            renderer_->setClipPolygon(std::span<const render::PointF>(wd.p, 4));
            paintRing(getBorderColor(wd.colorProp));
            renderer_->restore();
        }
        return;
    }

    // Uniform non-rounded borders (all four sides same color, same width):
    // emit axis-aligned rects to match prior antialiasing exactly. Trapezoid
    // edges along the corner diagonals would otherwise produce subtle AA
    // seams across the table/box-grid corpus.
    if (!rounded && allSameColor && allSameWidth && allFourVisible && !anyNonSolid &&
        !fieldsetGapActive_) {
        if (T > 0) renderer_->fillRect(x, y, w, T, firstColor);
        if (B > 0) renderer_->fillRect(x, y + h - B, w, B, firstColor);
        if (L > 0) renderer_->fillRect(x, y + T, L, h - T - B, firstColor);
        if (R > 0) renderer_->fillRect(x + w - R, y + T, R, h - T - B, firstColor);
        return;
    }

    // General case: draw each border as a trapezoid quad spanning from the two
    // outer corners of the border-box edge to the corresponding two inner
    // corners (i.e., padding-box corners). This matches CSS spec: when
    // adjacent sides have different colors/widths the seam runs diagonally
    // from outer corner to inner corner. With width/height collapsed to 0
    // (the classic CSS triangle trick) this yields the expected triangles.
    float ox0 = x,       oy0 = y;
    float ox1 = x + w,   oy1 = y + h;
    float ix0 = x + L,   iy0 = y + T;
    float ix1 = x + w - R, iy1 = y + h - B;

    // For non-solid styles we draw axis-aligned stamps along the side's
    // bounding rect (between outer and inner edges). Side index: 0=top,
    // 1=right, 2=bottom, 3=left. The trapezoid corners are still passed for
    // the solid path. Adjacent sides will overlap on the diagonal, but for
    // matching colors/widths this is invisible; for the styles tested in
    // conformance (uniform per-side style) this produces correct dashes/
    // dots/doubles.
    auto drawSide = [&](const char* colorProp, const char* styleProp,
                        int sideIndex, float w0,
                        render::PointF p0, render::PointF p1,
                        render::PointF p2, render::PointF p3) {
        if (w0 <= 0 || !isBorderVisible(styleProp)) return;
        auto c = getBorderColor(colorProp);
        std::string st = getBorderStyle(styleProp);

        // Axis-aligned stamp rect for this side (outer extent).
        float sx, sy, sw, sh;
        bool horizontal = (sideIndex == 0 || sideIndex == 2);
        if (sideIndex == 0)      { sx = x;          sy = y;          sw = w;  sh = w0; }
        else if (sideIndex == 2) { sx = x;          sy = y + h - w0; sw = w;  sh = w0; }
        else if (sideIndex == 3) { sx = x;          sy = y;          sw = w0; sh = h;  }
        else                     { sx = x + w - w0; sy = y;          sw = w0; sh = h;  }

        // Fill helper that skips the fieldset legend gap on the top side.
        auto stampRect = [&](float rx, float ry, float rw, float rh,
                             bromath::Color cc) {
            if (sideIndex == 0 && fieldsetGapActive_) {
                float gx0 = std::max(rx, fieldsetGapX0_);
                float gx1 = std::min(rx + rw, fieldsetGapX1_);
                if (gx1 > gx0) {
                    if (gx0 > rx) renderer_->fillRect(rx, ry, gx0 - rx, rh, cc);
                    if (rx + rw > gx1)
                        renderer_->fillRect(gx1, ry, rx + rw - gx1, rh, cc);
                    return;
                }
            }
            renderer_->fillRect(rx, ry, rw, rh, cc);
        };

        if (st == "solid" || st.empty()) {
            if (sideIndex == 0 && fieldsetGapActive_) {
                stampRect(sx, sy, sw, sh, c);
                return;
            }
            render::PointF pts[4] = {p0, p1, p2, p3};
            renderer_->drawPolygon(std::span<const render::PointF>(pts, 4),
                                   c, cfromColor8({0, 0, 0, 0}), 0.0f);
            return;
        }

        // 3D shaded styles. WebKit/Blink shading: the "dark" variant scales
        // the sRGB-encoded channels by ~2/3 (Color values here are linear, so
        // encode/scale/decode). inset: top/left dark, bottom/right base;
        // outset is the inverse. groove carves (outer half inset-shaded,
        // inner half outset-shaded); ridge embosses (the inverse).
        if (st == "groove" || st == "ridge" || st == "inset" || st == "outset") {
            auto darken = [](bromath::Color cc) {
                cc.r = bromath::csrgbToLinear(bromath::clinearToSrgb(cc.r) * 2.0f / 3.0f);
                cc.g = bromath::csrgbToLinear(bromath::clinearToSrgb(cc.g) * 2.0f / 3.0f);
                cc.b = bromath::csrgbToLinear(bromath::clinearToSrgb(cc.b) * 2.0f / 3.0f);
                return cc;
            };
            bool topLeft = (sideIndex == 0 || sideIndex == 3);
            if (st == "inset" || st == "outset") {
                bool dark = (topLeft == (st == "inset"));
                stampRect(sx, sy, sw, sh, dark ? darken(c) : c);
                return;
            }
            bool outerDark = (topLeft == (st == "groove"));
            bromath::Color oc = outerDark ? darken(c) : c;
            bromath::Color ic = outerDark ? c : darken(c);
            float t = w0 * 0.5f;
            switch (sideIndex) {
            case 0: stampRect(sx, sy, sw, t, oc);
                    stampRect(sx, sy + t, sw, sh - t, ic); break;
            case 2: stampRect(sx, sy + sh - t, sw, t, oc);
                    stampRect(sx, sy, sw, sh - t, ic); break;
            case 3: stampRect(sx, sy, t, sh, oc);
                    stampRect(sx + t, sy, sw - t, sh, ic); break;
            default: stampRect(sx + sw - t, sy, t, sh, oc);
                     stampRect(sx, sy, sw - t, sh, ic); break;
            }
            return;
        }

        if (st == "double") {
            // Two strokes each ~floor(width/3), separated by a gap.
            float t = std::max(1.0f, std::floor(w0 / 3.0f));
            if (horizontal) {
                renderer_->fillRect(sx, sy, sw, t, c);
                renderer_->fillRect(sx, sy + sh - t, sw, t, c);
            } else {
                renderer_->fillRect(sx, sy, t, sh, c);
                renderer_->fillRect(sx + sw - t, sy, t, sh, c);
            }
            return;
        }

        if (st == "dashed" || st == "dotted") {
            // Chromium dashed: stamp = 2*w, period = 3*w. Dotted: round dot,
            // diameter = w, period = 2*w. Center the row of stamps.
            float length = horizontal ? sw : sh;
            if (length <= 0) return;
            bool dotted = (st == "dotted");
            float stamp = dotted ? w0 : 2.0f * w0;
            float period = dotted ? 2.0f * w0 : 3.0f * w0;
            int count = std::max(1, (int)std::round((length + (period - stamp)) / period));
            float totalStamps = count * stamp + (count - 1) * (period - stamp);
            float startOffset = (length - totalStamps) * 0.5f;
            for (int i = 0; i < count; ++i) {
                float off = startOffset + i * period;
                if (dotted) {
                    float cx, cy;
                    if (horizontal) { cx = sx + off + stamp * 0.5f; cy = sy + sh * 0.5f; }
                    else            { cx = sx + sw * 0.5f;          cy = sy + off + stamp * 0.5f; }
                    renderer_->drawCircle(cx, cy, w0 * 0.5f, c, cfromColor8({0, 0, 0, 0}), 0.0f);
                } else {
                    if (horizontal) renderer_->fillRect(sx + off, sy, stamp, sh, c);
                    else            renderer_->fillRect(sx, sy + off, sw, stamp, c);
                }
            }
            return;
        }

        // Unknown style — fall back to solid trapezoid.
        render::PointF pts[4] = {p0, p1, p2, p3};
        renderer_->drawPolygon(std::span<const render::PointF>(pts, 4),
                               c, cfromColor8({0, 0, 0, 0}), 0.0f);
    };

    // Top: outer TL, outer TR, inner TR, inner TL
    drawSide("border-top-color", "border-top-style", 0, T,
             {ox0, oy0}, {ox1, oy0}, {ix1, iy0}, {ix0, iy0});
    // Right: outer TR, outer BR, inner BR, inner TR
    drawSide("border-right-color", "border-right-style", 1, R,
             {ox1, oy0}, {ox1, oy1}, {ix1, iy1}, {ix1, iy0});
    // Bottom: outer BR, outer BL, inner BL, inner BR
    drawSide("border-bottom-color", "border-bottom-style", 2, B,
             {ox1, oy1}, {ox0, oy1}, {ix0, iy1}, {ix1, iy1});
    // Left: outer BL, outer TL, inner TL, inner BL
    drawSide("border-left-color", "border-left-style", 3, L,
             {ox0, oy1}, {ox0, oy0}, {ix0, iy0}, {ix0, iy1});
    fieldsetGapActive_ = false;
}

} // namespace bro::layout
