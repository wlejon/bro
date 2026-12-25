// Pieces of ink, the lines of text they stand in, and what is no text.

#include "ocr/image.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <numeric>

namespace bro::ocr {

namespace {

size_t indexOf(const Ink& ink, int x, int y) { return static_cast<size_t>(y) * static_cast<size_t>(ink.w) + static_cast<size_t>(x); }

void findPieces(const Ink& ink, Layout& out) {
    out.pieces.clear();
    out.piece.assign(ink.dark.size(), -1);
    std::vector<std::pair<int, int>> open;
    for (int y = 0; y < ink.h; ++y)
        for (int x = 0; x < ink.w; ++x) {
            if (!ink.dark[indexOf(ink, x, y)] || out.piece[indexOf(ink, x, y)] >= 0) continue;
            const int number = static_cast<int>(out.pieces.size());
            Piece p;
            p.box = {x, y, x + 1, y + 1};
            out.piece[indexOf(ink, x, y)] = number;
            open.assign(1, {x, y});
            while (!open.empty()) {
                const auto [i, j] = open.back();
                open.pop_back();
                ++p.pixels;
                p.box = p.box.join({i, j, i + 1, j + 1});
                for (int b = std::max(0, j - 1); b <= std::min(ink.h - 1, j + 1); ++b)
                    for (int a = std::max(0, i - 1); a <= std::min(ink.w - 1, i + 1); ++a) {
                        const size_t k = indexOf(ink, a, b);
                        if (!ink.dark[k] || out.piece[k] >= 0) continue;
                        out.piece[k] = number;
                        open.emplace_back(a, b);
                    }
            }
            out.pieces.push_back(p);
        }
}

/// How high most of the letters are, about.
int commonHeight(const std::vector<Piece>& pieces) {
    std::vector<int> heights;
    for (const Piece& p : pieces) if (const int w = p.box.width(), h = p.box.height(); h >= 4 && w < 6 * h && h < 8 * w && p.pixels * 12 > w * h) heights.push_back(h);
    if (heights.empty()) return 0;
    std::nth_element(heights.begin(), heights.begin() + static_cast<std::ptrdiff_t>(heights.size() / 2), heights.end());
    return heights[heights.size() / 2];
}

/// Long thin lines, level (`across`) or upright, noted and taken away; where
/// writing crosses them it stays.
void takeRules(Ink& ink, int letter, bool across, std::vector<gfx::Rect>& rules) {
    const int along = across ? ink.w : ink.h, over = across ? ink.h : ink.w, least = std::max(40, letter * (across ? 5 : 4)), thick = std::max(3, letter * 35 / 100);
    const auto at = [&](int a, int o) { return across ? indexOf(ink, a, o) : indexOf(ink, o, a); };
    struct Run { int from, to, first, last; };
    std::vector<Run> open, done;
    for (int o = 0; o <= over; ++o) {
        std::vector<Run> now;
        for (int a = 0; o < over && a < along;) {
            if (!ink.dark[at(a, o)]) { ++a; continue; }
            int end = a, gap = 0;
            for (int k = a; k < along && gap <= 2; ++k) {
                if (ink.dark[at(k, o)]) end = k + 1, gap = 0;
                else ++gap;
            }
            if (end - a >= least) now.push_back({a, end, o, o + 1});
            a = end + 1;
        }
        for (const Run& r : open) {
            bool on = false;
            for (Run& n : now) if (n.from < r.to && r.from < n.to) {
                n.from = std::min(n.from, r.from);
                n.to = std::max(n.to, r.to);
                n.first = std::min(n.first, r.first);
                on = true;
            }
            if (!on) done.push_back(r);
        }
        open = std::move(now);
    }
    for (const Run& r : done) {
        if (r.last - r.first > 0 && r.last - r.first > thick) continue;
        const gfx::Rect box = across ? gfx::Rect{static_cast<float>(r.from), static_cast<float>(r.first), static_cast<float>(r.to), static_cast<float>(r.last)}
                                     : gfx::Rect{static_cast<float>(r.first), static_cast<float>(r.from), static_cast<float>(r.last), static_cast<float>(r.to)};
        rules.push_back(box);
        for (int a = r.from; a < r.to; ++a) {
            int from = r.first, to = r.last;
            while (from > 0 && r.first - from <= 3 && ink.dark[at(a, from - 1)]) --from;
            while (to < over && to - r.last <= 3 && ink.dark[at(a, to)]) ++to;
            if (r.first - from > 2 || to - r.last > 2) continue;   // a stroke goes through here
            for (int o = std::max(0, from - 1); o < std::min(over, to + 1); ++o) ink.dark[at(a, o)] = 0, ink.ink[at(a, o)] = 0;
        }
    }
}

/// Pixels just outside of a piece are its soft edge, as wide as the picture is blurred.
void grow(const Ink& ink, std::vector<int32_t>& piece) {
    const int rounds = std::clamp(static_cast<int>(std::ceil((1 + 1.6f * ink.judged.blur) * static_cast<float>(ink.enlarged))), 2, 14);
    std::vector<std::pair<int, int>> edge, next;
    const auto spread = [&](int x, int y) {
        const int32_t p = piece[indexOf(ink, x, y)];
        for (const auto& [dx, dy] : {std::pair{-1, 0}, std::pair{1, 0}, std::pair{0, -1}, std::pair{0, 1}}) {
            const int a = x + dx, b = y + dy;
            if (a < 0 || b < 0 || a >= ink.w || b >= ink.h || piece[indexOf(ink, a, b)] >= 0) continue;
            piece[indexOf(ink, a, b)] = p;
            next.emplace_back(a, b);
        }
    };
    for (int y = 0; y < ink.h; ++y)
        for (int x = 0; x < ink.w; ++x) if (ink.dark[indexOf(ink, x, y)] && piece[indexOf(ink, x, y)] >= 0) spread(x, y);
    for (int round = 1; round < rounds; ++round) {
        edge.swap(next);
        next.clear();
        for (const auto& [x, y] : edge) spread(x, y);
    }
}

/// The baseline and the height of the low letters, by how much ink each row of
/// the line has: it drops off below the one and sets in at the other, whether
/// the letters hang together or not.
void level(const Ink& ink, const Layout& out, TextLine& l, int number) {
    const int tall = l.box.height(), above = tall + tall / 4 + 3, below = tall / 2 + 3;
    std::vector<float> rows(static_cast<size_t>(above + below));
    for (int x = std::max(0, l.box.left); x < std::min(ink.w, l.box.right); ++x) {
        const int base = static_cast<int>(std::lround(l.baseAt(static_cast<float>(x) + 0.5f)));
        for (int r = -above; r < below; ++r) {
            const int y = base + r;
            if (y < 0 || y >= ink.h) continue;
            const int32_t p = out.piece[indexOf(ink, x, y)];
            if (p >= 0 && out.pieces[static_cast<size_t>(p)].line == number) rows[static_cast<size_t>(r + above)] += ink.at(x, y);
        }
    }
    const auto row = [&](int r) { return r < -above || r >= below ? 0.0f : rows[static_cast<size_t>(r + above)]; };
    // Between rows r - 1 and r: how much more ink the upper one has, its neighbours heeded.
    const auto drop = [&](int r) { return (row(r - 1) - row(r)) + 0.5f * (row(r - 2) - row(r - 1) + row(r) - row(r + 1)); };
    const auto finer = [&](int r, float way) {   // the peak's place between rows
        const float a = way * drop(r - 1), b = way * drop(r), c = way * drop(r + 1), d = a - 2 * b + c;
        return d < 0 ? static_cast<float>(r) + std::clamp(0.5f * (a - c) / d, -0.5f, 0.5f) : static_cast<float>(r);
    };
    int base = 0;
    const int slack = std::max(2, tall * 3 / 10);
    for (int r = -slack; r <= slack; ++r) if (drop(r) > drop(base)) base = r;
    int top = 0;
    bool any = false;
    for (int r = -above + 2; r <= base - std::max(4, tall * 3 / 10); ++r) if (!any || -drop(r) > -drop(top)) top = r, any = true;
    if (!any || !(drop(top) < 0)) {
        l.high = static_cast<float>(std::max(tall, 2));
        l.other = l.high / 1.38f;
        return;
    }
    const float foot = finer(base, 1), head = finer(top, -1);
    l.base += foot;
    l.high = std::max(foot - head, 2.0f);
    // Ascenders above say that these are the low letters.
    float over = 0, in = 0;
    int nOver = 0, nIn = 0;
    for (int r = top - static_cast<int>(0.5f * l.high); r < base; ++r) {
        if (r < top - static_cast<int>(0.2f * l.high)) over += row(r), ++nOver;
        else if (r >= top) in += row(r), ++nIn;
    }
    const bool known = nOver && nIn && over / static_cast<float>(nOver) > 0.04f * in / static_cast<float>(nIn);
    l.other = known ? 0.0f : l.high / 1.38f;
}

class Lines {
public:
    Lines(Layout& out, int letter) : out_(out), letter_(letter) {}

