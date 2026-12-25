#include "pdf/read/compare.h"

#include "gfx/cpu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <map>
#include <optional>
#include <unordered_map>
#include <utility>

namespace bro::pdf::read {

namespace {

// ---- Words ------------------------------------------------------------------

/// A word as it is read: one divided between two lines is one.
struct Token {
    std::string text;
    uint32_t id = 0;       // the same for the same text
    int page = 0, line = 0;
    gfx::Rect box;
    std::optional<gfx::Rect> rest;   // on the next line
};

std::vector<Token> tokensOf(const Version& v, std::unordered_map<std::string, uint32_t>& ids, bool& whole) {
    std::vector<Token> out;
    const int count = static_cast<int>(v.doc.pages().size());
    for (int n = 0; n < count; ++n) {
        const std::shared_ptr<const PageText> t = v.textOf(n);
        if (!t || v.doc.budget.spent()) {
            whole = false;
            break;
        }
        const PageOf page{t, v.doc.pages()[static_cast<size_t>(n)].height()};
        for (const Paragraph& p : t->paragraphs) {
            const Role role = blockOf(page, p, v.styles).role;
            if (role == Role::Header || role == Role::Footer) continue;
            size_t first = out.size();
            for (const int l : p.lines) {
                bool begins = true;
                for (const int w : t->lines[static_cast<size_t>(l)].words) {
                    const Word& word = t->words[static_cast<size_t>(w)];
                    if (std::exchange(begins, false) && out.size() > first && p.table < 0) {
                        Token& last = out.back();
                        std::string joined = last.text;
                        joinLine(joined, word.text);
                        if (joined.size() < last.text.size() + word.text.size() + 1 && !last.rest) {
                            last.text = std::move(joined);
                            last.rest = word.box;
                            continue;
                        }
                    }
                    Token token;
                    token.text = word.text;
                    token.page = n;
                    token.line = l;
                    token.box = word.box;
                    out.push_back(std::move(token));
                }
            }
        }
    }
    for (Token& t : out) t.id = ids.try_emplace(t.text, static_cast<uint32_t>(ids.size())).first->second;
    return out;
}

/// Which words of one are which of the other, in order.
class Diff {
public:
    Diff(const std::vector<Token>& a, const std::vector<Token>& b, Budget& budget) : to(a.size(), -1), a_(a), b_(b), budget_(budget) {
        between(0, a.size(), 0, b.size(), 0);
    }
    std::vector<int> to;   // for each of a's, its place in b, or -1

private:
    static constexpr size_t kRun = 4;   // words that find a place when they stand together only once in each

    void between(size_t a0, size_t a1, size_t b0, size_t b1, int depth) {
        while (a0 < a1 && b0 < b1 && a_[a0].id == b_[b0].id) to[a0++] = static_cast<int>(b0++);
        while (a0 < a1 && b0 < b1 && a_[a1 - 1].id == b_[b1 - 1].id) to[--a1] = static_cast<int>(--b1);
        const size_t n = a1 - a0, m = b1 - b0;
        if (!n || !m || budget_.spent()) return;
        if (n * m > 100'000 && depth < 20) {
            const std::vector<std::pair<size_t, size_t>> anchors = runs(a0, a1, b0, b1);
            if (!anchors.empty()) {
                for (const auto& [x, y] : anchors) {
                    if (x < a0 || y < b0) continue;   // within the run before
                    between(a0, x, b0, y, depth + 1);
                    a0 = x;
                    b0 = y;
                    while (a0 < a1 && b0 < b1 && a_[a0].id == b_[b0].id) to[a0++] = static_cast<int>(b0++);
                }
                between(a0, a1, b0, b1, depth + 1);
                return;
            }
        }
        if (n * m <= 16'000'000) longest(a0, n, b0, m);
    }

