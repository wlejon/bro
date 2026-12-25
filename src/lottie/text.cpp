// Text layers: characters laid in lines or along a path, and moved, turned and
// coloured one by one by the layer's animators.

#include "lottie/model.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace bro::lottie {

namespace {

constexpr float kRad = 0.017453292519943295f;

std::string capitals(std::string s) {
    for (size_t i = 0; i < s.size(); ++i) {
        const auto b = static_cast<unsigned char>(s[i]);
        if (b >= 'a' && b <= 'z') s[i] = static_cast<char>(b - 32);
        else if (b == 0xC3 && i + 1 < s.size()) {   // Latin-1's letters
            const auto n = static_cast<unsigned char>(s[i + 1]);
            if (n >= 0xA0 && n <= 0xBE && n != 0xB7) s[i + 1] = static_cast<char>(n - 32);
            ++i;
        }
    }
    return s;
}

size_t sequence(std::string_view s, size_t i) {
    const auto b = static_cast<unsigned char>(s[i]);
    const size_t n = b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
    return std::min(n, s.size() - i);
}

/// The file's own characters for `text`, or nothing where it lacks one.
std::optional<std::vector<Glyph>> ownGlyphs(const Animation& a, std::string_view text, const Font& f, float size) {
    std::vector<Glyph> out;
    for (size_t i = 0; i < text.size();) {
        const Character* found = nullptr;
        for (const Character& c : a.characters) {
            if (c.text.empty() || c.family != f.family || c.style != f.style || !text.substr(i).starts_with(c.text)) continue;
            if (!found || c.text.size() > found->text.size()) found = &c;
        }
        if (!found) return std::nullopt;
        const float k = size / 100;
        Glyph g;
        g.text = found->text;
        g.path = found->path.transformed(Matrix::scale(k, k));
        g.advance = found->width * k;
        g.space = found->text == " ";
        out.push_back(std::move(g));
        i += found->text.size();
    }
    return out;
}

/// How far a selector has unit `at` of `count`.
float chosen(const Selector& s, float frame, int at, int count) {
    if (!s.present) return 1;
    if (count <= 0) return 0;
    const float n = static_cast<float>(count), per = s.percent ? n / 100 : 1;
    const float offset = s.offset.one(frame) * per;
    float from = s.start.one(frame) * per + offset;
    float to = s.end.present() ? s.end.one(frame) * per + offset : n + offset;
    if (from > to) std::swap(from, to);
    const float amount = s.amount.one(frame, 100) / 100;
    const float high = std::clamp(s.easeHigh.one(frame) / 100, -1.0f, 1.0f), low = std::clamp(s.easeLow.one(frame) / 100, -1.0f, 1.0f);
    const Ease ease{high > 0 ? high : 0, high > 0 ? 0 : -high, low > 0 ? 1 : 1 + low, low > 0 ? 1 - low : 1};
    const float i = static_cast<float>(at), width = to - from;
    float k = 0;
    const auto ramp = [&] { return std::clamp(0.5f / width + (i - from) / width, 0.0f, 1.0f); };
    switch (s.shape) {
        case 2: k = ease.at(width == 0 ? (i >= to ? 1.0f : 0.0f) : ramp()); break;
        case 3: k = ease.at(width == 0 ? (i >= to ? 0.0f : 1.0f) : 1 - ramp()); break;
        case 4:
            if (width == 0) break;
            k = ramp();
            k = ease.at(k < 0.5f ? k * 2 : 2 - k * 2);
            break;
        case 5: {
            if (width == 0) break;
            const float x = std::clamp(i + 0.5f - from, 0.0f, width) - width / 2, r = width / 2;
            k = std::sqrt(std::max(0.0f, 1 - x * x / (r * r)));
            break;
        }
        case 6:
            if (width == 0) break;
            k = (1 + std::cos(3.14159265f + 6.2831853f * std::clamp(i + 0.5f - from, 0.0f, width) / width)) / 2;
            break;
        default:
            // How much of the unit lies in the range.
            k = ease.at(std::clamp(std::min(to, i + 1) - std::max(from, i), 0.0f, 1.0f));
            break;
    }
    return k * amount;
}

struct Letter {
    const Glyph* glyph;
    int line, word;
    int at, seen;            // among all, and among those that are not spaces
    float x = 0, tracking = 0;
};
struct Extent {
    float from = 1e30f, to = -1e30f;
    void take(float a, float b) { from = std::min(from, a), to = std::max(to, b); }
    float middle() const { return (from + to) / 2; }
    float half() const { return std::max(0.0f, (to - from) / 2); }
};

/// The units of an animator's selector: which of how many a letter is.
struct Units {
    int count = 0;
    std::vector<int> order;  // where they are taken in a random order
    int of(const Letter& l, int based) const {
        const int n = based == 2 ? l.seen : based == 3 ? l.word : based == 4 ? l.line : l.at;
        return order.empty() || n < 0 ? n : order[static_cast<size_t>(n)];
    }
};
void shuffle(std::vector<int>& v, int n) {
    v.resize(static_cast<size_t>(n));
    std::iota(v.begin(), v.end(), 0);
    uint32_t seed = 0x9E3779B9u;
    for (size_t i = v.size(); i > 1; --i) {
        seed = seed * 1664525u + 1013904223u;
        std::swap(v[i - 1], v[(seed >> 8) % i]);
    }
}

Color mixed(Color a, Color b, float k) { return {a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k, a.a}; }

}  // namespace

