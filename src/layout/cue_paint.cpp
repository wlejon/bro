#include "layout/cue_paint.h"

#include "layout/css_shadow.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string_view>
#include <utility>

namespace bro::layout {

using bromath::Color;
using render::FontRef;
using render::LineMetrics;
using render::Renderer;
using render::TextDirection;
namespace bidi = render::bidi;

namespace {

/// The character at `at`, which goes past it.
char32_t nextChar(std::string_view s, size_t& at) {
    const auto byte = [&](size_t i) { return i < s.size() ? static_cast<unsigned char>(s[i]) : 0u; };
    const unsigned first = byte(at);
    int more = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : first >= 0xC0 ? 1 : 0;
    char32_t c = more == 3 ? first & 0x07 : more == 2 ? first & 0x0F : more == 1 ? first & 0x1F : first;
    ++at;
    for (; more > 0 && (byte(at) & 0xC0) == 0x80; --more, ++at) c = (c << 6) | (byte(at) & 0x3F);
    return c;
}

/// A character that stands by itself: lines may break beside it, and a vertical line keeps it upright.
bool isIdeograph(char32_t c) {
    return (c >= 0x1100 && c <= 0x11FF) || (c >= 0x2E80 && c <= 0xA4CF) || (c >= 0xAC00 && c <= 0xD7AF) ||
           (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) || (c >= 0xFF00 && c <= 0xFFEF) ||
           (c >= 0x1F300 && c <= 0x1FAFF) || (c >= 0x20000 && c <= 0x3FFFF);
}

/// What no line begins with.
bool isClosing(char32_t c) {
    static constexpr std::u32string_view kClosing =
        U"!),.:;?]}\u2019\u201D\u3001\u3002\u3005\u3009\u300B\u300D\u300F\u3011\u3015\u3017"
        U"\u3041\u3043\u3045\u3047\u3049\u3063\u3083\u3085\u3087\u30A1\u30A3\u30A5\u30A7\u30A9\u30C3\u30E3\u30E5\u30E7\u30FC"
        U"\uFF01\uFF09\uFF0C\uFF0E\uFF1A\uFF1B\uFF1F\uFF3D\uFF5D";
    return kClosing.find(c) != std::u32string_view::npos;
}
bool isOpening(char32_t c) {
    static constexpr std::u32string_view kOpening =
        U"([{\u2018\u201C\u3008\u300A\u300C\u300E\u3010\u3014\u3016\uFF08\uFF3B\uFF5B";
    return kOpening.find(c) != std::u32string_view::npos;
}

Color faded(Color c, float opacity) {
    c.a *= opacity;
    return c;
}

bool overlap(float a, float aSize, float b, float bSize) {
    constexpr float kTouch = 0.5f;
    return a + kTouch < b + bSize && b + kTouch < a + aSize;
}

}  // namespace

FontRef CueOverlay::fontOf(const CueRun& run) const {
    FontRef f;
    f.family = run.family;
    f.size = std::max(1.0f, sizeOf(run));
    f.weight = run.weight;
    f.italic = run.italic;
    return f;
}

// ---- lines -----------------------------------------------------------------

void CueOverlay::addLine(Renderer& r, Placed& p, const std::string& text, size_t from, size_t to,
                         const std::vector<uint32_t>& runOf, const std::vector<bidi::Level>& levels, bool rtl) const {
    const Cue& cue = *p.cue;
    const bool vertical = cue.vertical != Cue::Vertical::None;
    if (!cue.keepSpaces)
        while (to > from && (text[to - 1] == ' ' || text[to - 1] == '\t')) --to;

    Line line;
    line.rtl = rtl;
    const LineMetrics own = LineMetrics::from(r.measureText("x", fontOf(cue.runs[0])));
    float ascent = own.ascent, descent = own.descent, overHeight = 0;

    for (size_t at = from; at < to;) {
        Piece piece;
        piece.run = runOf[at];
        piece.level = levels[at];
        const CueRun& run = cue.runs[piece.run];
        piece.ruby = run.ruby;
        size_t end = at;
        piece.upright = vertical && isIdeograph(nextChar(text, end));
        while (!piece.upright && end < to && runOf[end] == piece.run && levels[end] == piece.level) {
            size_t after = end;
            if (const char32_t c = nextChar(text, after); vertical && isIdeograph(c)) break;
            end = after;
        }
        end = std::min(end, to);
        piece.text = text.substr(at, end - at);
        const TextDirection direction = (piece.level & 1) ? TextDirection::RTL : TextDirection::LTR;
        const render::TextMetrics tm = r.measureText(piece.text, fontOf(run), direction);
        const LineMetrics lm = LineMetrics::from(tm);
        piece.width = piece.upright ? sizeOf(run) : tm.width;
        ascent = std::max(ascent, lm.ascent);
        descent = std::max(descent, lm.descent);
        line.pieces.push_back(std::move(piece));
        at = end;
    }

    if (line.pieces.size() > 1) {
        std::vector<bidi::Level> order;
        for (const Piece& piece : line.pieces) order.push_back(piece.level);
        std::vector<Piece> visual;
        for (const int32_t i : bidi::reorderVisual(order)) visual.push_back(std::move(line.pieces[static_cast<size_t>(i)]));
        line.pieces = std::move(visual);
    }

    float at = 0;
    for (size_t i = 0; i < line.pieces.size();) {
        const int ruby = line.pieces[i].ruby;
        size_t end = i + 1;
        float width = line.pieces[i].width;
        for (; ruby > 0 && end < line.pieces.size() && line.pieces[end].ruby == ruby; ++end) width += line.pieces[end].width;
        Over over;
        if (ruby > 0) {
            for (size_t k = 0; k < cue.runs.size(); ++k) {
                if (cue.runs[k].ruby != -ruby) continue;
                if (over.text.empty()) over.run = k;
                over.text += cue.runs[k].text;
            }
        }
        float pad = 0;
        if (!over.text.empty()) {
            const render::TextMetrics tm = r.measureText(over.text, fontOf(cue.runs[over.run]));
            over.width = tm.width;
            pad = std::max(0.0f, (over.width - width) / 2);
            over.at = at + pad + (width - over.width) / 2;
            overHeight = std::max(overHeight, LineMetrics::from(tm).lineHeight());
            line.over.push_back(std::move(over));
        }
        at += pad;
        for (; i < end; ++i) {
            line.pieces[i].at = at;
            at += line.pieces[i].width;
        }
        at += pad;
    }
    line.width = at;

    float height = ascent + descent, lead = 0;
    if (cue.lineTimes > 0 || cue.linePx > 0) {
        const float asked = cue.lineTimes * sizeOf(cue.runs[0]) + cue.linePx;
        lead = (asked - height) / 2;
        height = asked;
    }
    line.base = overHeight + lead + ascent;
    line.overBase = line.base - ascent - overHeight * 0.2f;
    line.height = std::max(1.0f, std::ceil(height + overHeight));   // whole, so that backgrounds meet

    const float free = p.extent - line.width;
    Cue::Side side = cue.align;
    if (side == Cue::Side::Start) side = rtl ? Cue::Side::Right : Cue::Side::Left;
    if (side == Cue::Side::End) side = rtl ? Cue::Side::Left : Cue::Side::Right;
    line.left = side == Cue::Side::Left ? 0 : side == Cue::Side::Right ? free : free / 2;
    p.thick += line.height;
    p.lines.push_back(std::move(line));
}

void CueOverlay::setLines(Renderer& r, Placed& p) const {
    const Cue& cue = *p.cue;
    // The text of all the runs but the ruby, white space as `pre-line` has it.
    std::string text;
    std::vector<uint32_t> runOf;
    const auto put = [&](char c, size_t run) {
        text.push_back(c);
        runOf.push_back(static_cast<uint32_t>(run));
    };
    for (size_t i = 0; i < cue.runs.size(); ++i) {
        if (cue.runs[i].ruby < 0) continue;
        for (const char c : cue.runs[i].text) {
            const bool space = c == ' ' || c == '\t' || c == '\f';
            if (!cue.keepSpaces && space) {
                if (!text.empty() && text.back() != ' ' && text.back() != '\n') put(' ', i);
                continue;
            }
            if (!cue.keepSpaces && c == '\n' && !text.empty() && text.back() == ' ') {
                text.pop_back();
                runOf.pop_back();
            }
            put(c, i);
        }
    }

    const auto width = [&](size_t from, size_t to) {
        float sum = 0;
        while (from < to) {
            size_t end = from + 1;
            while (end < to && runOf[end] == runOf[from]) ++end;
            sum += r.measureText(std::string_view(text).substr(from, end - from), fontOf(cue.runs[runOf[from]])).width;
            from = end;
        }
        return sum;
    };

    for (size_t start = 0; start <= text.size();) {
        size_t stop = text.find('\n', start);
        if (stop == std::string::npos) stop = text.size();
        const bidi::Paragraph para =
            bidi::resolveParagraph(std::string_view(text).substr(start, stop - start), bidi::BaseDirection::Auto);
        std::vector<bidi::Level> levels(text.size(), para.paragraphLevel);
        std::copy(para.levels.begin(), para.levels.end(), levels.begin() + static_cast<std::ptrdiff_t>(start));
        const auto add = [&](size_t from, size_t to) {
            addLine(r, p, text, from, to, runOf, levels, para.isRtlParagraph());
        };

        using Lines = std::vector<std::pair<size_t, size_t>>;
        // The lines of at most `limit`, and whether a word had to be broken for it.
        const auto wrapped = [&](float limit, bool& broken) {
            Lines out;
            broken = false;
            size_t from = start, fits = start;   // the line begins at `from`, and may end at `fits`
            float used = 0;
            for (size_t at = start; cue.wrap && at < stop;) {
                // What does not break: up to a space, or a character lines may break beside.
                size_t end = at, content = at;
                for (;;) {
                    const char32_t c = nextChar(text, end);
                    if (c != ' ' && c != '\t') content = end;
                    if (end >= stop) break;
                    size_t peek = end;
                    const char32_t next = nextChar(text, peek);
                    const int ruby = cue.runs[runOf[end - 1]].ruby;
                    if (ruby > 0 && cue.runs[runOf[end]].ruby == ruby) continue;
                    if (c == ' ' || c == '\t') {
                        if (next != ' ' && next != '\t') break;
                    } else if (c == '-' && next != ' ' && !(next >= '0' && next <= '9')) {
                        break;
                    } else if (next != ' ' && (isIdeograph(c) || isIdeograph(next)) && !isClosing(next) && !isOpening(c)) {
                        break;
                    }
                }
                end = std::min(end, stop);
                const float bare = width(at, content);
                if (used + bare > limit + 0.5f && fits > from) {
                    out.emplace_back(from, fits);
                    from = fits;
                    used = 0;
                }
                if (bare > limit + 0.5f) {
                    // Longer than a line by itself: broken where it has to be.
                    broken = true;
                    size_t c = at;
                    while (c < content) {
                        size_t after = c;
                        nextChar(text, after);
                        if (c > from && width(from, after) > limit + 0.5f) {
                            out.emplace_back(from, c);
                            from = c;
                        }
                        c = after;
                    }
                    used = width(from, end);
                } else {
                    used += content == end ? bare : width(at, end);
                }
                at = fits = end;
            }
            out.emplace_back(from, stop);
            return out;
        };

        bool broken = false;
        Lines lines = wrapped(p.extent, broken);
        constexpr size_t kMostBalanced = 10;
        if (cue.balance && !broken && lines.size() > 1 && lines.size() <= kMostBalanced) {
            // The narrowest that takes no more lines.
            float low = p.extent / static_cast<float>(lines.size() + 1), high = p.extent;
            for (int i = 0; i < 8 && high - low > 1; ++i) {
                const float middle = (low + high) / 2;
                Lines tried = wrapped(middle, broken);
                if (broken || tried.size() > lines.size()) {
                    low = middle;
                } else {
                    high = middle;
                    lines = std::move(tried);
                }
            }
        }
        for (const auto& [from, to] : lines) add(from, to);
        start = stop + 1;
    }
}

// ---- placing ---------------------------------------------------------------

std::vector<CueOverlay::Rect> CueOverlay::rects(const Placed& p, float at) const {
    std::vector<Rect> out;
    float gone = 0;
    for (const Line& line : p.lines) {
        switch (p.cue->vertical) {
            case Cue::Vertical::None: out.push_back({p.along, at + gone, p.extent, line.height}); break;
            case Cue::Vertical::LeftToRight: out.push_back({at + gone, p.along, line.height, p.extent}); break;
            case Cue::Vertical::RightToLeft:
                out.push_back({at + p.thick - gone - line.height, p.along, line.height, p.extent});
                break;
        }
        gone += line.height;
    }
    return out;
}

/// Where across its lines the cue goes, clear of what is `taken` (WebVTT, "adjust the positions of boxes").
void CueOverlay::place(Placed& p, std::vector<Rect>& taken) const {
    const Cue& cue = *p.cue;
    if (p.lines.empty()) return;
    const bool vertical = cue.vertical != Cue::Vertical::None;
    const float room = vertical ? w_ : h_;
    const auto start = [&](const Rect& r) { return vertical ? r.x : r.y; };
    const auto thick = [&](const Rect& r) { return vertical ? r.w : r.h; };
    const auto clear = [&](float at) {
        for (const Rect& r : rects(p, at)) {
            if (start(r) < -0.5f || start(r) + thick(r) > room + 0.5f) return false;
            for (const Rect& t : taken)
                if (overlap(r.x, r.w, t.x, t.w) && overlap(r.y, r.h, t.y, t.h)) return false;
        }
        return true;
    };

    const bool given = !std::isnan(cue.line);
    if (cue.snapToLines) {
        float step = p.lines[0].height;
        double line = std::floor((given ? cue.line : -(cue.before + 1.0)) + 0.5);
        if (cue.vertical == Cue::Vertical::RightToLeft) line = -(line + 1);
        line = std::clamp(line, -1e5, 1e5);
        float at = static_cast<float>(step * line);
        if (cue.vertical == Cue::Vertical::RightToLeft) at += step - p.thick;
        if (line < 0) {
            at += room;
            step = -step;
        }
        const float asked = at;
        bool turned = false;
        while (!clear(at)) {
            const Rect first = rects(p, at)[0];
            if ((step < 0 && start(first) < 0) || (step > 0 && start(first) + thick(first) > room)) {
                at = asked;
                if (turned) break;
                turned = true;
                step = -step;
                // From where it was asked for, however far outside that is.
                if (step > 0 && at < -p.thick) at += std::floor((-p.thick - at) / step) * step;
                if (step < 0 && at > room) at += std::floor((at - room) / -step) * step;
            }
            at += step;
        }
        p.at = at;
    } else {
        double percent = given ? cue.line : 100.0;
        if (percent < 0 || percent > 100) percent = 100;
        float at = static_cast<float>(percent / 100) * room;
        if (cue.lineAlign == Cue::Side::Center) at -= p.thick / 2;
        if (cue.lineAlign == Cue::Side::End) at -= p.thick;
        p.at = at;
        const float step = std::max(1.0f, room / 200);
        for (float away = 0; away <= room + p.thick; away += step) {
            if (clear(at - away)) {
                p.at = at - away;
                break;
            }
            if (clear(at + away)) {
                p.at = at + away;
                break;
            }
        }
    }
    p.at = std::round(p.at);
}

void CueOverlay::layOut(Renderer& r) {
    laid_.clear();
    placed_.clear();
    std::vector<float> regionFull(regions.size(), 0.0f);
    for (const Cue& cue : cues) {
        if (cue.runs.empty()) continue;
        Placed p;
        p.cue = &cue;
        std::string text;
        for (const CueRun& run : cue.runs)
            if (run.ruby >= 0) text += run.text;
        const bool rtl = bidi::resolveParagraph(text, bidi::BaseDirection::Auto).isRtlParagraph();

        using Side = Cue::Side;
        double position = cue.position;
        if (std::isnan(position))
            position = cue.align == Side::Left || cue.align == Side::Start  ? 0
                       : cue.align == Side::Right || cue.align == Side::End ? 100
                                                                            : 50;
        Side side = cue.positionAlign;
        if (side == Side::Auto) {
            side = cue.align;
            if (side == Side::Start) side = rtl ? Side::Right : Side::Left;
            else if (side == Side::End) side = rtl ? Side::Left : Side::Right;
        }
        const double most = side == Side::Left    ? 100 - position
                            : side == Side::Right ? position
                                                  : 2 * std::min(position, 100 - position);
        const double size = std::min(cue.size, most);
        const double left = side == Side::Left ? position : side == Side::Right ? position - size : position - size / 2;

        const CueRegion* region = cue.region >= 0 && cue.region < static_cast<int>(regions.size())
                                      ? &regions[static_cast<size_t>(cue.region)]
                                      : nullptr;
        float whole = cue.vertical == Cue::Vertical::None ? w_ : h_;
        if (region) whole = static_cast<float>(region->width / 100) * w_;
        p.along = static_cast<float>(left / 100) * whole;
        p.extent = static_cast<float>(size / 100) * whole;
        setLines(r, p);
        if (region) {
            p.at = regionFull[static_cast<size_t>(cue.region)];   // from the first one's top, for now
            regionFull[static_cast<size_t>(cue.region)] += p.thick;
        }
        laid_.push_back(std::move(p));
    }
    for (Placed& p : laid_) {
        if (p.cue->region >= 0) p.at -= regionFull[static_cast<size_t>(p.cue->region)];   // from the region's bottom
    }
    startSlides(regionFull);

    // What was there stays; then the others, in their order.
    std::vector<Rect> taken;
    if (covered_ > 0) taken.push_back({0, h_ - covered_, w_, covered_});
    const auto take = [&](const Placed& p) {
        const auto all = rects(p, p.at);
        taken.insert(taken.end(), all.begin(), all.end());
        const Cue& c = *p.cue;
        placed_.push_back({c.serial, w_, h_, p.along, p.extent, p.thick, p.at, c.line, c.snapToLines, covered_});
    };
    std::vector<Placed*> fresh;
    for (Placed& p : laid_) {
        const Cue& c = *p.cue;
        if (c.region >= 0) continue;
        const auto same = [](double a, double b) { return a == b || (std::isnan(a) && std::isnan(b)); };
        const auto old = std::find_if(kept_.begin(), kept_.end(), [&](const Kept& k) {
            return k.serial == c.serial && k.w == w_ && k.h == h_ && k.along == p.along && k.extent == p.extent &&
                   k.thick == p.thick && k.snap == c.snapToLines && same(k.line, c.line) && k.covered == covered_;
        });
        if (old == kept_.end()) {
            fresh.push_back(&p);
            continue;
        }
        p.at = old->at;
        take(p);
    }
    for (Placed* p : fresh) {
        place(*p, taken);
        take(*p);
    }
    kept_ = placed_;
}

// ---- drawing ---------------------------------------------------------------

void CueOverlay::drawText(Renderer& r, const CueRun& run, const std::string& text, float x, float y, float size,
                          TextDirection direction) const {
    if (!run.shadow.empty()) {
        CssLengthContext lengths;
        lengths.fontSize = size;
        lengths.viewportW = w_;
        lengths.viewportH = h_;
        const std::vector<CssShadow> shadows = parseCssShadowList(run.shadow, run.color, 3, lengths);
        for (auto s = shadows.rbegin(); s != shadows.rend(); ++s)
            r.drawTextEx(text, x + s->dx, y + s->dy, fontOf(run), faded(s->color, run.opacity), 0.0f, s->blur, 0.0f,
                         direction);
    }
    r.drawText(text, x, y, fontOf(run), faded(run.color, run.opacity), direction);
}

void CueOverlay::drawPiece(Renderer& r, const CueRun& run, const Piece& piece, float x, float base) const {
    const float size = sizeOf(run);
    const LineMetrics lm = LineMetrics::from(r.measureText("x", fontOf(run)));
    if (piece.upright) {
        const float glyph = r.measureText(piece.text, fontOf(run)).width;
        const float middle = (lm.ascent - lm.descent) / 2;
        r.save();
        r.translate(x + piece.width / 2, base - middle);
        r.rotate(-90.0f);
        drawText(r, run, piece.text, -glyph / 2, middle, size, TextDirection::LTR);
        r.restore();
    } else {
        drawText(r, run, piece.text, x, base, size, (piece.level & 1) ? TextDirection::RTL : TextDirection::LTR);
    }
    const float thick = std::max(1.0f, std::round(size / 14));
    const Color ink = faded(run.color, run.opacity);
    if (run.underline) r.fillRect(x, base + thick, piece.width, thick, ink);
    if (run.through) r.fillRect(x, base - lm.ascent * 0.32f, piece.width, thick, ink);
    if (run.over) r.fillRect(x, base - lm.ascent, piece.width, thick, ink);
}

void CueOverlay::drawLine(Renderer& r, const Cue& cue, const Line& line, float x, float y) const {
    if (line.pieces.empty()) return;
    x += line.left;
    const CueRun& own = cue.runs[0];
    if (!own.hidden && cue.back.a > 0) r.fillRect(x, y, line.width, line.height, faded(cue.back, own.opacity));
    for (const Piece& piece : line.pieces) {
        const CueRun& run = cue.runs[piece.run];
        if (!run.hidden && run.back.a > 0)
            r.fillRect(x + piece.at, y, piece.width, line.height, faded(run.back, run.opacity));
    }
    for (const Piece& piece : line.pieces) {
        const CueRun& run = cue.runs[piece.run];
        if (!run.hidden) drawPiece(r, run, piece, x + piece.at, y + line.base);
    }
    for (const Over& over : line.over) {
        const CueRun& run = cue.runs[over.run];
        if (!run.hidden)
            drawText(r, run, over.text, x + over.at, y + line.overBase, sizeOf(run), TextDirection::LTR);
    }
}

void CueOverlay::draw(Renderer& r, float x, float y, float width, float height) {
    if (cues.empty() || width <= 0 || height <= 0) return;
    if (width != w_ || height != h_ || fonts_ != r.fontGeneration()) {
        w_ = width;
        h_ = height;
        fonts_ = r.fontGeneration();
        layOut(r);
    }
    r.save();
    r.setClip(x, y, width, height);
    r.translate(x, y);

    std::vector<Rect> boxes;
    for (size_t i = 0; i < regions.size(); ++i) {
        const CueRegion& region = regions[i];
        float line = h_ * 0.0533f;
        for (const Placed& p : laid_)
            if (p.cue->region == static_cast<int>(i) && !p.lines.empty()) {
                line = p.lines[0].height;
                break;
            }
        Rect box;
        box.w = static_cast<float>(region.width / 100) * w_;
        box.h = std::min(static_cast<float>(region.lines), 100.0f) * line;
        box.x = static_cast<float>(region.viewX / 100) * w_ - static_cast<float>(region.anchorX / 100) * box.w;
        box.y = std::round(static_cast<float>(region.viewY / 100) * h_ - static_cast<float>(region.anchorY / 100) * box.h);
        if (covered_ > 0) box.y = std::max(std::min(box.y, h_ - covered_ - box.h), 0.0f);
        if (region.back.a > 0) r.fillRect(box.x, box.y, box.w, box.h, region.back);
        boxes.push_back(box);
    }

    for (const Placed& p : laid_) {
        // The outlines of a cue are over the grounds of all its lines.
        drawCue(r, p, boxes, false);
        if (p.cue->outlineTimes > 0 || p.cue->outlinePx > 0) drawCue(r, p, boxes, true);
    }
    r.restore();
}

void CueOverlay::drawCue(Renderer& r, const Placed& p, const std::vector<Rect>& boxes, bool outline) const {
    const Cue& cue = *p.cue;
    const auto draw = [&](const Line& line, float x, float y) {
        if (outline) drawOutline(r, cue, line, x, y);
        else drawLine(r, cue, line, x, y);
    };
    if (cue.region >= 0 && cue.region < static_cast<int>(boxes.size())) {
        const auto region = static_cast<size_t>(cue.region);
        const Rect& box = boxes[region];
        r.save();
        r.setClip(box.x, box.y, box.w, box.h);
        float at = box.y + box.h + p.at;
        if (region < slides_.size()) at += slideLeft(slides_[region]);
        for (const Line& line : p.lines) {
            draw(line, box.x + p.along, at);
            at += line.height;
        }
        r.restore();
        return;
    }
    const auto all = rects(p, p.at);
    for (size_t i = 0; i < p.lines.size(); ++i) {
        const Rect& at = all[i];
        if (cue.vertical == Cue::Vertical::None) {
            draw(p.lines[i], at.x, at.y);
            continue;
        }
        // A line on its side: it begins at the top, its upper edge to the right.
        r.save();
        r.translate(at.x + at.w, at.y);
        r.rotate(90.0f);
        draw(p.lines[i], 0, 0);
        r.restore();
    }
}

void CueOverlay::drawOutline(Renderer& r, const Cue& cue, const Line& line, float x, float y) const {
    if (line.pieces.empty() || cue.runs[0].hidden) return;
    x += line.left;
    const float t = cue.outlineTimes * h_ * 0.05f + cue.outlinePx;
    const Color ink = faded(cue.outline, cue.runs[0].opacity);
    r.fillRect(x - t, y - t, line.width + 2 * t, t, ink);
    r.fillRect(x - t, y + line.height, line.width + 2 * t, t, ink);
    r.fillRect(x - t, y, t, line.height, ink);
    r.fillRect(x + line.width, y, t, line.height, ink);
}

// ---- regions that scroll ---------------------------------------------------

float CueOverlay::slideLeft(const Slide& s) const {
    constexpr double kSlide = 0.433;   // seconds, as WebVTT has it
    const double gone = (now_ - s.from) / kSlide;
    return !playing_ || gone < 0 || gone >= 1 ? 0.0f : s.by * static_cast<float>(1 - gone);
}

/// What a region with `scroll` has more of at its bottom than it had comes up from below. `full`: all its lines.
void CueOverlay::startSlides(const std::vector<float>& full) {
    slides_.assign(regions.size(), {});
    for (size_t i = 0; i < regions.size(); ++i) {
        if (!playing_ || !regions[i].scroll || full[i] <= 0) continue;
        Slide s{full[i], now_};   // when nothing of it was there before
        for (const Placed& p : laid_) {
            if (p.cue->region != static_cast<int>(i)) continue;
            const auto old = std::find_if(regionKept_.begin(), regionKept_.end(),
                                          [&](const RegionKept& k) { return k.serial == p.cue->serial; });
            if (old == regionKept_.end()) continue;
            const float risen = old->at - p.at;
            if (old->w != w_ || old->h != h_) s = {};
            else if (risen > 0) s = {risen + slideLeft(old->slide), now_};
            else s = old->slide;
            break;
        }
        slides_[i] = s;
    }
    regionKept_.clear();
    for (const Placed& p : laid_)
        if (p.cue->region >= 0 && p.cue->region < static_cast<int>(slides_.size()))
            regionKept_.push_back({p.cue->serial, w_, h_, p.at, slides_[static_cast<size_t>(p.cue->region)]});
}

}  // namespace bro::layout