    void find() {
        std::vector<int> letters, rest;
        for (int i = 0; i < static_cast<int>(out_.pieces.size()); ++i) {
            const Piece& p = piece(i);
            const int w = p.box.width(), h = p.box.height();
            if (h > 7 * letter_ || w > 25 * letter_) {
                // A picture, or a frame, which is none.
                if (p.pixels * 6 > w * h && w > 2 * letter_ && h > 2 * letter_) out_.pictures.push_back(gfx::Rect::of(p.box));
                continue;
            }
            (h * 100 >= 38 * letter_ && h >= 4 && w <= 14 * h ? letters : rest).push_back(i);
        }
        std::sort(letters.begin(), letters.end(), [&](int a, int b) { return piece(a).box.left < piece(b).box.left; });
        for (const int i : letters) place(i);
        // A comma hangs under letters without tails and shares too little with them to
        // be put in their line: it is no line of its own where there is one beside it.
        std::vector<Open> alone;
        std::erase_if(open_, [&](Open& o) {
            if (o.letters.size() > 2 || o.box.height() * 10 >= 9 * letter_) return false;
            alone.push_back(std::move(o));
            return true;
        });
        for (Open& o : alone) if (!nearest(piece(o.letters[0]).box)) open_.push_back(std::move(o));
                              else rest.insert(rest.end(), o.letters.begin(), o.letters.end());
        for (const int i : rest) attach(i);
        for (Open& o : open_) finish(o);
        std::erase_if(out_.lines, [](const TextLine& l) { return l.pieces.empty(); });
        // From the top down, for order's sake.
        std::sort(out_.lines.begin(), out_.lines.end(), [](const TextLine& a, const TextLine& b) { return a.box.top != b.box.top ? a.box.top < b.box.top : a.box.left < b.box.left; });
        for (Piece& p : out_.pieces) p.line = -1;
        for (size_t l = 0; l < out_.lines.size(); ++l) for (const int i : out_.lines[l].pieces) out_.pieces[static_cast<size_t>(i)].line = static_cast<int>(l);
    }

private:
    struct Open {
        std::vector<int> letters, all;
        gfx::IRect box;
        int right = 0;
    };
    const Piece& piece(int i) const { return out_.pieces[static_cast<size_t>(i)]; }