void layText(const Animation& a, TextDoc& d, const Outside& outside) {
    d.lines.clear();
    Font fallback;
    fallback.family = d.font;
    const Font* found = a.font(d.font);
    const Font& font = found ? *found : fallback;
    const std::string text = d.caps ? capitals(d.text) : d.text;
    size_t start = 0;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i < text.size() && text[i] != '\r' && text[i] != '\n' && text[i] != '\x03') continue;
        const std::string_view line = std::string_view(text).substr(start, i - start);
        if (i + 1 < text.size() && text[i] == '\r' && text[i + 1] == '\n') ++i;
        start = i + 1;
        std::vector<Glyph> glyphs;
        if (!line.empty()) {
            if (auto own = ownGlyphs(a, line, font, d.size)) glyphs = std::move(*own);
            else if (outside.shape) glyphs = outside.shape(line, font, d.size);
        }
        if (!d.box) {
            d.lines.push_back(std::move(glyphs));
            continue;
        }
        // Broken at spaces to fit its box; a space that ends a line hangs.
        const float track = d.tracking / 1000 * d.size;
        std::vector<Glyph> now;
        float pen = 0;
        size_t word = 0;   // where the last word of `now` starts
        for (Glyph& g : glyphs) {
            const float step = g.advance + track;
            if (!g.space && pen + g.advance > d.box->width() + 0.01f && word > 0) {
                std::vector<Glyph> rest(std::make_move_iterator(now.begin() + static_cast<ptrdiff_t>(word)), std::make_move_iterator(now.end()));
                now.resize(word);
                d.lines.push_back(std::move(now));
                now = std::move(rest);
                word = 0;
                pen = 0;
                for (const Glyph& k : now) pen += k.advance + track;
            }
            pen += step;
            const bool space = g.space;
            now.push_back(std::move(g));
            if (space) word = now.size();
        }
        d.lines.push_back(std::move(now));
    }
}

