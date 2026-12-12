#include "layout/el_textarea_internal.h"
#include "layout/control_text.h"
#include "layout/draw_traversal.h"
#include "layout/pseudo_style.h"
#include "dom/element.h"
#include "render/renderer.h"

#include <algorithm>
#include <string>

namespace bro::layout {

using bromath::cfromColor8;

void ElTextarea::draw(render::Renderer* renderer,
                      const htmlayout::layout::LayoutBox& box,
                      const htmlayout::css::ComputedStyle& /*style*/,
                      float offsetX, float offsetY,
                      float docOffsetX, float docOffsetY) {
    if (!renderer || !elem_) return;

    struct RendererGuard {
        render::Renderer*& slot;
        render::Renderer* prev;
        ~RendererGuard() { if (prev) slot = prev; }
    } rguard{renderer_, renderer_};
    renderer_ = renderer;

    float x = box.contentRect.x + offsetX;
    float y = box.contentRect.y + offsetY;
    float w = box.contentRect.width;
    float h = box.contentRect.height;

    if (w <= 0 || h <= 0) return;

    // Remember this pass's doc→surface translation so contentBox() can put the
    // control back in the space the engine's mouse coordinates arrive in.
    docOffsetX_ = docOffsetX;
    docOffsetY_ = docOffsetY;

    std::string val = detail::readTextareaValue(elem_);
    std::string placeholder = getAttr("placeholder");
    std::string text;
    bool isPlaceholder = false;

    if (!val.empty()) {
        text = val;
    } else if (!placeholder.empty()) {
        // Shown until there is content, focused or not, as browsers do: the
        // caret is drawn over it at offset 0. (An IME preedit lives in the
        // value, so composing text hides it.)
        text = placeholder;
        isPlaceholder = true;
    }

    // ::placeholder styling from the cascade (color/opacity/font-*). Empty
    // when no rule targets it — the legacy gray paint applies unchanged.
    htmlayout::css::ComputedStyle phStyle;
    if (isPlaceholder) phStyle = resolveStyledPseudo(elem_, "placeholder");

    render::FontRef fontRef = getFontRef();
    if (!phStyle.empty()) applyPseudoFont(phStyle, fontRef);
    auto lm = render::LineMetrics::from(renderer_->measureText("M", fontRef));
    float lineHeight = lineStep_(fontRef, lm.lineHeight());
    // Glyphs sit centred in a line taller (or shorter) than the font's own box.
    const float textY = (lineHeight - lm.lineHeight()) * 0.5f + lm.ascent;

    float contentH = h;

    // Soft-wrap to the content width, and remember that width so cursor
    // navigation (up/down/home/end) wraps against exactly what this frame drew.
    wrapWidth_ = detail::shouldTextareaSoftWrap(elem_) ? w : 0.0f;
    auto vls = detail::buildTextareaVisualLines(text, wrapWidth_, fontRef, renderer_);
    auto lineStr = [&](const detail::TextareaVisLine& v) {
        return text.substr(v.start, v.end - v.start);
    };

    float maxScroll = std::max(0.0f, static_cast<float>(vls.size()) * lineHeight - contentH);
    if (focused_ && pendingCaretScroll_) {
        int cpos = std::clamp(sel_.caret, 0, static_cast<int>(val.size()));
        int cursorLine = detail::caretTextareaVisualLine(vls, cpos);
        float cursorY = cursorLine * lineHeight;
        if (cursorY < scrollY_) scrollY_ = cursorY;
        else if (cursorY + lineHeight > scrollY_ + contentH)
            scrollY_ = cursorY + lineHeight - contentH;
        pendingCaretScroll_ = false;
    }
    scrollY_ = std::clamp(scrollY_, 0.0f, maxScroll);

    renderer_->save();
    renderer_->setClip(x, y, w, h);

    // Honor the element's computed `color` for the value text (so app themes
    // with light text on dark fields read correctly) and the caret. Fall back
    // to black only when no color is set. The placeholder is always a muted
    // gray regardless of the theme color.
    bromath::Color textColor = cfromColor8({0, 0, 0, 255});
    if (elem_) {
        auto& style = elem_->computedStyle();
        auto cIt = style.find("color");
        if (cIt != style.end() && !cIt->second.empty()) {
            bromath::Color parsed;
            if (DrawTraversal::tryParseColor(cIt->second, parsed)) textColor = parsed;
        }
    }
    bromath::Color color = isPlaceholder ? cfromColor8({128, 128, 128, 180})
                                        : textColor;
    if (isPlaceholder && !phStyle.empty()) {
        // ::placeholder color (inherits the textarea's color when the rule
        // doesn't set one) with its opacity applied on top.
        pseudoColor(phStyle, "color", color);
        color.a *= pseudoOpacity(phStyle);
    }

    float baseX = x;
    float baseY = y - scrollY_;

    // Selection wash, behind the text. A selection spanning rows paints one band
    // per visual line: the intersection of the selected range with that line.
    // Rows fully inside the range extend a little past their last glyph to show
    // the swallowed newline, as browsers do.
    htmlayout::css::ComputedStyle selStyle;
    int selS = 0, selE = 0;
    bool hasSel = false;
    if (focused_ && !isPlaceholder && hasSelection()) {
        hasSel = true;
        selS = std::clamp(sel_.start(), 0, static_cast<int>(text.size()));
        selE = std::clamp(sel_.end(), 0, static_cast<int>(text.size()));
        // ::selection may restyle the wash (background-color) and the selected
        // glyphs (color, repainted after the main text pass below).
        selStyle = resolveStyledPseudo(elem_, "selection");
        const bromath::Color wash = selectionWash(selStyle, accentColor_());
        const float breakW = renderer_->measureText(" ", fontRef).width;
        for (int i = 0; i < static_cast<int>(vls.size()); ++i) {
            float lineY = baseY + i * lineHeight;
            if (lineY + lineHeight < y) continue;
            if (lineY > y + h) break;

            int ls = static_cast<int>(vls[i].start);
            int le = static_cast<int>(vls[i].end);
            int a = std::max(selS, ls);
            int b = std::min(selE, le);
            if (a > b) continue;                    // line outside the selection
            if (a == b && !(selS <= ls && selE > le)) continue;  // nothing on this row

            float ax = baseX + caretXInRun(text, vls[i].start, vls[i].end, static_cast<size_t>(a),
                                          fontRef, renderer_);
            float bx = baseX + caretXInRun(text, vls[i].start, vls[i].end, static_cast<size_t>(b),
                                          fontRef, renderer_);
            // The line break itself is selected: carry the band past the text.
            if (selE > le) bx += breakW;
            if (bx > ax) renderer_->fillRect(ax, lineY, bx - ax, lineHeight, wash);
        }
    }

    for (int i = 0; i < static_cast<int>(vls.size()); ++i) {
        float lineY = baseY + i * lineHeight;
        if (lineY + lineHeight < y) continue;
        if (lineY > y + h) break;
        if (vls[i].end > vls[i].start) {
            renderer_->drawText(lineStr(vls[i]), baseX, lineY + textY, fontRef, color);
        }
    }

    // ::selection color: repaint each line's selected run over the wash, at
    // the same measured offset the wash used so the glyphs land on themselves.
    // Skipped when the resolved color matches the base text color (a rule that
    // only sets background-color inherits the element's color), so the common
    // case doesn't double-draw anti-aliased edges.
    bromath::Color selColor;
    if (hasSel && selE > selS && !selStyle.empty() &&
        pseudoColor(selStyle, "color", selColor) &&
        (selColor.r != color.r || selColor.g != color.g ||
         selColor.b != color.b || selColor.a != color.a)) {
        for (int i = 0; i < static_cast<int>(vls.size()); ++i) {
            float lineY = baseY + i * lineHeight;
            if (lineY + lineHeight < y) continue;
            if (lineY > y + h) break;
            int ls = static_cast<int>(vls[i].start);
            int le = static_cast<int>(vls[i].end);
            int a = std::max(selS, ls);
            int b = std::min(selE, le);
            if (b <= a) continue;
            float ax = baseX + caretXInRun(text, vls[i].start, vls[i].end, static_cast<size_t>(a),
                                          fontRef, renderer_);
            renderer_->drawText(
                std::string_view(text).substr(static_cast<size_t>(a),
                                              static_cast<size_t>(b - a)),
                ax, lineY + textY, fontRef, selColor);
        }
    }

    if (focused_) {
        int cpos = std::clamp(sel_.caret, 0, static_cast<int>(val.size()));
        int cursorLine = detail::caretTextareaVisualLine(vls, cpos);

        float cursorX = baseX + caretXInRun(text, vls[cursorLine].start, vls[cursorLine].end,
                                           static_cast<size_t>(cpos), fontRef, renderer_);

        float cursorTop = baseY + cursorLine * lineHeight;
        float cursorBottom = cursorTop + lineHeight;
        renderer_->drawLine(cursorX, cursorTop, cursorX, cursorBottom, textColor, 1.0f);

        // IME preedit: thin underline under the provisional run, one segment
        // per visual line it spans, just below each line's baseline.
        if (comp_.active && comp_.length > 0 && !isPlaceholder) {
            const int n = static_cast<int>(text.size());
            const int ps = std::clamp(comp_.start, 0, n);
            const int pe = std::clamp(comp_.start + comp_.length, ps, n);
            for (int i = 0; pe > ps && i < static_cast<int>(vls.size()); ++i) {
                float lineY = baseY + i * lineHeight;
                if (lineY + lineHeight < y) continue;
                if (lineY > y + h) break;
                int a = std::max(ps, static_cast<int>(vls[i].start));
                int b = std::min(pe, static_cast<int>(vls[i].end));
                if (b <= a) continue;
                float ux0 = baseX + caretXInRun(text, vls[i].start, vls[i].end,
                                               static_cast<size_t>(a), fontRef,
                                               renderer_);
                float ux1 = baseX + caretXInRun(text, vls[i].start, vls[i].end,
                                               static_cast<size_t>(b), fontRef,
                                               renderer_);
                float uy = lineY + textY + 2.0f;
                renderer_->drawLine(ux0, uy, ux1, uy, textColor, 1.0f);
            }
        }
    }

    renderer_->restore();
}

} // namespace bro::layout