    std::vector<std::pair<size_t, size_t>> runs(size_t a0, size_t a1, size_t b0, size_t b1) const {
        struct Seen {
            size_t a = 0, b = 0;
            int inA = 0, inB = 0;
        };
        std::unordered_map<uint64_t, Seen> all;
        const auto each = [](const std::vector<Token>& t, size_t from, size_t end, const auto& f) {
            for (size_t i = from; i + kRun <= end; ++i) {
                uint64_t h = 1469598103934665603ull;
                for (size_t k = 0; k < kRun; ++k) h = (h ^ t[i + k].id) * 1099511628211ull;
                f(h, i);
            }
        };
        each(a_, a0, a1, [&](uint64_t h, size_t i) { Seen& s = all[h]; s.a = i; ++s.inA; });
        each(b_, b0, b1, [&](uint64_t h, size_t i) {
            if (const auto it = all.find(h); it != all.end()) {
                it->second.b = i;
                ++it->second.inB;
            }
        });
        std::vector<std::pair<size_t, size_t>> once;
        for (const auto& [h, s] : all) if (s.inA == 1 && s.inB == 1 && a_[s.a].id == b_[s.b].id) once.emplace_back(s.a, s.b);
        std::sort(once.begin(), once.end());
        // The most of them that are in order in both.
        std::vector<size_t> tails;
        std::vector<int> back(once.size(), -1);
        for (size_t i = 0; i < once.size(); ++i) {
            const auto at = std::lower_bound(tails.begin(), tails.end(), once[i].second, [&](size_t t, size_t y) { return once[t].second < y; });
            if (at != tails.begin()) back[i] = static_cast<int>(*(at - 1));
            if (at == tails.end()) tails.push_back(i);
            else *at = i;
        }
        std::vector<std::pair<size_t, size_t>> out;
        for (int i = tails.empty() ? -1 : static_cast<int>(tails.back()); i >= 0; i = back[static_cast<size_t>(i)]) out.push_back(once[static_cast<size_t>(i)]);
        std::reverse(out.begin(), out.end());
        return out;
    }

    void longest(size_t a0, size_t n, size_t b0, size_t m) {
        std::vector<uint8_t> way(n * m);            // from the end: 0 both, 1 past a's, 2 past b's
        std::vector<uint32_t> row(m + 1, 0), below(m + 1, 0);
        for (size_t i = n; i-- > 0;) {
            if (!(i & 63) && budget_.spent()) return;
            std::swap(row, below);
            row[m] = 0;
            for (size_t j = m; j-- > 0;) {
                uint8_t& w = way[i * m + j];
                if (a_[a0 + i].id == b_[b0 + j].id) {
                    row[j] = below[j + 1] + 1;
                    w = 0;
                } else if (below[j] >= row[j + 1]) {
                    row[j] = below[j];
                    w = 1;
                } else {
                    row[j] = row[j + 1];
                    w = 2;
                }
            }
        }
        for (size_t i = 0, j = 0; i < n && j < m;) {
            const uint8_t w = way[i * m + j];
            if (w == 0) to[a0 + i++] = static_cast<int>(b0 + j++);
            else if (w == 1) ++i;
            else ++j;
        }
    }

