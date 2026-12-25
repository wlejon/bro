// What lies over or under text and around a pseudo-element: underlines,
// overlines and line-throughs in every style, text as the shape a background is
// clipped to (background-clip: text), and the transform, opacity, filter and
// clip-path of ::before and ::after.

#include "layout/draw_traversal_internal.h"
#include "layout/svg_paint.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace bro::layout {
namespace {

const std::string& styleOf(const htmlayout::css::ComputedStyle& s, const char* prop) {
    static const std::string none;
    const auto it = s.find(prop);
    return it == s.end() ? none : it->second;
}

float fontSizeOf(const htmlayout::css::ComputedStyle& s, float otherwise) {
    const float v = std::strtof(styleOf(s, "font-size").c_str(), nullptr);
    return v > 0 ? v : otherwise;
}

// A length against the decorating box's font; `otherwise` for a keyword.
float decorationLength(const std::string& v, float fontSize, float otherwise) {
    char* end = nullptr;
    const float n = std::strtof(v.c_str(), &end);
    if (end == v.c_str() || !std::isfinite(n)) return otherwise;
    const std::string_view unit(end);
    if (unit == "em") return n * fontSize;
    if (unit == "rem") return n * 16.0f;
    if (unit == "%") return n * 0.01f * fontSize;
    return n;
}

// An out-of-flow or atomic box: an ancestor's decoration stops there.
bool stopsDecoration(const htmlayout::css::ComputedStyle& s) {
    const std::string& d = styleOf(s, "display");
    if (d == "inline-block" || d == "inline-flex" || d == "inline-grid" || d == "inline-table" || d == "table") return true;
    const std::string& f = styleOf(s, "float");
    if (!f.empty() && f != "none") return true;
    const std::string& p = styleOf(s, "position");
    return p == "absolute" || p == "fixed";
}

}  // namespace

std::vector<TextDecoration> textDecorations(const htmlayout::css::ComputedStyle* own, dom::Element* from, float fontSize) {
    std::vector<TextDecoration> out;
    // One box's, if it has any. False: no ancestor's reaches past it.
    const auto add = [&](const htmlayout::css::ComputedStyle& s) {
        const std::string* line = &styleOf(s, "text-decoration-line");
        if (line->empty()) line = &styleOf(s, "text-decoration");
        TextDecoration t;
        t.underline = line->find("underline") != std::string::npos;
        t.overline = line->find("overline") != std::string::npos;
        t.lineThrough = line->find("line-through") != std::string::npos;
        if (t.underline || t.overline || t.lineThrough) {
            const float fs = fontSizeOf(s, fontSize);
            t.color = cfromColor8({0, 0, 0, 255});
            const std::string& c = styleOf(s, "text-decoration-color");
            if (c.empty() || c == "currentcolor" || c == "currentColor" || !DrawTraversal::tryParseColor(c, t.color)) t.color = styleCurrentColor(s);
            t.thickness = std::max(1.0f, decorationLength(styleOf(s, "text-decoration-thickness"), fs, std::round(fs / 15.0f)));
            t.offset = decorationLength(styleOf(s, "text-underline-offset"), fs, NAN);
            const std::string& position = styleOf(s, "text-underline-position");
            t.under = position.find("under") != std::string::npos;
            t.fontPosition = position.find("from-font") != std::string::npos;
            t.fontThickness = styleOf(s, "text-decoration-thickness") == "from-font";
            const std::string& skip = styleOf(s, "text-decoration-skip-ink");
            t.skipInk = skip == "none"  ? TextDecoration::SkipInk::None
                        : skip == "all" ? TextDecoration::SkipInk::All
                                        : TextDecoration::SkipInk::Auto;
            const std::string& style = styleOf(s, "text-decoration-style");
            t.style = style == "double"   ? TextDecoration::Style::Double
                      : style == "dotted" ? TextDecoration::Style::Dotted
                      : style == "dashed" ? TextDecoration::Style::Dashed
                      : style == "wavy"   ? TextDecoration::Style::Wavy
                                          : TextDecoration::Style::Solid;
            out.push_back(t);
        }
        return !stopsDecoration(s);
    };
    if (own && !add(*own)) return out;
    for (dom::Element* e = from; e; e = e->parentElement())
        if (!add(e->computedStyle())) break;
    std::reverse(out.begin(), out.end());  // the outermost first
    return out;
}