    /// The line it goes on with, by the last few letters of each.
    void place(int i) {
        const gfx::IRect& b = piece(i).box;
        Open* best = nullptr;
        float most = 0;
        for (Open& o : open_) {
            int top = 1 << 30, bottom = 0, high = 0;
            for (size_t k = o.letters.size(); k-- && k + 4 >= o.letters.size();) {
                const gfx::IRect& c = piece(o.letters[k]).box;
                top = std::min(top, c.top);
                bottom = std::max(bottom, c.bottom);
                high = std::max(high, c.height());
            }
            const int shared = std::min(bottom, b.bottom) - std::max(top, b.top), least = std::min(b.height(), bottom - top);
            if (shared * 2 < least || b.height() > 3 * high || high > 4 * b.height()) continue;
            const float gap = static_cast<float>(b.left - o.right);
            if (gap > 2.2f * static_cast<float>(std::max(high, b.height()))) continue;
            const float score = static_cast<float>(shared) / static_cast<float>(least) - 0.1f * std::max(0.0f, gap) / static_cast<float>(high);
            if (!best || score > most) best = &o, most = score;
        }
        if (!best) {
            open_.push_back({{}, {}, b, b.right});
            best = &open_.back();
        }
        best->letters.push_back(i);
        best->all.push_back(i);
        best->box = best->box.join(b);
        best->right = std::max(best->right, b.right);
    }