    const std::vector<Token>& a_;
    const std::vector<Token>& b_;
    Budget& budget_;
};

void write(const std::vector<Token>& all, size_t from, size_t end, std::string& text, std::vector<Place>& at) {
    int line = -1, page = -1;
    for (size_t i = from; i < end; ++i) {
        const Token& t = all[i];
        if (!text.empty()) text.push_back(' ');
        text += t.text;
        if (t.page == page && t.line == line) at.back().box = at.back().box.join(t.box);
        else at.push_back({t.page, t.box});
        page = t.page;
        line = t.line;
        if (t.rest) {
            at.push_back({t.page, *t.rest});
            ++line;
        }
    }
}

void compareText(const std::vector<Token>& a, const std::vector<Token>& b, const std::vector<int>& to, std::vector<TextChange>& out) {
    struct Span {
        size_t a0, a1, b0, b1;
    };
    std::vector<Span> spans;
    size_t i = 0, j = 0;
    while (i < a.size() || j < b.size()) {
        if (i < a.size() && to[i] == static_cast<int>(j)) {
            ++i;
            ++j;
            continue;
        }
        const size_t a0 = i, b0 = j;
        while (i < a.size() && to[i] < 0) ++i;
        j = i < a.size() ? static_cast<size_t>(to[i]) : b.size();
        // A word or two that happen to be the same between two changes are part of one.
        if (!spans.empty() && i > a0 && j > b0 && a0 - spans.back().a1 <= 2 && a0 - spans.back().a1 < std::max(i - a0, j - b0) && spans.back().a1 > spans.back().a0 && spans.back().b1 > spans.back().b0) {
            spans.back().a1 = i;
            spans.back().b1 = j;
        } else {
            spans.push_back({a0, i, b0, j});
        }
    }
    std::unordered_map<std::string, std::vector<size_t>> gone;   // what may turn up elsewhere
    const size_t first = out.size();
    for (const Span& s : spans) {
        TextChange c;
        write(a, s.a0, s.a1, c.before, c.beforeAt);
        write(b, s.b0, s.b1, c.after, c.afterAt);
        c.how = s.a0 == s.a1 ? How::Added : s.b0 == s.b1 ? How::Removed : How::Changed;
        if (c.how == How::Removed && s.a1 - s.a0 >= 4) gone[c.before].push_back(out.size());
        out.push_back(std::move(c));
    }
    std::vector<bool> drop(out.size(), false);
    for (size_t k = first; k < out.size(); ++k) {
        if (out[k].how != How::Added) continue;
        const auto it = gone.find(out[k].after);
        if (it == gone.end() || it->second.empty()) continue;
        TextChange& from = out[it->second.back()];
        it->second.pop_back();
        from.how = How::Moved;
        from.after = std::move(out[k].after);
        from.afterAt = std::move(out[k].afterAt);
        drop[k] = true;
    }
    size_t kept = 0;
    for (size_t k = 0; k < out.size(); ++k)
        if (!drop[k]) {
            if (kept != k) out[kept] = std::move(out[k]);
            ++kept;
        }
    out.resize(kept);
}

// ---- Pages -------------------------------------------------------------------

std::vector<std::pair<int, int>> pairs(const std::vector<Token>& a, const std::vector<Token>& b, const std::vector<int>& to, int countA, int countB) {
    std::map<std::pair<int, int>, int> shared;
    for (size_t i = 0; i < a.size(); ++i) if (to[i] >= 0) ++shared[{a[i].page, b[static_cast<size_t>(to[i])].page}];
    std::vector<std::pair<int, std::pair<int, int>>> most;
    for (const auto& [p, n] : shared) most.emplace_back(n, p);
    std::stable_sort(most.begin(), most.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    std::vector<int> toB(static_cast<size_t>(countA), -1);
    std::vector<bool> taken(static_cast<size_t>(countB), false);
    for (const auto& [n, p] : most) {
        if (toB[static_cast<size_t>(p.first)] >= 0 || taken[static_cast<size_t>(p.second)]) continue;
        toB[static_cast<size_t>(p.first)] = p.second;
        taken[static_cast<size_t>(p.second)] = true;
    }
    // Pages without words in common stand between those that have some: in order.
    std::vector<bool> wordy(static_cast<size_t>(countA), false), wordyB(static_cast<size_t>(countB), false);
    for (const Token& t : a) wordy[static_cast<size_t>(t.page)] = true;
    for (const Token& t : b) wordyB[static_cast<size_t>(t.page)] = true;
    int next = 0;
    for (int i = 0; i < countA; ++i) {
        const size_t n = static_cast<size_t>(i);
        if (toB[n] >= 0) {
            next = toB[n] + 1;
            continue;
        }
        if (next >= countB || taken[static_cast<size_t>(next)] || wordy[n] != wordyB[static_cast<size_t>(next)]) continue;
        toB[n] = next;
        taken[static_cast<size_t>(next++)] = true;
    }
    std::vector<std::pair<int, int>> out;
    int b0 = 0;
    for (int i = 0; i < countA; ++i) {
        const int at = toB[static_cast<size_t>(i)];
        for (; b0 < at; ++b0) if (!taken[static_cast<size_t>(b0)]) out.emplace_back(-1, b0);
        out.emplace_back(i, at);
    }
    for (; b0 < countB; ++b0) if (!taken[static_cast<size_t>(b0)]) out.emplace_back(-1, b0);
    return out;
}

/// A number for all that a page is made of: two that have the same look the same.
class Prints {
public:
    explicit Prints(Document& doc) : doc_(doc) {}

    uint64_t of(const Page& p) {
        uint64_t h = mix(1, static_cast<uint64_t>(p.rotate));
        for (const float v : {p.box.left, p.box.top, p.box.right, p.box.bottom, p.unit}) h = mix(h, static_cast<uint64_t>(std::llround(v * 100)));
        h = mix(h, print(p.resources, 0));
        h = mix(h, print(p.dict.dict()["Contents"], 0));
        return mix(h, print(p.dict.dict()["Annots"], 0));
    }

private:
    static uint64_t mix(uint64_t h, uint64_t v) {
        h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        return h * 0xFF51AFD7ED558CCDull ^ h >> 33;
    }
    template <class T> static uint64_t bytes(const T* p, size_t n) {
        uint64_t h = 1469598103934665603ull;
        for (size_t i = 0; i < n; ++i) h = (h ^ static_cast<uint8_t>(p[i])) * 1099511628211ull;
        return h;
    }
    uint64_t print(const Object& o, int depth) {
        if (depth > 60 || doc_.budget.spent()) return 7;
        if (o.isRef()) {
            const int num = o.ref().num;
            if (const auto it = known_.find(num); it != known_.end()) return it->second;
            known_[num] = 11;   // while it is being worked out: it may lead back to itself
            return known_[num] = print(doc_.resolve(o), depth + 1);
        }
        uint64_t h = static_cast<uint64_t>(o.kind()) + 100;
        if (o.isNumber()) return mix(h, static_cast<uint64_t>(std::llround(std::clamp(o.number(), -1e12, 1e12) * 1000)));
        if (o.kind() == Object::Kind::Bool) return mix(h, o.boolean() ? 1 : 2);
        if (o.isString() || o.isName()) return mix(h, bytes(o.text().data(), o.text().size()));
        if (o.isArray()) {
            for (const Object& i : o.items()) h = mix(h, print(i, depth + 1));
            return h;
        }
        for (const auto& [k, v] : o.dict().entries())
            if (k != "Parent" && k != "P" && k != "StructParents" && k != "StructParent" && k != "Length" && k != "M") h = mix(mix(h, bytes(k.data(), k.size())), print(v, depth + 1));
        if (o.isStream()) {
            const Bytes b = doc_.stored(o);
            h = mix(h, bytes(b.data(), b.size()));
        }
        return h;
    }

    Document& doc_;
    std::unordered_map<int, uint64_t> known_;
};

// ---- Drawing -------------------------------------------------------------------

struct Drawn {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    const uint8_t* at(int x, int y) const { return px.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4; }
};

/// A page without its text, on paper of this size.
Drawn drawn(Document& doc, int page, float scale, int w, int h) {
    Drawn out;
    out.w = w;
    out.h = h;
    out.px.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
    if (page < 0) return out;
    gfx::DisplayList list;
    gfx::Canvas canvas(list, w, h);
    Interpreter run(doc, doc.pages()[static_cast<size_t>(page)], &canvas, gfx::Matrix::scale(scale, scale), nullptr);
    run.withoutText();
    run.contents();
    run.annotations();
    gfx::draw(list, {out.px.data(), static_cast<size_t>(w) * 4, gfx::IRect::xywh(0, 0, w, h)});
    return out;
}

/// What a part of a page looks like, small, to know it by elsewhere.
struct Look {
    int w = 0, h = 0;
    std::array<uint8_t, 16 * 16 * 3> px{};
    bool blank = true;
};
Look lookOf(const Drawn& d, const gfx::IRect& r) {
    Look out;
    out.w = r.right - r.left;
    out.h = r.bottom - r.top;
    for (int y = r.top; y < r.bottom && out.blank; ++y)
        for (int x = r.left; x < r.right && out.blank; ++x) for (int k = 0; k < 3; ++k) out.blank = out.blank && d.at(x, y)[k] > 235;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) {
            const int x0 = r.left + x * out.w / 16, x1 = std::max(x0 + 1, r.left + (x + 1) * out.w / 16), y0 = r.top + y * out.h / 16, y1 = std::max(y0 + 1, r.top + (y + 1) * out.h / 16);
            int sum[3] = {}, n = 0;
            for (int j = y0; j < std::min(y1, d.h); ++j)
                for (int i = x0; i < std::min(x1, d.w); ++i, ++n) for (int k = 0; k < 3; ++k) sum[k] += d.at(i, j)[k];
            for (int k = 0; k < 3; ++k) out.px[static_cast<size_t>((y * 16 + x) * 3 + k)] = static_cast<uint8_t>(n ? sum[k] / n : 255);
        }
    return out;
}
bool alike(const Look& a, const Look& b) {
    if (std::abs(a.w - b.w) > 5 || std::abs(a.h - b.h) > 5) return false;
    int sum = 0;
    for (size_t i = 0; i < a.px.size(); ++i) sum += std::abs(a.px[i] - b.px[i]);
    return sum < static_cast<int>(a.px.size()) * 8;
}

/// Around what is not paper within `r`.
gfx::IRect inked(const Drawn& d, const gfx::IRect& r) {
    gfx::IRect out{r.right, r.bottom, r.left, r.top};
    for (int y = r.top; y < r.bottom; ++y)
        for (int x = r.left; x < r.right; ++x) {
            const uint8_t* const p = d.at(x, y);
            if (p[0] > 235 && p[1] > 235 && p[2] > 235) continue;
            out = {std::min(out.left, x), std::min(out.top, y), std::max(out.right, x + 1), std::max(out.bottom, y + 1)};
        }
    return out.empty() ? r : out;
}

class Drawings {
public:
    Drawings(Document& a, Document& b, std::vector<DrawnChange>& out) : a_(a), b_(b), out_(out) {}

