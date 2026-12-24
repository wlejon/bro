// Text painting: text nodes (white-space collapsing, text-transform, shadows,
// letter/word spacing, decorations, placed IFC runs), ::before / ::after
// generated content, and the FontRef for an element's computed font.

#include "layout/draw_traversal_internal.h"
#include "dom/text_node.h"
#include "css/font_features.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace bro::layout {

// Apply text-transform to a string
std::string DrawTraversal::applyTextTransform(const std::string& text,
                                              const std::string& transform) {
    if (transform == "uppercase") {
        std::string r = text;
        for (auto& c : r) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return r;
    }
    if (transform == "lowercase") {
        std::string r = text;
        for (auto& c : r) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return r;
    }
    if (transform == "capitalize") {
        std::string r = text;
        bool nextCap = true;
        for (auto& c : r) {
            if (std::isspace(static_cast<unsigned char>(c))) { nextCap = true; }
            else if (nextCap) { c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); nextCap = false; }
        }
        return r;
    }
    return text;
}

// The OpenType features a style selects (font-variant-numeric,
// font-feature-settings, font-kerning), resolved and interned by htmlayout — the same
// string layout measured the text with, so paint and measurement agree.
static std::string_view styleFontFeatures(const htmlayout::css::ComputedStyle& style) {
    auto numIt = style.find("font-variant-numeric");
    auto ffsIt = style.find("font-feature-settings");
    auto kernIt = style.find("font-kerning");
    auto tabIt = style.find("tab-size");
    if (numIt == style.end() && ffsIt == style.end() && kernIt == style.end() && tabIt == style.end()) return {};
    return htmlayout::css::internFontFeatures(
        numIt != style.end() ? std::string_view(numIt->second) : std::string_view{},
        ffsIt != style.end() ? std::string_view(ffsIt->second) : std::string_view{},
        kernIt != style.end() ? std::string_view(kernIt->second) : std::string_view{},
        tabIt != style.end() ? std::string_view(tabIt->second) : std::string_view{});
}

// Parse text-shadow: a list of `offsetX offsetY [blur] [color]`, each colour
// defaulting to the text's own (currentcolor). The caller paints the list
// back to front, so the first shadow ends up on top.
static std::vector<CssShadow> parseTextShadows(const std::string& val,
                                               const bromath::Color& textColor,
                                               const CssLengthContext& lengths) {
    if (val.empty() || val == "none") return {};
    std::vector<CssShadow> out = parseCssShadowList(val, textColor, 3, lengths);
    std::erase_if(out, [](const CssShadow& s) { return s.inset; });
    return out;
}