void DrawTraversal::drawTextDecorations(const std::vector<TextDecoration>& layers, float lineX, float baseline, float lineWidth,
                                        float ascent, float descent, const DecoratedText* text) {
    if (!(lineWidth > 0)) return;
    for (const TextDecoration& t : layers) {
        // Where the font says; one that does not is `auto`.
        const render::TextMetrics own =
            text && (t.fontThickness || t.fontPosition) ? renderer_->measureText("", text->font) : render::TextMetrics{};
        const bool said = own.underlineThickness > 0;
        const float th = t.fontThickness && said ? std::max(1.0f, own.underlineThickness) : t.thickness;
        const auto waveSwing = [](float thick) { return 0.5f + std::round(3 * thick + 0.5f); };
        const bromath::Color color = maskText_ ? cfromColor8({0, 0, 0, 255}) : t.color;
        // `y` is the line's middle; `away` the side a second line or a wave goes.
        const auto stretch = [&](float x, float width, float y, float away) {
            using Style = TextDecoration::Style;
            if (t.style == Style::Solid || t.style == Style::Double) {
                renderer_->drawLine(x, y, x + width, y, color, th);
                if (t.style == Style::Double) renderer_->drawLine(x, y + away * (th + 1), x + width, y + away * (th + 1), color, th);
                return;
            }
            render::GradientPaint none, ink;
            none.kind = render::GradientPaint::Kind::None;
            ink.color = color;
            render::StrokeStyle stroke;
            stroke.width = th;
            char buf[128];
            if (t.style != Style::Wavy) {
                const bool dots = t.style == Style::Dotted;
                const float dash[2] = {dots ? 0.001f : th * (th < 3 ? 3.0f : 2.0f), dots ? th * 2 : th * (th < 3 ? 2.0f : 1.0f)};
                if (dots) stroke.cap = render::StrokeStyle::Cap::Round;
                std::snprintf(buf, sizeof buf, "M%g %gH%g", dots ? x + th / 2 : x, y, x + width);
                renderer_->drawSvgPath(buf, render::PathFillRule::NonZero, none, {}, ink, {}, stroke, dash);
                return;
            }
            // A wave as long as Chromium's, cut where the text ends.
            const float period = 1 + 2 * std::round(2 * th + 0.5f), swing = waveSwing(th);
            const float mid = y + away * swing * 0.3f;
            std::snprintf(buf, sizeof buf, "M%g %g", x - std::fmod(x, period), mid);
            std::string d = buf;
            for (float at = x - std::fmod(x, period); at < x + width; at += period) {
                std::snprintf(buf, sizeof buf, "C%g %g %g %g %g %g", at + period / 2, mid + swing, at + period / 2, mid - swing, at + period, mid);
                d += buf;
            }
            renderer_->save();
            renderer_->setClip(x, mid - swing - th, width, 2 * (swing + th));
            renderer_->drawSvgPath(d, render::PathFillRule::NonZero, none, {}, ink, {}, stroke, {});
            renderer_->restore();
        };
        // An under- or overline, broken where the glyphs cross it.
        const auto line = [&](float y, float away) {
            std::vector<std::pair<float, float>> gaps;
            if (text && t.skipInk != TextDecoration::SkipInk::None) {
                // A wave's curve goes sqrt(3)/6 of the way to its control points.
                const bool wavy = t.style == TextDecoration::Style::Wavy;
                const float swing = waveSwing(th);
                const float half = wavy ? 0.289f * swing + th / 2 : th / 2;
                const float mid = wavy ? y + away * swing * 0.3f : y;
                const float second = t.style == TextDecoration::Style::Double ? away * (th + 1) : 0.0f;
                gaps = inkGaps(*text, lineX, baseline, mid + std::min(second, 0.0f) - half, mid + std::max(second, 0.0f) + half,
                               std::max(1.0f, th), t.skipInk == TextDecoration::SkipInk::All);
            }
            float from = lineX;
            for (const auto& [left, right] : gaps) {
                if (left > from + 0.5f) stretch(from, std::min(left, lineX + lineWidth) - from, y, away);
                from = std::max(from, right);
            }
            if (from < lineX + lineWidth - (gaps.empty() ? 0.0f : 0.5f)) stretch(from, lineX + lineWidth - from, y, away);
        };
        if (t.underline) {
            const float from = t.under ? descent : t.fontPosition && said ? own.underline : std::isnan(t.offset) ? std::max(1.0f, std::round(descent * 0.45f)) : 0.0f;
            line(baseline + from + (std::isnan(t.offset) ? 0.0f : t.offset) + th / 2, 1);
        }
        if (t.overline) line(baseline - ascent + th / 2, -1);
        if (t.lineThrough) stretch(lineX, lineWidth, baseline - ascent * 0.35f, 1);
    }
}

