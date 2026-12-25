// Text operators: where each glyph goes, drawn or noted or both.

#include "pdf/read/interp.h"
#include "pdf/read/vectors.h"

#include <algorithm>
#include <cmath>

namespace bro::pdf::read {

std::shared_ptr<Font> Interpreter::fontOf(const Object& dict) {
    const int num = dict.ref().num;
    if (num) {
        if (const auto it = doc_.fonts.find(num); it != doc_.fonts.end()) return it->second;
    }
    for (const auto& [o, f] : unnumbered_) if (!num && &o.dict() == &dict.dict()) return f;
    std::shared_ptr<Font> f = Font::load(doc_, dict);
    if (num) {
        if (doc_.fonts.size() > 500) doc_.fonts.clear();
        doc_.fonts[num] = f;
    } else if (unnumbered_.size() < 500) {
        unnumbered_.emplace_back(dict, f);
    }
    return f;
}

void Interpreter::textOperator(const std::string& op, const std::vector<Object>& a, const Object& resources) {
    const auto n = [&](size_t i) { return number(a, i); };
    const auto nextLine = [&](float x, float y) { tm_ = lm_ = lm_ * gfx::Matrix::translate(x, y); };
    if (op == "BT") {
        tm_ = lm_ = {};
    } else if (op == "ET") {
        endText();
    } else if (op == "Tf") {
        if (a.size() < 2) return;
        const Object fonts = doc_.at(resources, "Font");
        const Object& f = fonts.dict()[a[0].text()];
        // One that is not there still says something: the default face stands in.
        if (!f.isNull() || !s_.font) s_.font = fontOf(f);
        s_.size = n(1);
    } else if (op == "Tc") {
        s_.charSpace = n(0);
    } else if (op == "Tw") {
        s_.wordSpace = n(0);
    } else if (op == "Tz") {
        s_.across = n(0) / 100;
    } else if (op == "TL") {
        s_.leading = n(0);
    } else if (op == "Ts") {
        s_.rise = n(0);
    } else if (op == "Tr") {
        s_.mode = std::clamp(static_cast<int>(n(0)), 0, 7);
    } else if (op == "Td") {
        nextLine(n(0), n(1));
    } else if (op == "TD") {
        s_.leading = -n(1);
        nextLine(n(0), n(1));
    } else if (op == "Tm") {
        if (a.size() >= 6) tm_ = lm_ = {n(0), n(1), n(2), n(3), n(4), n(5)};
    } else if (op == "T*") {
        nextLine(0, -s_.leading);
    } else if (op == "Tj") {
        if (!a.empty()) showText(a[0].text(), resources);
    } else if (op == "'") {
        nextLine(0, -s_.leading);
        if (!a.empty()) showText(a.back().text(), resources);
    } else if (op == "\"") {
        s_.wordSpace = n(0);
        s_.charSpace = n(1);
        nextLine(0, -s_.leading);
        if (a.size() >= 3) showText(a[2].text(), resources);
    } else if (op == "TJ") {
        if (a.empty()) return;
        for (const Object& o : a[0].items()) {
            if (o.isString()) showText(o.text(), resources);
            else if (o.isNumber() && s_.font) {
                const float by = -static_cast<float>(std::clamp(o.number(), -1e6, 1e6)) / 1000 * s_.size;
                tm_ = tm_ * (s_.font->vertical() ? gfx::Matrix::translate(0, by) : gfx::Matrix::translate(by * s_.across, 0));
            }
        }
    }
}

void Interpreter::showText(const std::string& s, const Object& resources) {
    if (!s_.font) return;
    const std::shared_ptr<Font> font = s_.font;   // a Type 3 glyph may change it
    gfx::Path run;
    int since = 0;
    const auto flush = [&] {
        if (run.empty()) return;
        const int mode = s_.mode;
        if (drawing() && !textless_) {
            if (mode == 0 || mode == 2 || mode == 4 || mode == 6) fillPath(run, resources);
            if (mode == 1 || mode == 2 || mode == 5 || mode == 6) strokePath(run, resources);
        }
        if (mode >= 4) textClip_.addPath(run, s_.ctm);
        run.clear();
    };
    for (size_t at = 0; at < s.size();) {
        if (!(++since & 63) && doc_.budget.spent()) break;
        const Font::Char c = font->next(s, at);
        showGlyph(c, resources, run);
        const float space = s_.charSpace + (c.space ? s_.wordSpace : 0);
        tm_ = tm_ * (font->vertical() ? gfx::Matrix::translate(0, c.width * s_.size + space)
                                      : gfx::Matrix::translate((c.width * s_.size + space) * s_.across, 0));
        if (run.points().size() > 20'000) flush();
    }
    flush();
}

void Interpreter::showGlyph(const Font::Char& c, const Object& resources, gfx::Path& run) {
    Font& font = *s_.font;
    const gfx::Matrix place = tm_ * gfx::Matrix{s_.size * s_.across, 0, 0, s_.size, 0, s_.rise};
    if (collected_ && !hidden_) note(c, place, c.width);
    if (!canvas_ || hidden_) return;
    if (font.type3()) {
        const Object glyph = font.glyphStream(c.code);
        if (!glyph.isStream() || s_.mode == 3 || depth_ >= 6 || textless_) return;
        const Bytes code = doc_.bytes(glyph);
        Collected* const collected = std::exchange(collected_, nullptr);   // it is one character, whatever it is drawn with
        const Object own = font.resources();
        const gfx::Matrix parent = parent_;
        pushState();
        s_.ctm = s_.ctm * place * font.glyphMatrix();
        s_.line = s_.fill;
        s_.stroke = gfx::Stroke{1, 10};
        parent_ = s_.ctm;
        toCanvas();
        // What it is drawn in stays the text's unless it begins by saying otherwise (d0).
        this->run(code, own.isDict() ? own : resources);
        popState();
        parent_ = parent;
        collected_ = collected;
        toCanvas();
        return;
    }
    if (s_.mode == 3) return;
    const gfx::Path& outline = font.outline(c);
    if (outline.empty()) return;
    run.addPath(outline, font.vertical() ? place * gfx::Matrix::translate(-c.origin.x, -c.origin.y) : place);
}

void Interpreter::note(const Font::Char& c, const gfx::Matrix& place, float width) {
    if (collected_->glyphs.size() > 5'000'000) return;
    const gfx::Matrix m = s_.ctm * place;
    const Font& font = *s_.font;
    Glyph g;
    g.text = font.text(c);
    // A letter that no one can name, or only this font, is kept as its outline.
    const bool named = !g.text.empty() && std::none_of(g.text.begin(), g.text.end(), [](char32_t t) { return t < 0x20 || (t >= 0xE000 && t < 0xF900); });
    if (vectors_ && !named && s_.mode != 3 && s_.mode != 7 && !font.type3()) {
        gfx::Paint paint;
        paint.color = s_.fill.rgb.withAlpha(s_.fillAlpha);
        const gfx::Path& outline = s_.font->outline(c);
        if (!outline.empty()) recordPath(outline.transformed(font.vertical() ? place * gfx::Matrix::translate(-c.origin.x, -c.origin.y) : place), paint);
    }
    if (g.text.empty()) return;
    const gfx::Point up = m.mapVector({0, 1});
    g.size = up.length();
    const gfx::Point along = font.vertical() ? m.mapVector({0, -1}) : m.mapVector({1, 0});
    const float unit = along.length();
    if (!(g.size > 0.01f) || !(unit > 0.001f) || !std::isfinite(g.size + unit)) return;
    g.along = along * (1 / unit);
    g.at = m.map(gfx::Point{0, 0});
    g.width = std::fabs(width) * unit;
    if (font.vertical()) {   // a column: its line runs down the middle
        g.ascent = g.size / 2;
        g.descent = -g.size / 2;
    } else {
        // What stands on the baseline, less what the letters lean.
        const float height = std::fabs(gfx::cross(g.along, up));
        g.size = height > 0.01f ? height : g.size;
        g.ascent = font.ascent() * g.size;
        g.descent = font.descent() * g.size;
    }
    g.hidden = s_.mode == 3;
    g.mark = mark_;
    if (width < 0 && !font.vertical()) {
        g.at = g.at - g.along * g.width;
    }
    int i = 0;
    for (; i < static_cast<int>(collected_->fonts.size()); ++i) if (collected_->fonts[static_cast<size_t>(i)].font == &font) break;
    if (i == static_cast<int>(collected_->fonts.size())) {
        if (i >= 4096) return;
        collected_->fonts.push_back({&font, font.name(), font.bold(), font.italic()});
        kept_.push_back(s_.font);
    }
    g.font = i;
    if (vectors_ && named && !g.hidden && s_.mode != 7) {
        const bool lined = s_.mode == 1 || s_.mode == 5;
        const Ink& ink = lined ? s_.line : s_.fill;
        // A pattern in the letters is not kept: they are black.
        const gfx::Color color = ink.space->kind == ColorSpace::Kind::Pattern ? gfx::Color{} : ink.rgb;
        std::string text;
        for (const char32_t t : g.text) appendUtf8(text, t);
        vectors_->letter(g, text, collected_->fonts[static_cast<size_t>(i)], color.withAlpha(lined ? s_.lineAlpha : s_.fillAlpha), s_.blend, s_.clip, maskNumber());
    }
    collected_->glyphs.push_back(std::move(g));
}

void Interpreter::endText() {
    if (textClip_.empty()) return;
    recordClip(textClip_, {});
    if (canvas_) {
        canvas_->setMatrix(view_);
        canvas_->clipPath(textClip_);
        toCanvas();
    }
    textClip_.clear();
}

} // namespace bro::pdf::read
