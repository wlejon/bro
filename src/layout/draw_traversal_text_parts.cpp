// What goes along a run of text glyph by glyph (the gaps an underline leaves
// for descenders, emphasis marks), and the styles and boxes of ::first-letter
// and ::first-line.

#include "layout/draw_traversal_internal.h"
#include "gfx/geometry.h"
#include "gfx/path.h"
#include "layout/text_breaks.h"
#include "layout/text_parts.h"
#include "render/shaped_run.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace bro::layout {
namespace {

const std::string& styleOf(const htmlayout::css::ComputedStyle& s, const char* prop) {
    static const std::string none;
    const auto it = s.find(prop);
    return it == s.end() ? none : it->second;
}

// The nearest element from `from` up that has a style for `part`.
dom::Element* partHolder(dom::Element* from, int part) {
    for (dom::Element* e = from; e; e = e->parentElement())
        if (e->partStyle(part)) return e;
    return nullptr;
}

// The mark text-emphasis-style names, empty for none.
std::string emphasisMark(const std::string& v) {
    if (v.empty() || v == "none") return {};
    if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front())
        return v.substr(1, v.size() - 2);
    const bool open = v.find("open") != std::string::npos;
    if (v.find("double-circle") != std::string::npos) return open ? "\xE2\x97\x8E" : "\xE2\x97\x89";
    if (v.find("dot") != std::string::npos) return open ? "\xE2\x97\xA6" : "\xE2\x80\xA2";
    if (v.find("triangle") != std::string::npos) return open ? "\xE2\x96\xB3" : "\xE2\x96\xB2";
    if (v.find("sesame") != std::string::npos) return open ? "\xEF\xB9\x86" : "\xEF\xB9\x85";
    return open ? "\xE2\x97\x8B" : "\xE2\x97\x8F";
}

bool holdsIdeograph(std::string_view text) {
    for (size_t i = 0; i < text.size();)
        if (htmlayout::layout::isIdeographic(htmlayout::layout::nextCodePoint(text, i))) return true;
    return false;
}

// The extent in x of the part of segment a-b inside [top, bottom].
void crossing(gfx::Point a, gfx::Point b, float top, float bottom, float& lo, float& hi) {
    if (a.y > b.y) std::swap(a, b);
    if (b.y < top || a.y > bottom) return;
    float x0 = a.x, x1 = b.x;
    const float dy = b.y - a.y;
    if (dy > 1e-6f) {
        const float slope = (b.x - a.x) / dy;
        if (a.y < top) x0 = a.x + slope * (top - a.y);
        if (b.y > bottom) x1 = a.x + slope * (bottom - a.y);
    }
    lo = std::min({lo, x0, x1});
    hi = std::max({hi, x0, x1});
}

}  // namespace

std::vector<std::pair<float, float>> DrawTraversal::inkGaps(const DecoratedText& text, float x,
                                                            float baseline, float top, float bottom,
                                                            float pad, bool all) {
    std::vector<std::pair<float, float>> gaps;
    // Ideographs sit on the line rather than cross it: `auto` runs past them.
    if (text.text.empty() || (!all && holdsIdeograph(text.text))) return gaps;
    const render::ShapedRun* run =
        renderer_->shapeText(text.text, text.font, text.letterSpacing != 0.0f);
    if (!run) return gaps;
    top -= baseline;
    bottom -= baseline;
    const gfx::Rect& ink = run->bounds();
    if (ink.bottom <= top || ink.top >= bottom) return gaps;
    for (const auto& glyph : run->clusterOutlines({text.letterSpacing, text.wordSpacing})) {
        if (glyph.path.verbs().empty()) continue;
        const gfx::Rect box = glyph.path.controlBounds();
        if (box.bottom <= top || box.top >= bottom) continue;
        float lo = INFINITY, hi = -INFINITY;
        for (const auto& line : gfx::flatten(glyph.path, gfx::Matrix{}, 0.25f)) {
            for (size_t k = 1; k < line.points.size(); ++k)
                crossing(line.points[k - 1], line.points[k], top, bottom, lo, hi);
            if (line.points.size() > 2)
                crossing(line.points.back(), line.points.front(), top, bottom, lo, hi);
        }
        if (lo > hi) continue;
        gaps.emplace_back(x + glyph.x + lo - pad, x + glyph.x + hi + pad);
    }
    std::sort(gaps.begin(), gaps.end());
    size_t kept = 0;
    for (const auto& g : gaps) {
        if (kept > 0 && g.first <= gaps[kept - 1].second)
            gaps[kept - 1].second = std::max(gaps[kept - 1].second, g.second);
        else
            gaps[kept++] = g;
    }
    gaps.resize(kept);
    return gaps;
}