void DrawTraversal::paintTextMask(dom::Element* elem, float x, float y) {
    const bool was = std::exchange(maskText_, true);
    drawPseudo(elem, "before", x, y);
    for (dom::Node* child : elem->composedChildNodes()) {
        if (!child) continue;
        if (child->nodeType() == dom::NodeType::Text) { drawText(child, elem, x, y); continue; }
        if (child->nodeType() != dom::NodeType::Element) continue;
        auto* el = static_cast<dom::Element*>(child);
        const auto& s = el->computedStyle();
        const std::string& p = styleOf(s, "position");
        if (styleOf(s, "display") == "none" || p == "absolute" || p == "fixed") continue;
        const auto& r = el->layoutBox().contentRect;
        paintTextMask(el, x + r.x, y + r.y);
    }
    drawPseudo(elem, "after", x, y);
    maskText_ = was;
}

int DrawTraversal::beginPseudoEffects(dom::Element* host, const htmlayout::css::ComputedStyle& style, float bx, float by, float bw,
                                      float bh, dom::PseudoId pseudo) {
    int saved = 0;
    if (const std::string t = depthPseudo_ ? std::string() : boxTransform(host, style, bw, bh, pseudo); !t.empty()) {
        bool is3D = false;
        const auto solid = buildElementTransform4x4(style, t, bx, by, bw, bh, 0, 0, 0, 0, 0, nullptr, is3D);
        renderer_->save();
        ++saved;
        if (is3D) {
            renderer_->concat4x4(solid.m);
        } else {
            const auto a = htmlayout::css::parseTransform(t, bw, bh);
            float ox = 0, oy = 0;
            htmlayout::css::parseTransformOrigin(styleOf(style, "transform-origin"), bw, bh, ox, oy);
            renderer_->translate(bx + ox, by + oy);
            renderer_->concat(a.a, a.b, a.c, a.d, a.e, a.f);
            renderer_->translate(-(bx + ox), -(by + oy));
        }
    }
    if (const std::string& o = styleOf(style, "opacity"); !o.empty()) {
        const float v = std::clamp(std::strtof(o.c_str(), nullptr), 0.0f, 1.0f);
        if (v < 1) {
            renderer_->saveLayerAlpha(static_cast<uint8_t>(v * 255));
            ++saved;
        }
    }
    if (const std::string& f = styleOf(style, "filter"); !f.empty() && f != "none") {
        saved += pushFilterLayers(renderer_, host, f, gfx::Rect::xywh(bx, by, bw, bh), styleCurrentColor(style),
                                  shadowLengthContext(host, style, viewportW_, viewportH_),
                                  [this, host](const std::string& href) { return paintImage(href, true, host); });
        if (f.find("url(") != std::string::npos) noteVolatile(SpanMiss::SvgReference);
    }
    if (pushClipPath(*renderer_, style, bx, by, bw, bh)) ++saved;
    return saved;
}

}  // namespace bro::layout