void DrawTraversal::drawText(dom::Node* textNode, dom::Element* parent,
                             float offsetX, float offsetY) {
    if (!textNode || !parent) return;

    auto* tn = static_cast<dom::TextNode*>(textNode);
    std::string text = tn->data();
    if (text.empty()) return;

    // Skip whitespace-only text
    bool allWhitespace = true;
    for (char c : text) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') {
            allWhitespace = false;
            break;
        }
    }
    if (allWhitespace) return;

    auto& style = parent->computedStyle();

    // visibility inherits, so the parent's computed value is the text's own.
    if (auto visIt = style.find("visibility");
        visIt != style.end() && (visIt->second == "hidden" || visIt->second == "collapse"))
        return;

    // Collapse whitespace to match the CSS white-space property that the layout
    // measured. Without this, raw newlines/tabs render as tofu glyphs and the
    // drawn width drifts from the measured width.
    {
        auto wsIt = style.find("white-space");
        std::string ws = (wsIt != style.end()) ? wsIt->second : std::string("normal");
        if (ws != "pre" && ws != "pre-wrap" && ws != "pre-line") {
            std::string collapsed;
            collapsed.reserve(text.size());
            bool lastSpace = false;
            for (char c : text) {
                if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                    if (!lastSpace) collapsed += ' ';
                    lastSpace = true;
                } else {
                    collapsed += c;
                    lastSpace = false;
                }
            }
            // Drawn without inline runs (below), the text is a line of its
            // own (an anonymous flex item, or a parent's only text), so the
            // line's leading and trailing collapsible spaces go, as layout
            // measured it.
            const size_t b = collapsed.find_first_not_of(' ');
            const size_t e = collapsed.find_last_not_of(' ');
            text = b == std::string::npos ? std::string() : collapsed.substr(b, e - b + 1);
            if (text.empty()) return;
        }
    }
    render::FontRef fontRef = getFontRef(parent);

    // Pull vertical metrics straight from the renderer (empty-text measureText
    // returns just font metrics, no glyph shaping). Match ShapedTextMetrics::ascent()
    // rounding so fractional line-height baselines align with layout.
    auto baseMetrics = renderer_->measureText("", fontRef);
    float ascent  = std::round(baseMetrics.ascent);
    float descent = baseMetrics.descent;
    float lineH   = std::round(baseMetrics.ascent + baseMetrics.descent + baseMetrics.leading);
    if (lineH <= 0) lineH = fontRef.size * 1.2f;

    // Apply text-transform
    auto ttIt = style.find("text-transform");
    if (ttIt != style.end()) text = DrawTraversal::applyTextTransform(text, ttIt->second);

    // Get text color
    bromath::Color color = cfromColor8({0, 0, 0, 255});
    auto cIt = style.find("color");
    if (cIt != style.end()) tryParseColor(cIt->second, color);

    // Parse text-shadow
    std::vector<CssShadow> textShadows;
    auto tsIt = style.find("text-shadow");
    if (tsIt != style.end())
        textShadows = parseTextShadows(tsIt->second, color,
                                       shadowLengthContext(parent, style, viewportW_, viewportH_));

    // Resolve letter-spacing for the renderer. Layout already accounts for
    // it in the text-run widths (text.cpp), so the painter must add the same
    // per-glyph advance or the visible glyphs end up flush-left in their box.
    float letterSpacing = 0.0f;
    float wordSpacing = 0.0f;
    {
        float fs = 16.0f;
        auto fsIt = style.find("font-size");
        if (fsIt != style.end()) {
            char* end = nullptr;
            float v = std::strtof(fsIt->second.c_str(), &end);
            if (end != fsIt->second.c_str() && v > 0) fs = v;
        }
        auto resolveSpacing = [&](const char* prop) -> float {
            auto it = style.find(prop);
            if (it == style.end() || it->second.empty() ||
                it->second == "normal")
                return 0.0f;
            const std::string& v = it->second;
            char* end = nullptr;
            float n = std::strtof(v.c_str(), &end);
            if (end == v.c_str()) return 0.0f;
            std::string unit(end);
            if (unit == "em") return n * fs;
            if (unit == "rem") return n * 16.0f;
            return n; // px / unitless
        };
        letterSpacing = resolveSpacing("letter-spacing");
        wordSpacing = resolveSpacing("word-spacing");
    }

    // Collect text-decoration from this element and decorating ancestors
    // (CSS Text Decoration 3 §3: decorations propagate from in-flow ancestors
    // with the decorating element's color, thickness, and font size, stopping
    // at atomic inlines / out-of-flow boxes).
    struct DecoLayer {
        bool underline = false;
        bool overline = false;
        bool lineThrough = false;
        bromath::Color color{};
        float thickness = 1.0f;
    };
    std::vector<DecoLayer> decoLayers;
    {
        auto parseDecoThickness = [](const htmlayout::css::ComputedStyle& s, float fs) -> float {
            float defT = std::max(1.0f, std::round(fs / 15.0f));
            auto it = s.find("text-decoration-thickness");
            if (it == s.end() || it->second.empty() ||
                it->second == "auto" || it->second == "from-font") {
                return defT;
            }
            const std::string& v = it->second;
            char* end = nullptr;
            float n = std::strtof(v.c_str(), &end);
            if (end == v.c_str() || !std::isfinite(n) || n <= 0.0f) return defT;
            std::string unit(end);
            if (unit == "em") return std::max(1.0f, n * fs);
            if (unit == "rem") return std::max(1.0f, n * 16.0f);
            if (unit == "%") return std::max(1.0f, n * 0.01f * fs);
            return std::max(1.0f, n);
        };
        for (dom::Element* anc = parent; anc; anc = anc->parentElement()) {
            const auto& as = anc->computedStyle();
            std::string lineVal;
            auto tdlIt = as.find("text-decoration-line");
            if (tdlIt != as.end() && !tdlIt->second.empty()) lineVal = tdlIt->second;
            if (lineVal.empty()) {
                auto tdIt = as.find("text-decoration");
                if (tdIt != as.end()) lineVal = tdIt->second;
            }
            if (!lineVal.empty() && lineVal != "none") {
                DecoLayer layer;
                layer.underline = lineVal.find("underline") != std::string::npos;
                layer.overline = lineVal.find("overline") != std::string::npos;
                layer.lineThrough = lineVal.find("line-through") != std::string::npos;
                if (layer.underline || layer.overline || layer.lineThrough) {
                    float ancFs = fontRef.size;
                    auto fsIt = as.find("font-size");
                    if (fsIt != as.end()) {
                        char* end = nullptr;
                        float v = std::strtof(fsIt->second.c_str(), &end);
                        if (end != fsIt->second.c_str() && v > 0.0f) ancFs = v;
                    }
                    layer.color = cfromColor8({0, 0, 0, 255});
                    auto dcIt = as.find("text-decoration-color");
                    if (dcIt != as.end() && !dcIt->second.empty() &&
                        dcIt->second != "currentcolor" && dcIt->second != "currentColor") {
                        tryParseColor(dcIt->second, layer.color);
                    } else {
                        auto acIt = as.find("color");
                        if (acIt != as.end()) tryParseColor(acIt->second, layer.color);
                    }
                    layer.thickness = parseDecoThickness(as, ancFs);
                    decoLayers.push_back(layer);
                }
            }
            // Stop propagation at atomic inlines, floats, abspos/fixed, or tables.
            auto dIt = as.find("display");
            if (dIt != as.end()) {
                const auto& d = dIt->second;
                if (d == "inline-block" || d == "inline-flex" || d == "inline-grid" ||
                    d == "inline-table" || d == "table") break;
            }
            auto fIt = as.find("float");
            if (fIt != as.end() && !fIt->second.empty() && fIt->second != "none") break;
            auto pIt = as.find("position");
            if (pIt != as.end() && (pIt->second == "absolute" || pIt->second == "fixed")) break;
        }
        std::reverse(decoLayers.begin(), decoLayers.end());
    }

    // Text-align: compute offset when layout provides a content width
    float textAlignOffset = 0;
    auto taIt = style.find("text-align");
    if (taIt != style.end() && (taIt->second == "center" || taIt->second == "right")) {
        auto& pbox = parent->layoutBox();
        float availW = pbox.contentRect.width;
        if (availW > 0) {
            auto tm = renderer_->measureText(text, fontRef);
            if (taIt->second == "center")
                textAlignOffset = (availW - tm.width) / 2.0f;
            else
                textAlignOffset = availW - tm.width;
            if (textAlignOffset < 0) textAlignOffset = 0;
        }
    }

    // Use layout-computed position if available (from IFC text positioning),
    // otherwise fall back to parent's content origin.
    // When the IFC provides positions, text-align is already applied in contentRect.x,
    // so only add textAlignOffset in the fallback path to avoid double-centering.
    float x, y;

    auto& tbox = tn->layoutBox();
    if (tbox.contentRect.width > 0) {
        x = offsetX + tbox.contentRect.x;
        y = offsetY + tbox.contentRect.y + ascent;
    } else {
        x = offsetX + textAlignOffset;
        y = offsetY + ascent;
    }

    // Helper to draw a single line of text with shadow and decoration
    auto drawLine = [&](std::string_view line, float lx, float ly) {
        auto tm = renderer_->measureText(line, fontRef);

        // Draw text shadow first (behind text). drawTextEx applies the blur
        // mask filter to the shadow paint so a non-zero blur radius produces
        // a real Gaussian halo instead of a sharp colored copy. The list
        // paints back to front, so its first shadow is on top.
        for (auto s = textShadows.rbegin(); s != textShadows.rend(); ++s) {
            renderer_->drawTextEx(line, lx + s->dx, ly + s->dy, fontRef, s->color,
                                  letterSpacing, s->blur, wordSpacing);
        }

        // Draw the text. Letter/word-spacing are applied here so visible
        // glyph advances match the widths the layout assumed.
        if (letterSpacing != 0.0f || wordSpacing != 0.0f) {
            renderer_->drawTextEx(line, lx, ly, fontRef, color, letterSpacing,
                                  0.0f, wordSpacing);
        } else {
            renderer_->drawText(line, lx, ly, fontRef, color);
        }

        // Draw text-decoration layers (outermost ancestor first)
        for (const auto& dl : decoLayers) {
            if (dl.underline) {
                float uy = ly + std::max(1.0f, std::round(descent * 0.45f)) + dl.thickness * 0.5f;
                renderer_->drawLine(lx, uy, lx + tm.width, uy, dl.color, dl.thickness);
            }
            if (dl.overline) {
                float oy = ly - ascent + dl.thickness * 0.5f;
                renderer_->drawLine(lx, oy, lx + tm.width, oy, dl.color, dl.thickness);
            }
            if (dl.lineThrough) {
                float sy = ly - ascent * 0.35f;
                renderer_->drawLine(lx, sy, lx + tm.width, sy, dl.color, dl.thickness);
            }
        }
    };

    // Prefer the runs produced by the inline formatting context: one per
    // wrapped line segment, already positioned. This keeps drawn glyphs aligned
    // with the layout — and therefore with selection highlights and hit tests.
    const auto& runs = tbox.textRuns;
    if (!runs.empty()) {
        std::string transform;
        if (ttIt != style.end()) transform = ttIt->second;
        for (const auto& run : runs) {
            if (run.text.empty()) continue;
            std::string line = transform.empty()
                ? run.text
                : applyTextTransform(run.text, transform);
            float lx = offsetX + run.x;
            float ly = offsetY + run.y + ascent;
            drawLine(line, lx, ly);
        }
        return;
    }

    // Handle multi-line text (newlines in pre/pre-wrap)
    auto wsIt = style.find("white-space");
    bool preserveNewlines = false;
    if (wsIt != style.end()) {
        const auto& ws = wsIt->second;
        preserveNewlines = (ws == "pre" || ws == "pre-wrap" || ws == "pre-line");
    }

    if (preserveNewlines && text.find('\n') != std::string::npos) {
        float curY = y;
        size_t start = 0;
        while (start < text.size()) {
            size_t nl = text.find('\n', start);
            if (nl == std::string::npos) nl = text.size();
            if (nl > start) {
                std::string_view line(text.data() + start, nl - start);
                drawLine(line, x, curY);
            }
            curY += lineH;
            start = nl + 1;
        }
    } else {
        drawLine(text, x, y);
    }
}