    void compare(int before, int after) {
        float wide = 1, high = 1;
        const auto room = [&](Document& d, int n) {
            if (n < 0) return;
            const Page& p = d.pages()[static_cast<size_t>(n)];
            wide = std::max(wide, p.width());
            high = std::max(high, p.height());
        };
        room(a_, before);
        room(b_, after);
        const float scale = std::min(1.5f, 1600 / std::max(wide, high));
        const int w = std::max(1, static_cast<int>(std::ceil(wide * scale))), h = std::max(1, static_cast<int>(std::ceil(high * scale)));
        const Drawn a = drawn(a_, before, scale, w, h), b = drawn(b_, after, scale, w, h);
        constexpr int kCell = 4;
        const int gw = (w + kCell - 1) / kCell, gh = (h + kCell - 1) / kCell;
        std::vector<uint8_t> count(static_cast<size_t>(gw) * static_cast<size_t>(gh), uint8_t{0});
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const uint8_t *p = a.at(x, y), *q = b.at(x, y);
                if (std::max({std::abs(p[0] - q[0]), std::abs(p[1] - q[1]), std::abs(p[2] - q[2])}) > 40) ++count[static_cast<size_t>(y / kCell) * static_cast<size_t>(gw) + static_cast<size_t>(x / kCell)];
            }
        for (uint8_t& c : count) c = c >= 2 ? 1 : 0;   // one pixel is an edge that fell otherwise
        size_t some = 0;
        for (const gfx::IRect& c : clusters(std::move(count), gw, gh, 3)) {
            if (++some > 200) break;
            const gfx::IRect r = gfx::IRect{c.left * kCell, c.top * kCell, c.right * kCell, c.bottom * kCell}.intersect({0, 0, w, h});
            const auto boxOf = [&](const gfx::IRect& i) {
                return gfx::Rect{static_cast<float>(i.left) / scale, static_cast<float>(i.top) / scale, static_cast<float>(i.right) / scale, static_cast<float>(i.bottom) / scale};
            };
            const gfx::IRect ra = inked(a, r), rb = inked(b, r);
            const Look la = lookOf(a, ra), lb = lookOf(b, rb);
            if (la.blank && lb.blank) continue;
            DrawnChange change;
            change.how = la.blank ? How::Added : lb.blank ? How::Removed : How::Changed;
            if (!la.blank) change.before = {before, boxOf(change.how == How::Changed ? r : ra)};
            if (!lb.blank) change.after = {after, boxOf(change.how == How::Changed ? r : rb)};
            if (change.how != How::Changed) looks_.emplace_back(out_.size(), la.blank ? lb : la);
            out_.push_back(change);
        }
    }

