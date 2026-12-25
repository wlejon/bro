#include "engine/inspector_highlight.h"
#include "dom/element.h"
#include "dom/element_geometry.h"
#include "layout/grid_used.h"
#include "render/renderer.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace bro::engine {

using bromath::cfromColor8;

namespace {

using bromath::Color;

// Devtools-style colors. Margin/padding/content rings are translucent so
// stacked layers visibly mix where they overlap.
const Color kMarginColor = cfromColor8({246, 178, 107, 110});
const Color kBorderColor = cfromColor8({255, 229, 153, 140});
const Color kPaddingColor = cfromColor8({147, 196, 125, 130});
const Color kContentColor = cfromColor8({111, 168, 220, 130});
const Color kOutlineColor = cfromColor8({0, 200, 255, 230});
const Color kGuideColor = cfromColor8({0, 200, 255, 90});  // viewport guides
const Color kLabelBg = cfromColor8({28, 28, 32, 235});
const Color kLabelFg = cfromColor8({255, 255, 255, 255});
const Color kLabelTagFg = cfromColor8({108, 158, 248, 255});
const Color kLabelDimFg = cfromColor8({200, 200, 200, 255});
const Color kEdgeNumFg = cfromColor8({30, 30, 30, 235});

constexpr float kLabelFontSize = 11.0f;
constexpr float kEdgeFontSize  = 10.0f;

std::string formatPx(float v) {
    char buf[32];
    // CSS-style: drop trailing zeros, no decimal for whole pixels.
    float rounded = std::round(v * 10.0f) / 10.0f;
    if (rounded == std::round(rounded)) {
        std::snprintf(buf, sizeof(buf), "%d", static_cast<int>(rounded));
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f", rounded);
    }
    return std::string(buf);
}

// Fill an outer rect minus an inner rect — the four-strip "donut" that gives
// devtools box-model overlays their layered look. Caller passes outer/inner
// rects in the same coordinate space.
void drawDonut(render::Renderer* r,
               float ox, float oy, float ow, float oh,
               float ix, float iy, float iw, float ih,
               Color c) {
    if (ow <= 0 || oh <= 0) return;
    // top strip
    if (iy > oy)         r->fillRect(ox, oy, ow, iy - oy, c);
    // bottom strip
    if (iy + ih < oy + oh)
                         r->fillRect(ox, iy + ih, ow, (oy + oh) - (iy + ih), c);
    // left strip (between inner top and bottom only)
    if (ix > ox)         r->fillRect(ox, iy, ix - ox, ih, c);
    // right strip
    if (ix + iw < ox + ow)
                         r->fillRect(ix + iw, iy, (ox + ow) - (ix + iw), ih, c);
}

} // namespace