void DrawTraversal::drawPseudo(dom::Element* host, const std::string& which,
                                float offsetX, float offsetY) {
    if (!host) return;
    if (!host->hasPseudo(which)) return;
    auto& style = host->pseudoStyle(which);
    auto& pbox = host->pseudoBox(which);

    // Paint the pseudo box's decorations first — a generated-content box
    // renders like any element, and a `content: ""` box can still carry a
    // visible background, border or shadow (a badge dot, a selection frame).
    // The element painter paints it: shadows, gradients and images, rounded
    // corners and every border style, so a pseudo is not a lesser box.
    {
        float bx = offsetX + pbox.contentRect.x - pbox.padding.left - pbox.border.left;
        float by = offsetY + pbox.contentRect.y - pbox.padding.top - pbox.border.top;
        float bw = pbox.fullWidth();
        float bh = pbox.fullHeight();
        if (bw > 0.0f && bh > 0.0f) {
            auto visIt = style.find("visibility");
            if (visIt == style.end() || visIt->second != "hidden")
                paintBoxDecorations(PaintBox{style, pbox, nullptr, host}, bx, by, bw, bh);
        }
    }

    // Font from pseudo style — pseudo styles inherit from the host but may
    // override font-* / color, so we cannot reuse the host's font handle.
    std::string family = "Arial";
    auto famIt = style.find("font-family");
    if (famIt != style.end() && !famIt->second.empty()) {
        family = famIt->second;
        if (family.front() == '"' || family.front() == '\'') {
            family = family.substr(1, family.size() - 2);
        }
    }
    float size = 16.0f;
    auto sizeIt = style.find("font-size");
    if (sizeIt != style.end()) {
        char* end = nullptr;
        float v = std::strtof(sizeIt->second.c_str(), &end);
        if (end != sizeIt->second.c_str() && v > 0) size = v;
    }
    int weight = 400;
    auto weightIt = style.find("font-weight");
    if (weightIt != style.end()) {
        const auto& w = weightIt->second;
        if (w == "bold") weight = 700;
        else if (w == "lighter") weight = 100;
        else if (w == "normal" || w.empty()) weight = 400;
        else {
            char* end = nullptr;
            long v = std::strtol(w.c_str(), &end, 10);
            if (end != w.c_str() && v > 0) weight = static_cast<int>(v);
        }
    }
    bool italic = false;
    auto styleIt = style.find("font-style");
    if (styleIt != style.end()) {
        italic = (styleIt->second == "italic" || styleIt->second == "oblique");
    }
    render::FontRef fontRef{family, size, weight, italic};
    fontRef.features = styleFontFeatures(style);
    auto fm = renderer_->measureText("", fontRef);
    float ascent = fm.ascent;

    bromath::Color color = cfromColor8({0, 0, 0, 255});
    auto cIt = style.find("color");
    if (cIt != style.end()) tryParseColor(cIt->second, color);

    std::vector<CssShadow> textShadows;
    auto tsIt = style.find("text-shadow");
    if (tsIt != style.end())
        textShadows = parseTextShadows(tsIt->second, color,
                                       shadowLengthContext(host, style, viewportW_, viewportH_));

    // Resolve letter-spacing for the pseudo's own style (pseudos inherit it
    // by default but the rule may override).
    float letterSpacing = 0.0f;
    float wordSpacing = 0.0f;
    {
        auto resolveSpacing = [&](const char* prop) -> float {
            auto it = style.find(prop);
            if (it == style.end() || it->second.empty() ||
                it->second == "normal")
                return 0.0f;
            const std::string& v = it->second;
            char* end = nullptr;
            float n = std::strtof(v.c_str(), &end);
            if (end == v.c_str()) return 0.0f;
            std::string unit(end);
            if (unit == "em") return n * size;
            if (unit == "rem") return n * 16.0f;
            return n;
        };
        letterSpacing = resolveSpacing("letter-spacing");
        wordSpacing = resolveSpacing("word-spacing");
    }

    // Use placed runs lifted onto pseudoBox by the layout adapter.
    // Run positions are relative to the pseudo wrapper's content origin
    // (recursive layoutInline produces a local IFC), so add the wrapper's
    // contentRect to translate them into the host's IFC coord space.
    float baseX = offsetX + pbox.contentRect.x;
    float baseY = offsetY + pbox.contentRect.y;
    for (const auto& run : pbox.textRuns) {
        if (run.text.empty()) continue;
        float lx = baseX + run.x;
        float ly = baseY + run.y + ascent;
        for (auto s = textShadows.rbegin(); s != textShadows.rend(); ++s) {
            renderer_->drawTextEx(run.text, lx + s->dx, ly + s->dy, fontRef, s->color,
                                  letterSpacing, s->blur, wordSpacing);
        }
        if (letterSpacing != 0.0f || wordSpacing != 0.0f) {
            renderer_->drawTextEx(run.text, lx, ly, fontRef, color,
                                  letterSpacing, 0.0f, wordSpacing);
        } else {
            renderer_->drawText(run.text, lx, ly, fontRef, color);
        }
    }
}