void DrawTraversal::drawEmphasis(const htmlayout::css::ComputedStyle& style, const DecoratedText& text,
                                 float x, float baseline, float ascent, float descent,
                                 bromath::Color ink) {
    const auto it = style.find("text-emphasis-style");
    if (it == style.end() || it->second.empty() || it->second == "none") return;
    const std::string mark = emphasisMark(it->second);
    if (mark.empty()) return;

    const std::string& c = styleOf(style, "text-emphasis-color");
    if (!maskText_ && !c.empty() && c != "currentcolor" && c != "currentColor") tryParseColor(c, ink);
    const bool under = styleOf(style, "text-emphasis-position").find("under") != std::string::npos;

    // The clusters are taken before the mark is measured: shaping it may drop
    // the run they come from.
    std::vector<render::ShapedRun::ClusterInfo> clusters;
    if (const render::ShapedRun* run =
            renderer_->shapeText(text.text, text.font, text.letterSpacing != 0.0f))
        clusters = run->clusterList({text.letterSpacing, text.wordSpacing});
    render::FontRef font = text.font;
    font.size *= 0.5f;
    font.features = {};
    const auto m = renderer_->measureText(mark, font);
    const float y = under ? baseline + descent + m.ascent : baseline - ascent - m.descent;
    for (const auto& cluster : clusters) {
        size_t at = cluster.byteStart;
        if (at >= text.text.size()) continue;
        const uint32_t cp = htmlayout::layout::nextCodePoint(text.text, at);
        if (cp <= ' ' || cp == 0xA0 || cp == 0x3000 || cp == htmlayout::layout::kSoftHyphen ||
            cp == htmlayout::layout::kZeroWidthSpace || htmlayout::layout::isPunctuation(cp))
            continue;
        const float middle = x + cluster.x + (cluster.advance - text.letterSpacing) * 0.5f;
        renderer_->drawText(mark, middle - m.width * 0.5f, y, font, ink);
    }
}

htmlayout::css::ComputedStyle DrawTraversal::partTextStyle(const htmlayout::css::ComputedStyle& el,
                                                           dom::Element* from, int part) {
    dom::Element* holder = partHolder(from, part);
    if (!holder) return el;
    const htmlayout::css::ComputedStyle& own = *holder->partStyle(part);
    const htmlayout::css::ComputedStyle& base = holder->computedStyle();
    static constexpr const char* kText[] = {
        "font-family", "font-size", "font-weight", "font-style", "font-variant-numeric",
        "font-variant-ligatures", "font-variant-caps", "font-variant-east-asian", "font-variant-position",
        "font-variant-alternates", "font-synthesis-weight", "font-synthesis-style", "font-synthesis-small-caps",
        "font-stretch", "font-optical-sizing", "font-variation-settings", "font-size-adjust", "font-palette",
        "math-depth", "text-autospace", "text-spacing-trim",
        "font-feature-settings", "font-kerning", "tab-size", "color", "text-shadow",
        "letter-spacing", "word-spacing", "-webkit-text-fill-color", "-webkit-text-stroke-width",
        "-webkit-text-stroke-color", "text-underline-offset", "text-underline-position",
        "text-decoration-skip-ink", "text-emphasis-style", "text-emphasis-color",
        "text-emphasis-position",
    };
    htmlayout::css::ComputedStyle out;
    for (const char* p : kText) out[p] = htmlayout::layout::partValue(part, own, base, el, p);
    // Not inherited: the part's own line, over those of the boxes around it.
    static constexpr const char* kLine[] = {
        "text-decoration-line", "text-decoration", "text-decoration-style", "text-decoration-color",
        "text-decoration-thickness",
    };
    for (const char* p : kLine)
        if (const auto it = own.find(p); it != own.end()) out[p] = it->second;
    return out;
}

void DrawTraversal::paintPartBoxes(dom::Element* elem, const htmlayout::layout::LayoutBox& box,
                                   float x, float y) {
    if (maskText_) return;
    // The first line's background lies under the first letter's.
    for (int part : {htmlayout::layout::kFirstLine, htmlayout::layout::kFirstLetter}) {
        for (const auto& p : box.partBoxes) {
            if (p.part != part) continue;
            dom::Element* holder = partHolder(elem, part);
            if (!holder) continue;
            htmlayout::layout::LayoutBox b;
            b.contentRect = p.contentRect;
            b.margin = p.margin;
            b.padding = p.padding;
            b.border = p.border;
            const float bx = x + p.contentRect.x - p.padding.left - p.border.left;
            const float by = y + p.contentRect.y - p.padding.top - p.border.top;
            const float bw = b.fullWidth(), bh = b.fullHeight();
            if (!(bw > 0 && bh > 0)) continue;
            const PaintBox paint{*holder->partStyle(part), b, nullptr, holder};
            if (part == htmlayout::layout::kFirstLine) {
                drawBackground(paint, bx, by, bw, bh);
            } else {
                paintBoxDecorations(paint, bx, by, bw, bh);
                paintOutline(paint, bx, by, bw, bh);
            }
        }
    }
}

}  // namespace bro::layout
