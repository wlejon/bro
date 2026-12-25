// Text: glyphs of embedded fonts where their colour is one, their outlines (and
// the glyphs again, unseen, to be selected) where it is not.

#include "pdf/write/content.h"
#include "pdf/write/painter.h"

#include "gfx/cpu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace bro::pdf::write {

namespace {

// How much wider gfx::bolder draws a glyph that is not bold where one was asked for.
float boldness(float size) {
    const float t = std::clamp((size - 9) / (36 - 9), 0.0f, 1.0f);
    return size * (1 / 24.0f + t * (1 / 32.0f - 1 / 24.0f));
}

// A show of glyphs being put together: [<...> adjust <...>] TJ.
struct Line {
    std::string items, codes;
    void code(uint16_t c, bool wide) {
        char buf[8];
        std::snprintf(buf, sizeof buf, wide ? "%04X" : "%02X", unsigned(c));
        codes += buf;
    }
    void adjust(int thousandths) {
        flush();
        items += std::to_string(thousandths) + " ";
    }
    void flush() {
        if (codes.empty()) return;
        items += "<" + codes + "> ";
        codes.clear();
    }
    void show(std::string& out) {
        flush();
        if (!items.empty()) out += "[ " + items + "] TJ\n";
        items.clear();
    }
};

} // namespace

void Painter::showText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y, Show show,
                       const gfx::Paint& paint) {
    std::string& o = out();
    size_t index = 0, group = 0;   // of the glyph over all runs, and its place in `texts`
    bool begun = false, rounded = false;
    int mode = 0;
    const auto begin = [&] {
        if (!begun) o += "BT\n";
        begun = true;
    };
    std::string pending;           // the operators of a text's end, once its glyphs are written
    for (const render::TextBlob::Run& run : blob.runs) {
        const gfx::Font& font = run.font;
        if (!font.face || !(font.size > 0) || font.scaleX == 0) {
            index += run.glyphs.size();
            continue;
        }
        // From text space, y up, one glyph at its origin, to the page.
        const gfx::Matrix upright = now_.matrix * gfx::Matrix{font.scaleX, 0, font.skewX, 1, 0, 0} * gfx::Matrix{1, 0, 0, -1, 0, 0};
        const bool bold = font.bold && show == Show::Filled;
        const int wanted = show == Show::Unseen ? 3 : bold ? 2 : 0;
        if (bold) {
            useStroke(paint.color);
            begin();
            o += num(boldness(font.size) * now_.matrix.meanScale()) + " w 1 j\n";
            rounded = true;
        }
        int current = -1;          // the font set
        Line line;
        bool placed = false;       // a line is under way, from `from`
        gfx::Point from;
        double pen = 0;            // in text space, from there
        for (size_t k = 0; k < run.glyphs.size(); ++k, ++index) {
            while (group < texts.size() && index >= texts[group].first + texts[group].count) ++group;
            const bool named = group < texts.size() && index >= texts[group].first;
            const GlyphText* const of = named ? &texts[group] : nullptr;
            const bool first = !of || index == of->first, last = !of || index + 1 == of->first + of->count;
            const std::string looked = of ? std::string() : pool_.fonts.textOf(font.face, run.glyphs[k]);
            const std::string_view text = of ? (first ? std::string_view(of->text) : std::string_view()) : std::string_view(looked);

            const Fonts::Code code = pool_.fonts.code(font.face, run.glyphs[k], text, show == Show::Unseen);
            // Glyphs that together are one text, or one that has stood for
            // another before, say so themselves.
            const bool says = first && !text.empty() && (code.text != text || (of && of->count > 1));
            const gfx::Point at = run.at[k];
            const double want = placed ? double(at.x - from.x) / font.scaleX : 0;
            const bool moved = !placed || code.font != current || std::fabs(at.y - from.y) > 1e-3f || says ||
                               std::fabs(want - pen) > 1000 * double(font.size);
            if (moved) {
                begin();
                line.show(o);
                if (!pending.empty()) o += std::exchange(pending, {});
                if (mode != wanted) {
                    o += std::to_string(wanted) + " Tr\n";
                    mode = wanted;
                }
                if (says) {
                    o += "/Span << /ActualText " + hexString("\xFE\xFF" + utf16be(text)) + " >> BDC\n";
                    pending = "EMC\n";
                }
                if (code.font != current) {
                    current = code.font;
                    const int object = pool_.fonts.object(current);
                    stream().fonts.insert(object);
                    o += "/F" + std::to_string(object) + " " + num(font.size) + " Tf\n";
                }
                gfx::Matrix m = upright;
                const gfx::Point origin = now_.matrix.map(gfx::Point{x + at.x, y + at.y});
                m.e = origin.x;
                m.f = origin.y;
                putMatrix(o, m);
                o += "Tm\n";
                from = at;
                pen = 0;
                placed = true;
            } else {
                const int adjust = int(std::lround((pen - want) * 1000 / font.size));
                if (adjust != 0) {
                    line.adjust(adjust);
                    pen -= adjust * double(font.size) / 1000;
                }
            }
            line.code(code.code, code.wide);
            pen += code.width * double(font.size) / 1000;
            if (last && !pending.empty()) {
                line.show(o);
                o += std::exchange(pending, {});
                placed = false;
            }
        }
        if (placed) line.show(o);
        if (!pending.empty()) o += std::exchange(pending, {});
    }
    if (mode != 0) o += "0 Tr\n";
    if (rounded) o += "0 j\n";
    if (begun) o += "ET\n";
}

