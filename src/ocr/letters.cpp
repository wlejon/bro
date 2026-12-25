#include "ocr/letters.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <list>
#include <mutex>
#include <utility>

namespace bro::ocr {

namespace {

constexpr int kSide = 8;   // beside a letter as it is drawn, for its overhang and blur

/// How much of each pixel the outline covers, by the areas under its edges.
class Cover {
public:
    Cover(int w, int h) : w_(w), h_(h), sum_(static_cast<size_t>(w + 2) * static_cast<size_t>(h)) {}
    void add(const gfx::Path& p, const gfx::Matrix& m) {
        for (const gfx::Polyline& l : gfx::flatten(p, m, 0.05f))
            for (size_t i = 0; i < l.points.size(); ++i) {
                if (i + 1 == l.points.size() && l.points.front() == l.points.back()) break;
                edge(l.points[i], l.points[(i + 1) % l.points.size()]);
            }
    }
    std::vector<float> columns() const {   // column by column
        std::vector<float> out(static_cast<size_t>(w_) * static_cast<size_t>(h_));
        for (int y = 0; y < h_; ++y) {
            float v = 0;
            for (int x = 0; x < w_; ++x) {
                v += sum_[static_cast<size_t>(y) * static_cast<size_t>(w_ + 2) + static_cast<size_t>(x)];
                out[static_cast<size_t>(x) * static_cast<size_t>(h_) + static_cast<size_t>(y)] = std::min(std::fabs(v), 1.0f);
            }
        }
        return out;
    }

private:
    void edge(gfx::Point a, gfx::Point b) {
        if (a.y == b.y) return;
        const float way = a.y < b.y ? 1.0f : -1.0f;
        if (way < 0) std::swap(a, b);
        const float slope = (b.x - a.x) / (b.y - a.y);
        for (int y = std::max(0, static_cast<int>(std::floor(a.y))); y < std::min(h_, static_cast<int>(std::ceil(b.y))); ++y) {
            const float y0 = std::max(a.y, static_cast<float>(y)), y1 = std::min(b.y, static_cast<float>(y + 1));
            if (!(y1 > y0)) continue;
            float x0 = a.x + (y0 - a.y) * slope, x1 = a.x + (y1 - a.y) * slope;
            if (x0 > x1) std::swap(x0, x1);
            x0 = std::clamp(x0, 0.0f, static_cast<float>(w_));
            x1 = std::clamp(x1, 0.0f, static_cast<float>(w_));
            const float d = way * (y1 - y0);
            float* row = sum_.data() + static_cast<size_t>(y) * static_cast<size_t>(w_ + 2);
            // In each pixel it passes: how much of it is to the right of the edge, and that all beyond is.
            float before = 0;
            const int from = static_cast<int>(x0), to = static_cast<int>(x1);
            for (int x = from; x <= to; ++x) {
                const float left = static_cast<float>(x);
                float covered;   // the mean over the edge's height of the part of this pixel on its right
                if (x1 - x0 < 1e-5f) covered = std::clamp(left + 1 - x0, 0.0f, 1.0f);
                else {
                    const auto under = [&](float at) {   // the integral of max(0, at - x) for x from x0 to x1
                        const float t = std::clamp(at, x0, x1) - x0;
                        return t * t / 2 + std::max(0.0f, at - x1) * (x1 - x0);
                    };
                    covered = (under(left + 1) - under(left)) / (x1 - x0);
                }
                row[x] += d * (covered - before);
                before = covered;
            }
            row[to + 1] += d * (1 - before);
        }
    }
    int w_, h_;
    std::vector<float> sum_;
};

/// Softened both ways.
void soften(std::vector<float>& ink, int w, int h, float blur) {
    if (!(blur > 0.2f)) return;
    const int reach = std::max(1, static_cast<int>(std::ceil(blur * 2.5f)));
    std::vector<float> kernel;
    float all = 0;
    for (int i = -reach; i <= reach; ++i) all += kernel.emplace_back(std::exp(-static_cast<float>(i * i) / (2 * blur * blur)));
    std::vector<float> to(ink.size());
    const auto pass = [&](int n, int lines, int step, int across) {
        for (int l = 0; l < lines; ++l)
            for (int i = 0; i < n; ++i) {
                float v = 0;
                for (int k = std::max(0, i - reach); k <= std::min(n - 1, i + reach); ++k) v += ink[static_cast<size_t>(l * across + k * step)] * kernel[static_cast<size_t>(k - i + reach)];
                to[static_cast<size_t>(l * across + i * step)] = v / all;
            }
        ink.swap(to);
    };
    pass(h, w, 1, h);
    pass(w, h, h, 1);
}

BankRef make(const gfx::FaceRef& face, float blur, const std::u32string& characters) {
    constexpr float kEm = 1000;
    for (const char32_t c : U"aenotAEN059") if (c && !face->glyph(c)) return nullptr;
    if (face->colored()) return nullptr;
    const gfx::Rect low = face->outline(face->glyph('x'), kEm, gfx::Hint::None).bounds();
    if (!(low.height() > 100) || std::fabs(low.bottom) > 60) return nullptr;
    auto bank = std::make_shared<Bank>();
    bank->face = face;
    bank->blur = blur;
    bank->em = kEm * static_cast<float>(kHigh) / -low.top;
    bank->space = face->advance(face->glyph(' '), bank->em, gfx::Hint::None);
    if (!(bank->space > 1)) bank->space = bank->em * 0.25f;
    if (face->style().italic) {
        // By how far the stem of an l moves on its way up.
        const gfx::Path l = face->outline(face->glyph('l'), kEm, gfx::Hint::None);
        float top = 0, bottom = 0, x0 = 0, x1 = 0;
        for (const gfx::Point& p : l.points()) top = std::min(top, p.y), bottom = std::max(bottom, p.y);
        float n0 = 0, n1 = 0;
        for (const gfx::Point& p : l.points()) {
            if (p.y < top + 0.12f * (bottom - top)) x1 += p.x, ++n1;
            if (p.y > bottom - 0.12f * (bottom - top)) x0 += p.x, ++n0;
        }
        if (n0 > 0 && n1 > 0 && bottom > top) bank->lean = std::clamp((x1 / n1 - x0 / n0) / (bottom - top), 0.0f, 0.35f);
    }
    std::vector<float> deep;   // of the low letters, how dark their ink gets
    for (const char32_t c : characters) {
        const uint16_t glyph = face->glyph(c);
        if (!glyph) continue;
        const gfx::Path outline = face->outline(glyph, bank->em, gfx::Hint::None);
        if (outline.empty()) continue;
        Shape s;
        s.c = c;
        s.advance = face->advance(glyph, bank->em, gfx::Hint::None);
        s.cols = std::max(2, static_cast<int>(std::lround(s.advance)));
        if (s.cols > 80) continue;
        const int wide = s.cols + 2 * kSide;
        Cover cover(wide, kRows);
        cover.add(outline, gfx::Matrix{1, 0, bank->lean, 1, static_cast<float>(kSide), static_cast<float>(kAbove)});
        std::vector<float> all = cover.columns();
        soften(all, wide, kRows, blur);
        s.ink.assign(all.begin() + kSide * kRows, all.begin() + (kSide + s.cols) * kRows);
        if (c >= 'a' && c <= 'z') for (const float v : s.ink) if (v > 0.2f) deep.push_back(v);
        bank->shapes.push_back(std::move(s));
    }
    if (bank->shapes.size() < 60 || deep.empty()) return nullptr;
    const auto at = deep.begin() + static_cast<std::ptrdiff_t>(deep.size() * 95 / 100);
    std::nth_element(deep.begin(), at, deep.end());
    bank->gain = std::clamp(1 / *at, 1.0f, 4.0f);
    for (Shape& s : bank->shapes) {
        for (float& v : s.ink) v = std::min(v * bank->gain, 1.0f);
        s.settle();
    }
    return bank;
}

/// The sum of products, eight at a time.
float product(const float* a, const float* b, size_t n) {
    float s[8] = {};
    size_t i = 0;
    for (; i + 8 <= n; i += 8) for (size_t k = 0; k < 8; ++k) s[k] += a[i + k] * b[i + k];
    float all = s[0] + s[1] + s[2] + s[3] + s[4] + s[5] + s[6] + s[7];
    for (; i < n; ++i) all += a[i] * b[i];
    return all;
}

void sumColumns(const std::vector<float>& ink, int cols, std::vector<float>& sums) {
    sums.assign(static_cast<size_t>(cols), 0);
    for (size_t c = 0; c < sums.size(); ++c) for (size_t r = 0; r < static_cast<size_t>(kRows); ++r) sums[c] += ink[c * static_cast<size_t>(kRows) + r];
}

} // namespace

void Shape::settle() {
    sumColumns(ink, cols, sums);
    energy = product(ink.data(), ink.data(), ink.size());
}

void Strip::settle() {
    sumColumns(ink, cols, sums);
    power.assign(static_cast<size_t>(cols) + 1, 0);
    first = cols;
    last = 0;
    for (int c = 0; c < cols; ++c) {
        const float* column = ink.data() + static_cast<size_t>(c) * static_cast<size_t>(kRows);
        power[static_cast<size_t>(c) + 1] = power[static_cast<size_t>(c)] + product(column, column, static_cast<size_t>(kRows));
        if (sums[static_cast<size_t>(c)] < 0.5f) continue;
        first = std::min(first, c);
        last = c + 1;
    }
}

BankRef bankOf(const gfx::FaceRef& face, float blur, const std::u32string& characters) {
    if (!face) return nullptr;
    struct Kept { uint32_t face; int blur; std::u32string characters; BankRef bank; };
    static std::mutex mutex;
    static std::list<Kept> kept;   // used last in front
    const int step = static_cast<int>(std::lround(blur * 10));
    {
        const std::scoped_lock lock(mutex);
        for (auto it = kept.begin(); it != kept.end(); ++it)
            if (it->face == face->id() && it->blur == step && it->characters == characters) {
                kept.splice(kept.begin(), kept, it);
                return it->bank;
            }
    }
    BankRef bank = make(face, static_cast<float>(step) / 10, characters);
    const std::scoped_lock lock(mutex);
    kept.push_front({face->id(), step, characters, bank});
    if (kept.size() > 400) kept.pop_back();   // some 200 KB each
    return bank;
}

Reading readStrip(const Strip& strip, const Bank& bank, const Language& language, float weight) {
    constexpr size_t kBest = 6;            // ways to get to a column that are gone on with
    constexpr float kNever = 1e9f;
    constexpr float kWorse = 40;           // than the best letter in a place: not tried there
    constexpr float kBehind = 16;
    constexpr size_t kTried = 18;          // letters in a place, the likeliest
    constexpr size_t kR = static_cast<size_t>(kRows);
    struct Way { float score, off; int from, shape, at; float own; char32_t a, b; };
    Reading out;
    if (strip.last <= strip.first) return out;
    const std::vector<Shape>& shapes = bank.shapes;
    const auto power = [&](int a, int b) {
        const auto held = [&](int v) { return static_cast<size_t>(std::clamp(v, 0, strip.cols)); };
        return b > a ? strip.power[held(b)] - strip.power[held(a)] : 0.0f;
    };
    const int side = 100;                  // columns before the strip's first and behind its last
    std::vector<Way> ways;
    ways.reserve(4096);
    std::vector<std::vector<int>> at(static_cast<size_t>(strip.cols + 2 * side));
    std::vector<float> lead(at.size(), kNever);   // the best score of those that got to each column
    const auto put = [&](int x, const Way& w) {
        if (x + side < 0 || static_cast<size_t>(x + side) >= at.size()) return;
        std::vector<int>& here = at[static_cast<size_t>(x + side)];
        lead[static_cast<size_t>(x + side)] = std::min(lead[static_cast<size_t>(x + side)], w.score);
        // Those that end in the same two letters have the same before them: the better stays.
        for (int& i : here)
            if (ways[static_cast<size_t>(i)].a == w.a && ways[static_cast<size_t>(i)].b == w.b) {
                if (ways[static_cast<size_t>(i)].score <= w.score) return;
                ways.push_back(w);
                i = static_cast<int>(ways.size()) - 1;
                return;
            }
        if (here.size() >= kBest) {
            const auto worst = std::max_element(here.begin(), here.end(), [&](int i, int k) { return ways[static_cast<size_t>(i)].score < ways[static_cast<size_t>(k)].score; });
            if (ways[static_cast<size_t>(*worst)].score <= w.score) return;
            ways.push_back(w);
            *worst = static_cast<int>(ways.size()) - 1;
            return;
        }
        ways.push_back(w);
        here.push_back(static_cast<int>(ways.size()) - 1);
    };
    for (int x = strip.first - 6; x <= strip.first + 1; ++x) {
        const float lost = power(0, x);
        put(x, {lost, lost, -1, -2, x, 0, ' ', ' '});
    }

    std::vector<float> look(shapes.size());
    std::vector<std::pair<float, size_t>> tried;
    float reached = kNever;                // the best score there is of a whole reading
    for (int x = strip.first - 6; x < strip.last; ++x) {
        const std::vector<int> here = at[static_cast<size_t>(x + side)];
        if (here.empty()) continue;
        float least = kNever;
        for (const int i : here) least = std::min(least, ways[static_cast<size_t>(i)].score);
        if (least > reached) continue;
        // Others are further on with less against them, and all that is to come only adds to it.
        if (least > *std::min_element(lead.begin() + x + side + 1, lead.begin() + std::min<std::ptrdiff_t>(x + side + 81, static_cast<std::ptrdiff_t>(lead.size()))) + kBehind) continue;
        // How each letter looks here: first by its columns alone, which is quick and never says too much.
        float best = kNever;
        for (size_t g = 0; g < shapes.size(); ++g) {
            const Shape& s = shapes[g];
            const int c0 = std::max(0, -x), c1 = std::min(s.cols, strip.cols - x);
            look[g] = kNever;
            if (c1 <= c0) continue;
            float bound = 0;
            for (int c = c0; c < c1; ++c) {
                const float d = strip.sums[static_cast<size_t>(x + c)] - s.sums[static_cast<size_t>(c)];
                bound += d * d;
            }
            if (bound / static_cast<float>(kRows * s.cols) * 12 > best + kWorse) continue;
            const float v = power(x, x + s.cols) + s.energy - 2 * product(strip.ink.data() + static_cast<size_t>(x + c0) * kR, s.ink.data() + static_cast<size_t>(c0) * kR, static_cast<size_t>(c1 - c0) * kR);
            look[g] = std::max(v, 0.0f);
            // A wide letter has more to be wrong in.
            best = std::min(best, look[g] / static_cast<float>(s.cols) * 12);
        }
        tried.clear();
        for (size_t g = 0; g < shapes.size(); ++g)
            if (const float v = look[g] / static_cast<float>(shapes[g].cols) * 12; v <= best + kWorse) tried.emplace_back(v, g);
        if (tried.size() > kTried) {
            std::nth_element(tried.begin(), tried.begin() + static_cast<std::ptrdiff_t>(kTried), tried.end());
            tried.resize(kTried);
        }
        for (const auto& [v, g] : tried) {
            const Shape& s = shapes[g];
            for (const int i : here) {
                const Way w = ways[static_cast<size_t>(i)];
                const float score = w.score + look[g] + weight * language.cost(w.a, w.b, s.c), off = w.off + look[g];
                if (score > least + 60 + look[g]) continue;
                for (int d = -3; d <= 2; ++d) {   // kerned, or spaced a little
                    const float gap = d > 0 ? power(x + s.cols, x + s.cols + d) : 0, pen = gap + 0.15f * static_cast<float>(std::abs(d)) + (std::abs(d) > 1 ? 0.4f : 0.0f);
                    const int next = x + s.cols + d;
                    if (next <= x) continue;
                    put(next, {score + pen, off + gap, i, static_cast<int>(g), x, look[g], w.b, s.c});
                }
            }
        }
        // A space: up to where the next ink begins.
        int ink = x + std::max(2, static_cast<int>(0.5f * bank.space));
        const float blank = power(x, ink);
        // Blurred letters reach a little into the space beside them.
        while (ink < strip.last && strip.sums[static_cast<size_t>(std::max(ink, 0))] < 0.5f + 0.3f * bank.blur) ++ink;
        if (blank < 1 + 2 * bank.blur && ink < strip.last && x > strip.first)
            for (const int i : here) {
                const Way w = ways[static_cast<size_t>(i)];
                if (w.b == ' ') continue;
                const float score = w.score + blank + 0.4f + weight * language.cost(w.a, w.b, ' ');
                for (int next = ink - 5; next <= ink + 1; ++next)
                    if (static_cast<float>(next - x) >= 0.55f * bank.space) put(next, {score, w.off + blank, i, -1, x, 0, w.b, ' '});
            }
        for (const int i : here) if (const Way& w = ways[static_cast<size_t>(i)]; x > strip.last - 4 && w.b != ' ') reached = std::min(reached, w.score + power(x, strip.last) + 12);
    }

    // The ends: what ink is left over counts against them.
    struct End { float score, off; int way; };
    std::vector<End> ends;
    for (int x = std::max(strip.last - 3, 0); x <= strip.last + side - 1 && static_cast<size_t>(x + side) < at.size(); ++x)
        for (const int i : at[static_cast<size_t>(x + side)]) {
            const Way& w = ways[static_cast<size_t>(i)];
            if (w.from < 0 || w.b == ' ') continue;
            const float lost = power(x, strip.last);
            ends.push_back({w.score + lost + weight * language.cost(w.a, w.b, ' '), w.off + lost, i});
        }
    if (ends.empty()) return out;
    const auto lettersOf = [&](int way) {
        std::vector<Letter> all;
        for (int i = way; i >= 0 && ways[static_cast<size_t>(i)].shape >= -1; i = ways[static_cast<size_t>(i)].from) {
            const Way& w = ways[static_cast<size_t>(i)];
            all.push_back({w.shape, w.b, w.at, w.shape >= 0 ? shapes[static_cast<size_t>(w.shape)].cols : 0, w.own});
        }
        std::reverse(all.begin(), all.end());
        return all;
    };
    const End& best = *std::min_element(ends.begin(), ends.end(), [](const End& a, const End& b) { return a.score < b.score; });
    out.score = best.score;
    out.off = best.off;
    out.letters = lettersOf(best.way);
    out.share = out.off / std::max(power(0, strip.cols), 1.0f);
    return out;
}

namespace {

/// The ink from one column to another that a letter, or two, leave unexplained.
float unexplained(const Strip& strip, int from, int to, const Shape& a, int aAt, const Shape* b = nullptr, int bAt = 0) {
    constexpr size_t kR = static_cast<size_t>(kRows);
    const auto column = [&](const Shape& s, int c) { return c >= 0 && c < s.cols ? s.ink.data() + static_cast<size_t>(c) * kR : nullptr; };
    float off = 0;
    for (int x = from; x < to; ++x) {
        const float* ink = x >= 0 && x < strip.cols ? strip.ink.data() + static_cast<size_t>(x) * kR : nullptr;
        const float* own = column(a, x - aAt);
        const float* more = b ? column(*b, x - bAt) : nullptr;
        for (size_t r = 0; r < kR; ++r) {
            const float v = (ink ? ink[r] : 0.0f) - std::max(own ? own[r] : 0.0f, more ? more[r] : 0.0f);
            off += v * v;
        }
    }
    return off;
}

bool ofWord(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c < 0x250 && c != 0xD7 && c != 0xF7) || (c >= 0xFB00 && c <= 0xFB04); }

void spell(std::u32string& to, char32_t c) {
    switch (c) {
    case 0xFB00: to += U"ff"; break;
    case 0xFB01: to += U"fi"; break;
    case 0xFB02: to += U"fl"; break;
    case 0xFB03: to += U"ffi"; break;
    case 0xFB04: to += U"ffl"; break;
    default: to.push_back(c);
    }
}

} // namespace