    /// What went in one place and came in another was moved.
    void settle() {
        std::vector<bool> drop(out_.size(), false);
        for (const auto& [i, look] : looks_) {
            if (out_[i].how != How::Removed) continue;
            for (const auto& [k, other] : looks_) {
                if (drop[k] || out_[k].how != How::Added || !alike(look, other)) continue;
                out_[i].how = How::Moved;
                out_[i].after = out_[k].after;
                drop[k] = true;
                break;
            }
        }
        size_t k = 0;
        std::erase_if(out_, [&](const DrawnChange&) { return drop[k++]; });
    }

private:
    Document &a_, &b_;
    std::vector<DrawnChange>& out_;
    std::vector<std::pair<size_t, Look>> looks_;
};

} // namespace

const char* nameOf(How h) { return h == How::Added ? "added" : h == How::Removed ? "removed" : h == How::Moved ? "moved" : "changed"; }

Comparison compare(const Version& before, const Version& after, bool drawing) {
    Comparison out;
    std::unordered_map<std::string, uint32_t> ids;
    const std::vector<Token> a = tokensOf(before, ids, out.whole), b = tokensOf(after, ids, out.whole);
    const Diff diff(a, b, before.doc.budget);
    compareText(a, b, diff.to, out.text);
    const auto running = [&](const std::vector<std::string>& from, const std::vector<std::string>& in, How how) {
        for (const std::string& s : from) {
            if (std::find(in.begin(), in.end(), s) != in.end()) continue;
            TextChange c;
            c.how = how;
            (how == How::Added ? c.after : c.before) = s;
            out.text.push_back(std::move(c));
        }
    };
    running(before.styles.running, after.styles.running, How::Removed);
    running(after.styles.running, before.styles.running, How::Added);

    out.pages = pairs(a, b, diff.to, static_cast<int>(before.doc.pages().size()), static_cast<int>(after.doc.pages().size()));
    if (drawing) {
        Prints pa(before.doc), pb(after.doc);
        Drawings drawings(before.doc, after.doc, out.drawing);
        for (const auto& [x, y] : out.pages) {
            if (before.doc.budget.spent() || after.doc.budget.spent()) break;
            if (x >= 0 && y >= 0 && pa.of(before.doc.pages()[static_cast<size_t>(x)]) == pb.of(after.doc.pages()[static_cast<size_t>(y)])) continue;
            drawings.compare(x, y);
        }
        drawings.settle();
    }
    out.whole = out.whole && !before.doc.budget.spent() && !after.doc.budget.spent();
    return out;
}

} // namespace bro::pdf::read
