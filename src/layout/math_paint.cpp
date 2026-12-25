#include "layout/math_paint.h"

#include "render/math_font.h"
#include "render/text_blob.h"

#include <algorithm>
#include <cmath>

namespace bro::layout {

void paintMath(render::Renderer* renderer, const htmlayout::layout::math::MathPaint& paint, bromath::Color color,
               float x, float y) {
    if (!renderer) return;
    if (const auto* font = dynamic_cast<const render::MathFont*>(paint.font.get())) {
        // The glyphs as they are go in one blob; one that is scaled or
        // mirrored is drawn under its own transform.
        render::TextBlob plain;
        render::TextBlob::Run run;
        run.font = font->font();
        const auto add = [&](render::TextBlob& blob, render::TextBlob::Run& to, uint32_t id, float gx, float gy) {
            const auto ink = font->ink(id);
            const gfx::Rect mark{gx + ink.left, gy - ink.ascent, gx + ink.right, gy + ink.descent};
            blob.bounds = to.glyphs.empty()
                              ? mark
                              : gfx::Rect{std::min(blob.bounds.left, mark.left), std::min(blob.bounds.top, mark.top),
                                          std::max(blob.bounds.right, mark.right), std::max(blob.bounds.bottom, mark.bottom)};
            to.glyphs.push_back(static_cast<uint16_t>(id));
            to.at.push_back({gx, gy});
        };
        const auto draw = [&](render::TextBlob& blob, render::TextBlob::Run&& of, float bx, float by) {
            blob.bounds = blob.bounds.outset(1, 1);
            blob.runs.push_back(std::move(of));
            renderer->drawTextBlob(&blob, bx, by, color, 0);
        };
        for (const auto& g : paint.glyphs) {
            if (g.sx == 1 && g.sy == 1) {
                add(plain, run, g.id, g.x, g.y);
                continue;
            }
            render::TextBlob one;
            render::TextBlob::Run alone;
            alone.font = font->font();
            add(one, alone, g.id, 0, 0);
            renderer->save();
            renderer->translate(x + g.x, y + g.y);
            renderer->scale(g.sx, g.sy);
            draw(one, std::move(alone), 0, 0);
            renderer->restore();
        }
        if (!run.glyphs.empty()) draw(plain, std::move(run), x, y);
    }
    for (const auto& r : paint.rules) {
        // A thin rule lies on whole pixels, at least one of them.
        float left = x + r.x, top = y + r.y, width = r.width, height = r.height;
        if (height <= width) {
            const float middle = top + height / 2;
            height = std::max(1.0f, std::round(height));
            top = std::round(middle - height / 2);
        } else {
            const float middle = left + width / 2;
            width = std::max(1.0f, std::round(width));
            left = std::round(middle - width / 2);
        }
        renderer->fillRect(left, top, width, height, color);
    }
    for (const auto& l : paint.lines) renderer->drawLine(x + l.x1, y + l.y1, x + l.x2, y + l.y2, color, l.thickness);
    for (const auto& e : paint.ellipses)
        renderer->drawEllipse(x + e.cx, y + e.cy, e.rx, e.ry, bromath::Color{0, 0, 0, 0}, color, e.thickness);
}

} // namespace bro::layout