void chooseWords(const Strip& strip, const Bank& bank, const Language& language, Reading& reading) {
    // What one letter may be instead: two, and the other way round.
    struct Pair { char32_t one, a, b; };
    static constexpr Pair kPairs[] = {{'m', 'r', 'n'}, {'d', 'c', 'l'}, {'w', 'v', 'v'}, {'u', 'i', 'i'}, {'h', 'l', 'i'}, {'n', 'r', 'i'}, {'k', 'l', 'c'}, {'H', 'I', 'I'}};
    struct Edit { size_t at, count; std::vector<Letter> to; float extra; };
    const float close = language.complete() ? 4.5f : 2.0f;   // how much worse it may look
    const auto shapeOf = [&](char32_t c) {
        for (size_t g = 0; g < bank.shapes.size(); ++g) if (bank.shapes[g].c == c) return static_cast<int>(g);
        return -1;
    };
    std::vector<Letter>& l = reading.letters;
    std::vector<Letter> out;
    for (size_t i = 0; i < l.size();) {
        if (l[i].shape < 0 || !ofWord(l[i].c)) {
            out.push_back(l[i++]);
            continue;
        }
        size_t end = i;
        std::u32string word;
        while (end < l.size() && l[end].shape >= 0 && ofWord(l[end].c)) spell(word, l[end++].c);
        if (word.size() < 2 || end - i > 24 || language.knows(word)) {
            out.insert(out.end(), l.begin() + static_cast<std::ptrdiff_t>(i), l.begin() + static_cast<std::ptrdiff_t>(end));
            i = end;
            continue;
        }
        std::vector<Edit> edits;
        for (size_t k = i; k < end; ++k) {
            const Letter& own = l[k];
            const Shape& shape = bank.shapes[static_cast<size_t>(own.shape)];
            const float now = unexplained(strip, own.at, own.at + own.cols, shape, own.at);
            for (size_t g = 0; g < bank.shapes.size(); ++g) {
                const Shape& s = bank.shapes[g];
                if (s.c == own.c || !ofWord(s.c) || std::abs(s.cols - own.cols) > 4) continue;
                float least = 1e9f;
                int at = own.at;
                for (int d = -1; d <= 1; ++d)
                    if (const float v = unexplained(strip, own.at, own.at + own.cols, s, own.at + d); v < least) least = v, at = own.at + d;
                if (least - now < close) edits.push_back({k, 1, {{static_cast<int>(g), s.c, at, s.cols, least}}, least - now});
            }
            for (const Pair& p : kPairs) {
                if (own.c == p.one) {
                    const int a = shapeOf(p.a), b = shapeOf(p.b);
                    if (a < 0 || b < 0) continue;
                    const Shape &first = bank.shapes[static_cast<size_t>(a)], &second = bank.shapes[static_cast<size_t>(b)];
                    if (std::abs(first.cols + second.cols - own.cols) > 3) continue;
                    const int bAt = own.at + own.cols - second.cols;
                    const float v = unexplained(strip, own.at, own.at + own.cols, first, own.at, &second, bAt);
                    if (v - now < close) edits.push_back({k, 1, {{a, p.a, own.at, first.cols, v / 2}, {b, p.b, bAt, second.cols, v / 2}}, v - now});
                } else if (own.c == p.a && k + 1 < end && l[k + 1].c == p.b) {
                    const int one = shapeOf(p.one), to = l[k + 1].at + l[k + 1].cols;
                    if (one < 0) continue;
                    const Shape& s = bank.shapes[static_cast<size_t>(one)];
                    if (std::abs(s.cols - (to - own.at)) > 3) continue;
                    const float both = unexplained(strip, own.at, to, shape, own.at, &bank.shapes[static_cast<size_t>(l[k + 1].shape)], l[k + 1].at), v = unexplained(strip, own.at, to, s, own.at);
                    if (v - both < close) edits.push_back({k, 2, {{one, p.one, own.at, s.cols, v}}, v - both});
                }
            }
        }
        std::sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return a.extra < b.extra; });
        if (edits.size() > 16) edits.resize(16);
        const auto with = [&](const Edit* a, const Edit* b) {   // in the order they stand
            std::vector<Letter> all;
            for (size_t k = i; k < end;) {
                const Edit* e = a && a->at == k ? a : b && b->at == k ? b : nullptr;
                if (e) all.insert(all.end(), e->to.begin(), e->to.end()), k += e->count;
                else all.push_back(l[k++]);
            }
            return all;
        };
        const auto known = [&](const std::vector<Letter>& all) {
            std::u32string s;
            for (const Letter& c : all) spell(s, c.c);
            return language.knows(s);
        };
        std::vector<Letter> best = with(nullptr, nullptr);
        float least = close;
        for (size_t a = 0; a < edits.size(); ++a) {
            if (edits[a].extra >= least) break;
            if (std::vector<Letter> all = with(&edits[a], nullptr); known(all)) least = edits[a].extra, best = std::move(all);
            for (size_t b = a + 1; b < edits.size(); ++b) {
                const float extra = std::max(edits[a].extra, 0.0f) + std::max(edits[b].extra, 0.0f) + 1;   // one change is likelier than two
                if (extra >= least) break;
                const Edit &x = edits[a], &y = edits[b];
                if (x.at < y.at + y.count && y.at < x.at + x.count) continue;
                if (std::vector<Letter> all = with(&x, &y); known(all)) least = extra, best = std::move(all);
            }
        }
        out.insert(out.end(), best.begin(), best.end());
        i = end;
    }
    l = std::move(out);
}