render::FontRef DrawTraversal::getFontRef(dom::Element* elem) {
    auto& style = elem->computedStyle();

    // Family: borrow the string from computedStyle. Quoted forms get unquoted
    // into a side string stashed on the element so the string_view stays
    // valid until the next style resolution.
    std::string_view family = "Arial";
    auto famIt = style.find("font-family");
    if (famIt != style.end() && !famIt->second.empty()) {
        const std::string& v = famIt->second;
        if (!v.empty() && (v.front() == '"' || v.front() == '\'')) {
            // Strip surrounding quotes via a substring view — the underlying
            // string in computedStyle is stable for the draw pass.
            if (v.size() >= 2 && v.back() == v.front())
                family = std::string_view(v).substr(1, v.size() - 2);
            else
                family = v;
        } else {
            family = v;
        }
    }

    float size = 16.0f;
    auto sizeIt = style.find("font-size");
    if (sizeIt != style.end()) {
        char* end = nullptr;
        float v = std::strtof(sizeIt->second.c_str(), &end);
        if (end != sizeIt->second.c_str() && v > 0) size = v;
    }

    int weight = 400;
    auto weightIt = style.find("font-weight");
    if (weightIt != style.end()) {
        const auto& w = weightIt->second;
        if (w == "bold") weight = 700;
        else if (w == "lighter") weight = 100;
        else if (w == "normal" || w.empty()) weight = 400;
        else {
            char* end = nullptr;
            long v = std::strtol(w.c_str(), &end, 10);
            if (end != w.c_str() && v > 0) weight = static_cast<int>(v);
        }
    }

    bool italic = false;
    auto styleIt = style.find("font-style");
    if (styleIt != style.end()) {
        italic = (styleIt->second == "italic" || styleIt->second == "oblique");
    }

    render::FontRef ref{family, size, weight, italic};
    ref.features = styleFontFeatures(style);
    return ref;
}

} // namespace bro::layout