void Painter::drawText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y,
                       const gfx::Paint& given, bool selectable) {
    const gfx::Paint paint = inked(given);
    mirror([&](gfx::Canvas& c) { render::drawTextBlob(c, blob, x, y, paint); });
    if (blob.runs.empty()) return;
    // On the page its baseline is on, and on no other.
    const float baseline = now_.matrix.map(gfx::Point{x, y}).y;
    const bool here = baseline >= lineTop_ && baseline < lineBottom_;
    gfx::Rect bounds = blob.bounds.empty() ? gfx::Rect{0, -1, 1, 1} : blob.bounds;
    bounds = bounds.offset(x, y);
    const Marked mark(*this, selectable ? subject_ : 0);
    if (rastering()) {
        if (here && selectable && paint.blur <= 0 && !now_.matrix.perspective() && now_.matrix.determinant() != 0 && shows(bounds))
            showText(blob, texts, x, y, Show::Unseen, paint);
        return;
    }
    if (!here || now_.matrix.determinant() == 0) return;
    if (paint.blur > 0) {
        const gfx::Rect soft = bounds.outset(paint.blur * 3, paint.blur * 3);
        if (paint.color.a > 0 && shows(soft))
            picture(now_.matrix.map(soft), blurScale(paint.blur), paint,
                    [&](gfx::Canvas& c, const gfx::Paint& p) { render::drawTextBlob(c, blob, x, y, p); });
        return;
    }
    if (!shows(bounds.outset(paint.stroke ? paint.stroke->width : 0, paint.stroke ? paint.stroke->width : 0))) return;

    const bool plain = !paint.shader && !paint.stroke && paint.color.a > 0;
    bool coloured = false;
    for (const render::TextBlob::Run& run : blob.runs) coloured = coloured || (run.font.face && run.font.face->colored());
    if (plain && !coloured) {
        useState(paint.color.a, paint.blend);
        useFill(paint.color);
        showText(blob, texts, x, y, Show::Filled, paint);
        return;
    }
    if (paint.color.a > 0) {
        gfx::Path all;
        useState(paint.color.a, paint.blend);
        for (const render::TextBlob::Run& run : blob.runs) {
            if (!run.font.face) continue;
            gfx::Font smooth = run.font;
            smooth.hint = gfx::Hint::None;
            for (size_t k = 0; k < run.glyphs.size(); ++k) {
                const gfx::Point at{x + run.at[k].x, y + run.at[k].y};
                if (drawColourGlyph(run.font, run.glyphs[k], at, paint.color)) continue;
                all.addPath(smooth.outline(run.glyphs[k]), gfx::Matrix::translate(at.x, at.y));
            }
        }
        draw(all, paint);
    }
    if (selectable) showText(blob, texts, x, y, Show::Unseen, paint);
}

} // namespace bro::pdf::write