void drawText(gfx::Canvas& canvas, const Animation& a, const Layer& layer, float frame, float alpha) {
    const Text& t = layer.text;
    if (t.docs.empty()) return;
    const TextDoc& d = t.docs[std::min(spanAt(t.keys, frame).key, t.docs.size() - 1)];

    std::vector<Letter> letters;
    int words = 0, seen = 0;
    bool inWord = false;
    for (size_t n = 0; n < d.lines.size(); ++n) {
        inWord = false;
        for (const Glyph& g : d.lines[n]) {
            if (!g.space && !inWord) ++words;
            inWord = !g.space;
            letters.push_back({&g, static_cast<int>(n), std::max(0, words - 1), static_cast<int>(letters.size()), g.space ? -1 : seen, 0, 0});
            if (!g.space) ++seen;
        }
    }
    if (letters.empty()) return;

    std::vector<Units> units(t.animators.size());
    for (size_t k = 0; k < units.size(); ++k) {
        const Selector& s = t.animators[k].selector;
        units[k].count = s.based == 2 ? seen : s.based == 3 ? words : s.based == 4 ? static_cast<int>(d.lines.size()) : static_cast<int>(letters.size());
        if (s.random) shuffle(units[k].order, units[k].count);
    }
    const auto amount = [&](size_t animator, const Letter& l) {
        const Selector& s = t.animators[animator].selector;
        const int at = units[animator].of(l, s.based);
        return at < 0 ? 0.0f : chosen(s, frame, at, units[animator].count);
    };

    // Along the lines.
    const bool along = t.along >= 0 && t.along < static_cast<int>(layer.masks.size());
    std::optional<gfx::PathMeasure> way;
    if (along) {
        Curve c = layer.masks[static_cast<size_t>(t.along)].path.at(frame);
        if (t.reversed) reverse(c);
        gfx::Path p;
        append(p, c, {});
        way.emplace(p);
    }
    const float track = d.tracking / 1000 * d.size;
    std::vector<Extent> byWord(static_cast<size_t>(std::max(1, words))), byLine(d.lines.size());
    Extent all;
    for (size_t i = 0; i < letters.size();) {
        size_t end = i;
        float pen = 0, width = 0;
        for (; end < letters.size() && letters[end].line == letters[i].line; ++end) {
            Letter& l = letters[end];
            l.tracking = track;
            for (size_t k = 0; k < t.animators.size(); ++k)
                if (t.animators[k].tracking.present()) l.tracking += t.animators[k].tracking.one(frame) * amount(k, l);
            l.x = pen;
            if (!l.glyph->space) width = pen + l.glyph->advance;
            pen += l.glyph->advance + l.tracking;
        }
        const float room = way ? way->length() : d.box ? d.box->width() : 0;
        const float shift = (d.justify == 1 ? room - width : d.justify == 2 ? (room - width) / 2 : 0) + (d.box && !way ? d.box->left : 0) +
                            (way ? t.firstMargin.one(frame) : 0);
        for (; i < end; ++i) {
            Letter& l = letters[i];
            l.x += shift;
            if (l.glyph->space) continue;
            byWord[static_cast<size_t>(l.word)].take(l.x, l.x + l.glyph->advance);
            byLine[static_cast<size_t>(l.line)].take(l.x, l.x + l.glyph->advance);
            all.take(l.x, l.x + l.glyph->advance);
        }
    }
    const Font* font = a.font(d.font);
    const float top = (d.box ? d.box->top + (font ? font->ascent : 75) / 100 * d.size : 0) - d.shift;
    const Point align = t.alignment.point(frame);

    const auto paint = [&](const gfx::Path& p, const std::optional<Color>& fill, const std::optional<Color>& stroke, float width, float shown) {
        const auto one = [&](const std::optional<Color>& c, bool stroked) {
            if (!c || (stroked && !(width > 0))) return;
            gfx::Paint k;
            k.color = *c;
            k.color.a = std::clamp(shown, 0.0f, 1.0f);
            if (stroked) k.stroke = gfx::Stroke{width, 4, gfx::Stroke::Cap::Butt, gfx::Stroke::Join::Round, {}, 0};
            canvas.drawPath(p, k);
        };
        if (!d.strokeOver) one(stroke, true);
        one(fill, false);
        if (d.strokeOver) one(stroke, true);
    };

    if (t.animators.empty() && !way) {
        gfx::Path whole;
        for (const Letter& l : letters)
            whole.addPath(l.glyph->path, Matrix::translate(l.x, top + static_cast<float>(l.line) * d.lineHeight));
        if (!whole.empty()) paint(whole, d.fill, d.stroke, d.strokeWidth, alpha);
        return;
    }

    for (const Letter& l : letters) {
        if (l.glyph->path.empty()) continue;
        const Extent own{l.x, l.x + l.glyph->advance};
        const Extent& about = t.grouping == 2 ? byWord[static_cast<size_t>(l.word)] : t.grouping == 3 ? byLine[static_cast<size_t>(l.line)] : t.grouping == 4 ? all : own;
        const float y = top + static_cast<float>(l.line) * d.lineHeight;
        const Point middle{about.middle() + align.x / 100 * about.half(), y + align.y / 100 * d.size};

        Point move, anchor, grow{1, 1};
        float turn = 0, skew = 0, axis = 0, shown = alpha, width = d.strokeWidth;
        std::optional<Color> fill = d.fill, stroke = d.stroke;
        for (size_t n = 0; n < t.animators.size(); ++n) {
            const Animator& m = t.animators[n];
            const float k = amount(n, l);
            if (k == 0) continue;
            move = move + m.position.point(frame) * k;
            anchor = anchor + m.anchor.point(frame) * k;
            const Point s = m.scale.point(frame, {100, 100});
            grow.x *= 1 + (s.x / 100 - 1) * k;
            grow.y *= 1 + (s.y / 100 - 1) * k;
            turn += m.rotation.one(frame) * k;
            skew += m.skew.one(frame) * k;
            axis += m.skewAxis.one(frame) * k;
            if (m.opacity.present()) shown *= 1 + (m.opacity.one(frame) / 100 - 1) * k;
            if (m.fill.present()) fill = fill ? mixed(*fill, m.fill.color(frame), k) : m.fill.color(frame);
            if (m.stroke.present()) stroke = stroke ? mixed(*stroke, m.stroke.color(frame), k) : m.stroke.color(frame);
            width += m.strokeWidth.one(frame) * k;
        }
        if (!(shown > 0)) continue;

        Matrix place = Matrix::translate(middle.x, middle.y);
        if (way) {
            Point on, ahead;
            const float half = l.glyph->advance / 2;
            if (l.x + half < 0 || l.x + half > way->length() || !way->at(l.x + half, on, ahead)) continue;
            place = Matrix::translate(on.x, on.y);
            if (!t.upright) place = place * Matrix::rotate(std::atan2(ahead.y, ahead.x));
        }
        place = place * Matrix::translate(move.x, move.y);
        if (turn != 0) place = place * Matrix::rotate(turn * kRad);
        if (skew != 0) {
            Matrix shear;
            shear.c = -std::tan(std::clamp(skew, -89.9f, 89.9f) * kRad);
            place = place * Matrix::rotate(-axis * kRad) * shear * Matrix::rotate(axis * kRad);
        }
        place = place * Matrix::scale(grow.x, grow.y) * Matrix::translate(-anchor.x, -anchor.y);
        place = place * (way ? Matrix::translate(-l.glyph->advance / 2, y - top - d.shift) : Matrix::translate(l.x - middle.x, y - middle.y));
        canvas.save();
        canvas.concat(place);
        paint(l.glyph->path, fill, stroke, width, shown);
        canvas.restore();
    }
}

}  // namespace bro::lottie