void drawInspectorHighlight(render::Renderer* renderer, dom::Element* el,
                            float scrollY, int insetLeft, int insetTop,
                            int viewportW, int viewportH) {
    if (!renderer || !el) return;
    const auto& box = el->layoutBox();
    if (box.contentRect.width <= 0 && box.contentRect.height <= 0) return;

    // Absolute (pre-inset) content-box origin, correctly accounting for any
    // CSS transform (e.g. translateX/Y) on el or its ancestors — plain
    // layoutBox() coordinates are pre-transform, since transform is applied
    // only at paint time in draw_traversal.cpp.
    dom::AbsolutePoint origin = dom::absoluteContentOrigin(el);

    // Translate into the same coordinate system the app draw pass uses:
    // (insetLeft, insetTop) translation, minus the document scroll.
    float cx = origin.x + static_cast<float>(insetLeft);
    float cy = origin.y + static_cast<float>(insetTop) - scrollY;
    float cw = box.contentRect.width;
    float ch = box.contentRect.height;

    float pX = cx - box.padding.left;
    float pY = cy - box.padding.top;
    float pW = cw + box.padding.left + box.padding.right;
    float pH = ch + box.padding.top + box.padding.bottom;

    float bX = pX - box.border.left;
    float bY = pY - box.border.top;
    float bW = pW + box.border.left + box.border.right;
    float bH = pH + box.border.top + box.border.bottom;

    float mX = bX - box.margin.left;
    float mY = bY - box.margin.top;
    float mW = bW + box.margin.left + box.margin.right;
    float mH = bH + box.margin.top + box.margin.bottom;

    // Margin (outermost) → border → padding rings, content fill in the middle.
    drawDonut(renderer, mX, mY, mW, mH, bX, bY, bW, bH, kMarginColor);
    drawDonut(renderer, bX, bY, bW, bH, pX, pY, pW, pH, kBorderColor);
    drawDonut(renderer, pX, pY, pW, pH, cx, cy, cw, ch, kPaddingColor);
    renderer->fillRect(cx, cy, cw, ch, kContentColor);

    // Crisp 1px outline on the border rect makes the selected element easy
    // to track on light backgrounds where the translucent fills wash out.
    renderer->drawRect(bX, bY, bW, bH, kOutlineColor);

    // Viewport guide lines from each border-rect edge to the viewport edges.
    // 1-pixel translucent cyan, plus the same color stroked across the rect
    // edges themselves — gives a visual anchor without being noisy.
    if (viewportW > 0 && viewportH > 0) {
        float vRight  = static_cast<float>(insetLeft + viewportW);
        float vBottom = static_cast<float>(insetTop + viewportH);
        float vLeft   = static_cast<float>(insetLeft);
        float vTop    = static_cast<float>(insetTop);
        // Vertical guides at left/right edges of the border rect.
        renderer->drawLine(bX,        vTop,    bX,        vBottom, kGuideColor, 1.0f);
        renderer->drawLine(bX + bW,   vTop,    bX + bW,   vBottom, kGuideColor, 1.0f);
        // Horizontal guides at top/bottom edges.
        renderer->drawLine(vLeft, bY,      vRight, bY,        kGuideColor, 1.0f);
        renderer->drawLine(vLeft, bY + bH, vRight, bY + bH,   kGuideColor, 1.0f);
    }

    // Numeric edge labels for margin and padding sides — only drawn when the
    // strip is fat enough to actually fit the digits without overflowing into
    // the next ring.
    render::FontRef edgeFont{std::string_view{"Consolas"}, kEdgeFontSize, 400, false};
    auto strLabel = [&](float x, float y, const std::string& s, bromath::Color c) {
        renderer->drawText(s, x, y, edgeFont, c);
    };
    auto edgeLabel = [&](float v, float cx_, float cy_, float minDim) {
        if (v <= 0.5f) return;
        std::string s = formatPx(v);
        auto m = renderer->measureText(s, edgeFont);
        if (m.width + 4 > minDim) return; // doesn't fit
        // Faint white pill behind the digits so the value reads against any
        // background, then the dark digits on top.
        renderer->fillRect(cx_ - m.width * 0.5f - 2.0f,
                           cy_ - m.height * 0.5f - 1.0f,
                           m.width + 4.0f, m.height + 2.0f,
                           cfromColor8({255, 255, 255, 220}));
        strLabel(cx_ - m.width * 0.5f, cy_ + m.ascent * 0.5f, s, kEdgeNumFg);
    };
    // Margin strips (between border rect and margin rect).
    edgeLabel(box.margin.top,    bX + bW * 0.5f, mY + box.margin.top * 0.5f, bW);
    edgeLabel(box.margin.bottom, bX + bW * 0.5f,
              bY + bH + box.margin.bottom * 0.5f, bW);
    edgeLabel(box.margin.left,   mX + box.margin.left * 0.5f, bY + bH * 0.5f,
              bH);
    edgeLabel(box.margin.right,
              bX + bW + box.margin.right * 0.5f, bY + bH * 0.5f, bH);
    // Padding strips (between content rect and padding rect, inside the border).
    edgeLabel(box.padding.top,    cx + cw * 0.5f, pY + box.padding.top * 0.5f, cw);
    edgeLabel(box.padding.bottom, cx + cw * 0.5f,
              cy + ch + box.padding.bottom * 0.5f, cw);
    edgeLabel(box.padding.left,   pX + box.padding.left * 0.5f, cy + ch * 0.5f,
              ch);
    edgeLabel(box.padding.right,
              cx + cw + box.padding.right * 0.5f, cy + ch * 0.5f, ch);

    // Header label: <tag.classes#id>  W × H px. Anchored above the border
    // rect when there's room, otherwise below it.
    render::FontRef labelFont{std::string_view{"Consolas"}, kLabelFontSize, 600, false};
    std::string tag = el->tagName();
    for (auto& c : tag) c = static_cast<char>(std::tolower(c));
    std::string idAttr = el->getAttribute("id");
    std::string cls = el->getAttribute("class");
    std::string tagText = tag;
    if (!idAttr.empty()) tagText += "#" + idAttr;
    if (!cls.empty()) {
        // Show only the first class to keep the label compact.
        size_t sp = cls.find(' ');
        std::string firstCls = sp == std::string::npos ? cls : cls.substr(0, sp);
        tagText += "." + firstCls;
    }
    std::string dimText = "  " + formatPx(box.contentRect.width) + " \xC3\x97 "
                          + formatPx(box.contentRect.height);
    auto tagM = renderer->measureText(tagText, labelFont);
    auto dimM = renderer->measureText(dimText, labelFont);
    float labelW = tagM.width + dimM.width + 14.0f;
    float labelH = std::max(tagM.height, dimM.height) + 6.0f;
    float labelX = bX;
    float labelY = bY - labelH - 2.0f;
    if (labelY < static_cast<float>(insetTop)) {
        labelY = bY + bH + 2.0f;       // not enough room above; place below
    }
    if (labelX + labelW > static_cast<float>(insetLeft + std::max(viewportW, 1))) {
        labelX = static_cast<float>(insetLeft + std::max(viewportW, 1)) - labelW;
    }
    if (labelX < static_cast<float>(insetLeft)) {
        labelX = static_cast<float>(insetLeft);
    }
    renderer->fillRect(labelX, labelY, labelW, labelH, kLabelBg);
    float textY = labelY + labelH * 0.5f + tagM.ascent * 0.5f - 1.0f;
    renderer->drawText(tagText, labelX + 7.0f, textY, labelFont, kLabelTagFg);
    renderer->drawText(dimText, labelX + 7.0f + tagM.width, textY,
                       labelFont, kLabelDimFg);
}