    /// Dots, dashes and accents go to the line they are nearest to.
    void attach(int i) {
        if (piece(i).pixels < std::max(2, letter_ * letter_ / 100)) return;   // a speck
        if (Open* o = nearest(piece(i).box)) o->all.push_back(i);
    }

    Open* nearest(const gfx::IRect& b) {
        Open* best = nullptr;
        int least = 1 << 30;
        for (Open& o : open_) {
            const int h = o.box.height(), x = (b.left + b.right) / 2, y = (b.top + b.bottom) / 2;
            if (x < o.box.left - 3 * h || x > o.box.right + 2 * h || y < o.box.top - h / 2 || y > o.box.bottom + h / 3) continue;
            const int off = std::max({o.box.top - y, y - o.box.bottom, 0}) * 4 + std::max({o.box.left - x, x - o.box.right, 0}) + std::abs(y - (o.box.top + o.box.bottom) / 2) / 4;
            if (off < least) least = off, best = &o;
        }
        return best;
    }

    void finish(Open& o) {
        TextLine l;
        l.pieces = o.all;
        std::sort(l.pieces.begin(), l.pieces.end(), [&](int a, int b) { return piece(a).box.left < piece(b).box.left; });
        l.box = piece(l.pieces[0]).box;
        for (const int i : l.pieces) l.box = l.box.join(piece(i).box);
        // The baseline is where most of them end.
        const float slack = std::max(1.2f, 0.07f * static_cast<float>(o.box.height()));
        float best = 0, votes = 0;
        for (const int i : o.letters) {
            float n = 0;
            for (const int k : o.letters) n += std::max(0.0f, 1 - std::fabs(static_cast<float>(piece(k).box.bottom - piece(i).box.bottom)) / (slack * 1.5f));
            // Of two as good the upper: below it are tails.
            if (n > votes + 0.01f || (n > votes - 0.01f && static_cast<float>(piece(i).box.bottom) < best)) votes = n, best = static_cast<float>(piece(i).box.bottom);
        }
        std::vector<int> on;
        for (const int i : o.letters) if (std::fabs(static_cast<float>(piece(i).box.bottom) - best) <= slack) on.push_back(i);
        double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
        for (const int i : on) {
            const double x = (piece(i).box.left + piece(i).box.right) / 2.0, y = piece(i).box.bottom;
            n += 1, sx += x, sy += y, sxx += x * x, sxy += x * y;
        }
        l.base = static_cast<float>(sy / n);
        if (const double d = n * sxx - sx * sx; on.size() >= 8 && o.box.width() > 10 * o.box.height() && d > 0) {
            l.slope = std::clamp(static_cast<float>((n * sxy - sx * sy) / d), -0.02f, 0.02f);
            l.base = static_cast<float>(sy / n - static_cast<double>(l.slope) * sx / n);
        }
        out_.lines.push_back(std::move(l));
    }

    Layout& out_;
    int letter_;
    std::vector<Open> open_;
};

} // namespace

int letterHeight(const Ink& ink) {
    Layout all;
    findPieces(ink, all);
    return commonHeight(all.pieces);
}

Layout layoutOf(Ink& ink) {
    Layout out;
    findPieces(ink, out);
    const int before = commonHeight(out.pieces);
    if (!before) return out;
    takeRules(ink, before, true, out.rules);
    takeRules(ink, before, false, out.rules);
    if (!out.rules.empty()) findPieces(ink, out);
    const int letter = commonHeight(out.pieces);
    if (!letter) return out;
    Lines(out, letter).find();
    grow(ink, out.piece);
    for (size_t i = 0; i < out.lines.size(); ++i) level(ink, out, out.lines[i], static_cast<int>(i));
    return out;
}

} // namespace bro::ocr