std::vector<float> marginsOf(const Strip& strip, const Bank& bank, const Language& language, float weight, const Reading& reading) {
    const std::vector<Letter>& l = reading.letters;
    std::vector<float> out(l.size(), 100.0f);
    for (size_t i = 0; i < l.size(); ++i) {
        if (l[i].shape < 0) continue;
        const char32_t a = i > 1 ? l[i - 2].c : U' ', b = i ? l[i - 1].c : U' ', next = i + 1 < l.size() ? l[i + 1].c : U' ';
        const auto written = [&](char32_t c) { return weight * (language.cost(a, b, c) + language.cost(b, c, next)); };
        // The ink in this letter's columns that `s` leaves unexplained, set `d` columns on.
        const auto look = [&](const Shape& s, int d) { return unexplained(strip, l[i].at, l[i].at + l[i].cols, s, l[i].at + d); };
        const float mine = look(bank.shapes[static_cast<size_t>(l[i].shape)], 0) + written(l[i].c);
        for (size_t g = 0; g < bank.shapes.size(); ++g) {
            const Shape& s = bank.shapes[g];
            if (s.c == l[i].c || std::abs(s.cols - l[i].cols) > 4) continue;
            const float says = written(s.c);
            for (int d = -1; d <= 1; ++d) out[i] = std::min(out[i], look(s, d) + says - mine);
        }
    }
    return out;
}

} // namespace bro::ocr