void drawLayoutOverlay(render::Renderer* renderer, dom::Element* el, float scrollY) {
    if (!renderer || !el) return;
    const Color line = cfromColor8({155, 89, 255, 230}), gap = cfromColor8({155, 89, 255, 60});
    const auto& box = el->layoutBox();
    const dom::AbsolutePoint origin = dom::absoluteContentOrigin(el);
    const float x0 = origin.x, y0 = origin.y - scrollY;
    if (!box.grid) {
        renderer->drawRect(x0, y0, box.contentRect.width, box.contentRect.height, line);
        for (dom::Element* child : el->children()) {
            const auto& c = child->layoutBox();
            const float w = c.contentRect.width + c.padding.left + c.padding.right + c.border.left + c.border.right;
            const float h = c.contentRect.height + c.padding.top + c.padding.bottom + c.border.top + c.border.bottom;
            if (w <= 0 || h <= 0) continue;
            const dom::AbsolutePoint at = dom::absoluteContentOrigin(child);
            renderer->drawRect(at.x - c.padding.left - c.border.left,
                               at.y - scrollY - c.padding.top - c.border.top, w, h, line);
        }
        return;
    }

    // Where each track is, from the content box's left or top edge.
    struct Track { float from, to; };
    const auto tracksOf = [](const htmlayout::layout::GridUsedAxis& axis, bool mirrored, float width) {
        std::vector<Track> tracks;
        for (size_t i = 0; i < std::min(axis.sizes.size(), axis.starts.size()); ++i) {
            const float from = axis.starts[i], to = from + axis.sizes[i];
            tracks.push_back(mirrored ? Track{width - to, width - from} : Track{from, to});
        }
        return tracks;
    };
    const std::vector<Track> columns = tracksOf(box.grid->columns, box.grid->rtl, box.contentRect.width);
    const std::vector<Track> rows = tracksOf(box.grid->rows, false, 0);
    if (columns.empty() || rows.empty()) return;
    float left = columns[0].from, right = columns[0].to, top = rows[0].from, bottom = rows[0].to;
    for (const Track& t : columns) left = std::min(left, t.from), right = std::max(right, t.to);
    for (const Track& t : rows) top = std::min(top, t.from), bottom = std::max(bottom, t.to);

    const render::FontRef font{std::string_view{"Consolas"}, kEdgeFontSize, 600, false};
    // Line `i` of an axis by its CSS number, on a pill at (x, y).
    const auto number = [&](const htmlayout::layout::GridUsedAxis& axis, size_t i, float x, float y) {
        const int n = static_cast<int>(i) - axis.explicitStart + 1;
        if (n < 1) return;  // before the template: it has no number of its own
        const std::string text = std::to_string(n);
        const auto m = renderer->measureText(text, font);
        renderer->fillRect(x - m.width * 0.5f - 2.0f, y - m.height * 0.5f - 1.0f, m.width + 4.0f, m.height + 2.0f, line);
        renderer->drawText(text, x - m.width * 0.5f, y + m.ascent * 0.5f, font, kLabelFg);
    };
    for (size_t i = 0; i < columns.size(); ++i) {
        for (const float x : {columns[i].from, columns[i].to})
            renderer->drawLine(x0 + x, y0 + top, x0 + x, y0 + bottom, line, 1.0f);
        if (i + 1 < columns.size()) {
            const float a = std::min(columns[i].to, columns[i + 1].to), b = std::max(columns[i].from, columns[i + 1].from);
            if (b > a) renderer->fillRect(x0 + a, y0 + top, b - a, bottom - top, gap);
        }
    }
    for (size_t i = 0; i < rows.size(); ++i) {
        for (const float y : {rows[i].from, rows[i].to})
            renderer->drawLine(x0 + left, y0 + y, x0 + right, y0 + y, line, 1.0f);
        if (i + 1 < rows.size() && rows[i + 1].from > rows[i].to)
            renderer->fillRect(x0 + left, y0 + rows[i].to, right - left, rows[i + 1].from - rows[i].to, gap);
    }
    const bool rtl = box.grid->rtl;
    for (size_t i = 0; i < columns.size(); ++i) number(box.grid->columns, i, x0 + (rtl ? columns[i].to : columns[i].from), y0 + top);
    number(box.grid->columns, columns.size(), x0 + (rtl ? columns.back().from : columns.back().to), y0 + top);
    for (size_t i = 0; i < rows.size(); ++i) number(box.grid->rows, i, x0 + left, y0 + rows[i].from);
    number(box.grid->rows, rows.size(), x0 + left, y0 + rows.back().to);
}

} // namespace bro::engine
