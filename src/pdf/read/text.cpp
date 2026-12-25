#include "pdf/read/text.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numeric>

namespace bro::pdf::read {

namespace {

constexpr float kWordGap = 0.17f;    // ems: a wider gap parts words
constexpr float kStretchGap = 1.0f;  // ems: a wider one parts stretches of a line

bool rightToLeft(char32_t c) {
    return (c >= 0x590 && c < 0x900) || (c >= 0xFB1D && c < 0xFDFF) || (c >= 0xFE70 && c < 0xFEFF) || (c >= 0x10800 && c < 0x11000);
}
bool letter(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && c < 0x2000); }
bool lowerCase(char32_t c) { return (c >= 'a' && c <= 'z') || (c >= 0xDF && c < 0x180 && foldCase(c) == c); }

/// A word in its line's own frame: u along the line, v down across lines.
struct Placed {
    int word = -1;
    float u0 = 0, u1 = 0, v = 0, size = 0, top = 0, bottom = 0;
};
/// Words of a line without a wide gap.
struct Stretch {
    std::vector<Placed> words;
    float u0 = 0, u1 = 0, v = 0, size = 0, top = 0, bottom = 0;
    int band = 0;
    int table = -1;   // stands for a whole table
};
/// A line of the page as it will be read.
struct Row {
    std::vector<Stretch> stretches;
    int region = 0;
    int column = 0;
    int table = -1;   // one that only lines up, which it is a row of
};

struct Frame {
    gfx::Point along{1, 0};
    float degrees = 0;
    gfx::Point down() const { return {-along.y, along.x}; }
    gfx::Rect box(float u0, float top, float u1, float bottom) const {
        const auto at = [&](float u, float v) { return along * u + down() * v; };
        const gfx::Point p[4] = {at(u0, top), at(u1, top), at(u0, bottom), at(u1, bottom)};
        gfx::Rect r{p[0].x, p[0].y, p[0].x, p[0].y};
        for (const gfx::Point& q : p) r = {std::min(r.left, q.x), std::min(r.top, q.y), std::max(r.right, q.x), std::max(r.bottom, q.y)};
        return r;
    }
};

class Reader {
public:
    Reader(PageText& out, Budget& budget) : out_(out), budget_(budget) {}

    /// The glyphs of one direction made into words.
    std::vector<Placed> words(const std::vector<const Glyph*>& glyphs, const Frame& frame) {
        std::vector<Placed> all;
        Placed now;
        std::u32string text;
        std::vector<float> ends;
        bool leftward = false;
        int font = -1, mark = -1;
        bool hidden = false;
        const auto finish = [&] {
            if (!text.empty()) {
                size_t right = 0;
                for (const char32_t c : text) right += rightToLeft(c) ? 1 : 0;
                Word w;
                if (right * 2 > text.size() && !leftward) {   // drawn as it looks, from the left: turned into the order it is read
                    std::reverse(text.begin(), text.end());
                    std::vector<float> turned;
                    for (size_t i = ends.size(); i--;) turned.push_back(now.u0 + now.u1 - (i ? ends[i - 1] : now.u0));
                    ends = std::move(turned);
                    leftward = true;
                } else if (leftward) {
                    for (float& e : ends) e = now.u0 + now.u1 - e;
                }
                for (const char32_t c : text) appendUtf8(w.text, c);
                const float wide = std::max(now.u1 - now.u0, 1e-3f);
                for (const float e : ends) w.ends.push_back(std::clamp((e - now.u0) / wide, 0.0f, 1.0f));
                w.box = frame.box(now.u0, now.top, now.u1, now.bottom);
                w.size = now.size;
                w.angle = frame.degrees;
                w.font = font;
                w.hidden = hidden;
                w.leftward = leftward;
                w.mark = mark;
                now.word = static_cast<int>(out_.words.size());
                out_.words.push_back(std::move(w));
                all.push_back(now);
            }
            text.clear();
            ends.clear();
            leftward = false;
        };
        std::unordered_multimap<uint64_t, std::pair<float, float>> drawn;   // to know what is drawn twice to look bold
        for (const Glyph* g : glyphs) {
            const float u0 = gfx::dot(g->at, frame.along), u1 = u0 + g->width, v = gfx::dot(g->at, frame.down());
            std::u32string say;
            bool blank = false;
            for (const char32_t c : g->text) {
                if (c == 0xAD) say.push_back('-');
                else if (c <= 0x20 || c == 0xA0 || (c >= 0x2000 && c <= 0x200B) || c == 0x3000 || c == 0xFEFF) blank = true;
                else say.push_back(c);
            }
            if (say.empty()) {
                if (blank) finish();
                continue;
            }
            const auto square = [&](float u, float w) {
                return static_cast<uint64_t>(say[0]) << 40 ^ static_cast<uint64_t>(std::llround(std::clamp(w, -1e6f, 1e6f) / 4) & 0xFFFFF) << 20 ^
                       static_cast<uint64_t>(std::llround(std::clamp(u, -1e6f, 1e6f) / 4) & 0xFFFFF);
            };
            bool twice = false;
            for (const float du : {-4.0f, 0.0f, 4.0f})
                for (const float dv : {-4.0f, 0.0f, 4.0f}) {
                    const auto there = drawn.equal_range(square(u0 + du, v + dv));
                    for (auto it = there.first; it != there.second && !twice; ++it)
                        twice = std::fabs(it->second.first - u0) < g->size * 0.1f && std::fabs(it->second.second - v) < g->size * 0.1f;
                }
            if (twice) continue;
            drawn.emplace(square(u0, v), std::pair{u0, v});

            if (!text.empty()) {
                const float size = std::max(now.size, g->size);
                const bool level = std::fabs(v - now.v) < 0.15f * size && std::fabs(g->size - now.size) < 0.3f * size;
                const bool on = u0 - now.u1 < kWordGap * size && u0 - now.u1 > -0.5f * size;
                const bool back = rightToLeft(say[0]) && std::fabs(u1 - now.u0) < kWordGap * size && (leftward || text.size() == 1);
                if (!level || !(leftward ? back : on || back)) finish();
                else if (back && !on && !leftward) {   // told from its right edge from here on
                    leftward = true;
                    ends.assign(1, now.u0);
                }
            }
            if (text.empty()) {
                now = {-1, u0, u1, v, g->size, v - g->ascent, v - g->descent};
                font = g->font;
                hidden = g->hidden;
                mark = g->mark;
            } else {
                now.u0 = std::min(now.u0, u0);
                now.u1 = std::max(now.u1, u1);
                now.top = std::min(now.top, v - g->ascent);
                now.bottom = std::max(now.bottom, v - g->descent);
            }
            // A glyph of several characters gives each its share.
            for (size_t i = 0; i < say.size(); ++i) {
                const float share = static_cast<float>(i + 1) / static_cast<float>(say.size());
                text.push_back(say[i]);
                ends.push_back(leftward ? u1 - (u1 - u0) * share : u0 + (u1 - u0) * share);
            }
        }
        finish();
        return all;
    }

    /// Words side by side on a line, parted where the gap is wide.
    std::vector<Stretch> stretches(std::vector<Placed> words) {
        std::sort(words.begin(), words.end(), [](const Placed& a, const Placed& b) { return a.v != b.v ? a.v < b.v : a.u0 < b.u0; });
        struct Band {
            float top, bottom;
            std::vector<Placed> words;
        };
        std::vector<Band> bands;
        for (const Placed& w : words) {
            const float top = w.v - 0.7f * w.size, bottom = w.v + 0.05f * w.size;
            Band* best = nullptr;
            float most = 0;
            for (size_t i = bands.size(); i-- && i + 6 > bands.size();) {
                Band& b = bands[i];
                const float shared = std::min(bottom, b.bottom) - std::max(top, b.top), least = std::min(bottom - top, b.bottom - b.top);
                if (shared > 0.5f * least && shared > most) {
                    best = &b;
                    most = shared;
                }
            }
            if (!best) {
                bands.push_back({top, bottom, {}});
                best = &bands.back();
            } else if (w.size > 1.2f * (best->bottom - best->top)) {   // begun by something small beside it
                best->top = top;
                best->bottom = bottom;
            }
            best->words.push_back(w);
        }
        std::vector<Stretch> all;
        for (size_t i = 0; i < bands.size(); ++i) {
            std::vector<Placed>& b = bands[i].words;
            std::sort(b.begin(), b.end(), [](const Placed& a, const Placed& c) { return a.u0 < c.u0; });
            for (const Placed& w : b) {
                if (all.empty() || all.back().band != static_cast<int>(i) || w.u0 - all.back().u1 > kStretchGap * std::max(w.size, all.back().size)) {
                    Stretch s;
                    s.band = static_cast<int>(i);
                    s.u0 = w.u0;
                    s.u1 = w.u1;
                    s.v = w.v;
                    s.size = w.size;
                    s.top = w.top;
                    s.bottom = w.bottom;
                    all.push_back(std::move(s));
                }
                Stretch& s = all.back();
                s.u1 = std::max(s.u1, w.u1);
                s.top = std::min(s.top, w.top);
                s.bottom = std::max(s.bottom, w.bottom);
                if (w.size > s.size) {
                    s.size = w.size;
                    s.v = w.v;
                }
                s.words.push_back(w);
            }
        }
        return all;
    }

    /// The order things are read in: columns one after another, across what
    /// spans them; a table's or a list's rows across.
    /// `column` is the first they are in, 0 outside of any; gives how many there were.
    int order(std::vector<Stretch> all, int depth, int column = 0) {
        if (all.empty()) return 0;
        float gap0 = 0, gap1 = 0;
        if (depth < 40 && !budget_.spent() && gutter(all, gap0, gap1)) {
            std::sort(all.begin(), all.end(), [](const Stretch& a, const Stretch& b) { return a.v < b.v; });
            std::vector<Stretch> left, right, both;
            const int first = std::max(column, 1);
            int before = 1, used = 1;
            const auto sides = [&] {
                before = std::max(before, order(std::move(left), depth + 1, first));
                used = std::max(used, before + order(std::move(right), depth + 1, first + before));
                left.clear();
                right.clear();
            };
            const auto across = [&] {
                order(std::move(both), depth + 1, column);
                both.clear();
            };
            const float middle = (gap0 + gap1) / 2;
            for (Stretch& s : all) {
                if (s.u0 < middle && s.u1 > middle) {
                    sides();
                    both.push_back(std::move(s));
                } else {
                    across();
                    (s.u1 <= middle ? left : right).push_back(std::move(s));
                }
            }
            sides();
            across();
            return used;
        }
        // No columns all the way down: apart at the widest empty stripe, and each part by itself.
        std::sort(all.begin(), all.end(), [](const Stretch& a, const Stretch& b) { return a.top < b.top; });
        if (depth < 40 && all.size() > 3) {
            float reach = all[0].bottom, widest = 0;
            size_t at = 0;
            for (size_t i = 1; i < all.size(); ++i) {
                if (all[i].top - reach > widest) {
                    widest = all[i].top - reach;
                    at = i;
                }
                reach = std::max(reach, all[i].bottom);
            }
            if (at && widest > 0.9f * medianSize(all)) {
                std::vector<Stretch> below(std::make_move_iterator(all.begin() + static_cast<std::ptrdiff_t>(at)), std::make_move_iterator(all.end()));
                all.resize(at);
                const int above = order(std::move(all), depth + 1, column);
                return std::max(above, order(std::move(below), depth + 1, column));
            }
        }
        std::map<int, Row> rows;   // by band, which were made from the top down
        for (Stretch& s : all) rows[s.table >= 0 ? -1 - s.table : s.band].stretches.push_back(std::move(s));
        std::vector<Row> sorted;
        for (auto& [band, r] : rows) sorted.push_back(std::move(r));
        std::stable_sort(sorted.begin(), sorted.end(), [](const Row& a, const Row& b) { return a.stretches[0].v < b.stretches[0].v; });
        ++region_;
        for (Row& r : sorted) {
            std::sort(r.stretches.begin(), r.stretches.end(), [](const Stretch& a, const Stretch& b) { return a.u0 < b.u0; });
            r.region = region_;
            r.column = column;
            rows_.push_back(std::move(r));
        }
        return 1;
    }

    void lines() {
        const size_t firstLine = out_.lines.size();
        std::vector<float> indent(rows_.size()), end(rows_.size());
        std::map<int, std::pair<float, float>> edges;   // of each region
        for (size_t i = 0; i < rows_.size(); ++i) {
            const Row& r = rows_[i];
            indent[i] = r.stretches.front().u0;
            for (const Stretch& s : r.stretches) end[i] = std::max(end[i], s.u1);
            const auto [it, made] = edges.try_emplace(r.region, indent[i], end[i]);
            if (!made) it->second = {std::min(it->second.first, indent[i]), std::max(it->second.second, end[i])};
        }
        unruledTables();
        for (size_t i = 0; i < rows_.size(); ++i) {
            Row& r = rows_[i];
            if (r.stretches[0].table >= 0) {
                tableLines(r.stretches[0].table, r.column);
                previous_ = -1;
                continue;
            }
            Line line;
            bool wide = false;
            write(r, line, wide);
            const Stretch& s = r.stretches[0];
            bool fresh = previous_ < 0 || rows_[static_cast<size_t>(previous_)].region != r.region;
            if (!fresh) {
                const Row& p = rows_[static_cast<size_t>(previous_)];
                const Stretch& b = p.stretches[0];
                const float step = s.v - b.v, size = std::max(s.size, b.size);
                const auto [left, right] = edges[r.region];
                const size_t before = static_cast<size_t>(previous_);
                const std::string& said = out_.lines.back().text;
                const char last = said.empty() ? ' ' : said.back();
                const bool full = right - end[before] < 0.12f * (right - left);
                fresh = std::fabs(s.size - b.size) > 0.15f * size || step > 1.75f * size || (leading_ > 0 && step > 1.35f * leading_) ||
                        (indent[i] - indent[before] > 0.8f * size && indent[before] - left < 0.5f * size) ||
                        (!full && (last == '.' || last == ':' || last == '!' || last == '?')) || (wide != wide_) || marker(line.text);
                if (!fresh && step > 0.5f * size) leading_ = step;
            }
            if (const int before = previous_ < 0 ? -1 : rows_[static_cast<size_t>(previous_)].table; r.table >= 0 || before >= 0)
                fresh = r.table != before;   // a table's rows stay together
            if (fresh) {
                out_.paragraphs.emplace_back();
                leading_ = 0;
            }
            Paragraph& p = out_.paragraphs.back();
            if (fresh) {
                p.size = s.size;
                p.font = out_.words[static_cast<size_t>(s.words[0].word)].font;
                p.column = r.column;
                p.table = r.table;
                p.item = r.table < 0 && marker(line.text);
            }
            wide_ = wide;
            previous_ = static_cast<int>(i);
            add(std::move(line), p);
        }
        for (size_t i = firstLine; i < out_.lines.size(); ++i)
            for (const int w : out_.lines[i].words) out_.words[static_cast<size_t>(w)].line = static_cast<int>(i);
        rows_.clear();
        previous_ = -1;
    }

    void stand(int table, const gfx::Rect& box, std::vector<Stretch>& to) {
        Stretch s;
        s.table = table;
        s.u0 = box.left;
        s.u1 = box.right;
        s.top = box.top;
        s.bottom = box.bottom;
        s.v = box.top + 8;
        s.size = 10;
        to.push_back(std::move(s));
    }

private:
    static float medianSize(const std::vector<Stretch>& all) {
        std::vector<float> sizes;
        for (const Stretch& s : all) sizes.push_back(s.size);
        std::nth_element(sizes.begin(), sizes.begin() + static_cast<std::ptrdiff_t>(sizes.size() / 2), sizes.end());
        return sizes[sizes.size() / 2];
    }

    /// A stripe down the region that parts it into columns to be read one after the other.
    bool gutter(const std::vector<Stretch>& all, float& gap0, float& gap1) const {
        if (all.size() < 6) return false;
        float left = 1e9f, right = -1e9f;
        for (const Stretch& s : all) {
            left = std::min(left, s.u0);
            right = std::max(right, s.u1);
        }
        const float size = medianSize(all);
        std::vector<const Stretch*> narrow;
        for (const Stretch& s : all) if (s.u1 - s.u0 < 0.62f * (right - left)) narrow.push_back(&s);
        if (narrow.size() < 6 || narrow.size() * 2 < all.size()) return false;
        std::sort(narrow.begin(), narrow.end(), [](const Stretch* a, const Stretch* b) { return a->u0 < b->u0; });
        float reach = narrow[0]->u1, best = 0;
        for (size_t i = 1; i < narrow.size(); ++i) {
            const float gap = narrow[i]->u0 - reach;
            if (gap > 0.8f * size && gap > best && columns(narrow, i, size)) {
                best = gap;
                gap0 = reach;
                gap1 = narrow[i]->u0;
            }
            reach = std::max(reach, narrow[i]->u1);
        }
        return best > 0;
    }
    /// Whether the first `n` and the rest are columns of text, and not the cells of rows.
    bool columns(const std::vector<const Stretch*>& all, size_t n, float size) const {
        struct Side {
            std::vector<float> at;
            float left = 1e9f, right = -1e9f, sum = 0, top = 1e9f, bottom = -1e9f;
            float width() const { return right - left; }
            float full() const { return sum / static_cast<float>(at.size()) / std::max(width(), 1.0f); }
        } a, b;
        for (size_t i = 0; i < all.size(); ++i) {
            Side& s = i < n ? a : b;
            s.at.push_back(all[i]->v);
            s.left = std::min(s.left, all[i]->u0);
            s.right = std::max(s.right, all[i]->u1);
            s.top = std::min(s.top, all[i]->top);
            s.bottom = std::max(s.bottom, all[i]->bottom);
            s.sum += all[i]->u1 - all[i]->u0;
        }
        if (a.at.size() < 3 || b.at.size() < 3) return false;
        if (std::min(a.bottom, b.bottom) - std::max(a.top, b.top) < 2.5f * size) return false;   // not side by side
        const std::vector<float>& few = a.at.size() < b.at.size() ? a.at : b.at;
        std::vector<float> many = a.at.size() < b.at.size() ? b.at : a.at;
        std::sort(many.begin(), many.end());
        size_t level = 0;
        for (const float v : few) {
            const auto it = std::lower_bound(many.begin(), many.end(), v - 0.25f * size);
            level += it != many.end() && *it < v + 0.25f * size ? 1 : 0;
        }
        const bool aligned = level * 3 >= few.size() * 2;   // not all: there may be a line above them, or a page number below
        return !aligned || (a.full() > 0.55f && b.full() > 0.55f && a.width() > 7 * size && b.width() > 7 * size);
    }

    /// A bullet or a number that begins an item of a list.
    static bool marker(const std::string& s) {
        const std::u32string t = fromUtf8(std::string_view(s).substr(0, 12));
        if (t.size() < 2) return false;
        if (t[0] == 0x2022 || t[0] == 0x25E6 || t[0] == 0x25AA || t[0] == 0x25CF || t[0] == 0x2023 || t[0] == 0x2043 || t[0] == 0x25A0) return true;
        if ((t[0] == '-' || t[0] == '*' || t[0] == 0x2013) && (t[1] == ' ' || t[1] == '\t')) return true;
        size_t i = t[0] == '(' ? 1 : 0, digits = 0;
        while (i < t.size() && t[i] >= '0' && t[i] <= '9') ++i, ++digits;
        return digits && digits < 3 && i + 1 < t.size() && (t[i] == '.' || t[i] == ')') && (t[i + 1] == ' ' || t[i + 1] == '\t');
    }

    void write(const Row& r, Line& line, bool& wide) const {
        std::vector<Placed> words;
        for (const Stretch& s : r.stretches) words.insert(words.end(), s.words.begin(), s.words.end());
        size_t leftward = 0;
        for (const Placed& w : words) leftward += out_.words[static_cast<size_t>(w.word)].leftward ? 1 : 0;
        if (leftward * 2 > words.size()) std::reverse(words.begin(), words.end());
        for (size_t i = 0; i < words.size(); ++i) {
            const Word& w = out_.words[static_cast<size_t>(words[i].word)];
            if (i) {
                const Placed &a = words[i - 1], &b = words[i];
                const float gap = std::max(a.u0, b.u0) - std::min(a.u1, b.u1), size = std::max(a.size, b.size);
                if (gap > 2 * size) {
                    line.text.push_back('\t');
                    wide = true;
                } else if (gap > kWordGap * std::min(a.size, b.size)) {
                    line.text.push_back(' ');
                }
            }
            line.text += w.text;
            line.words.push_back(words[i].word);
            line.box = i ? line.box.join(w.box) : w.box;
        }
    }

    void add(Line&& line, Paragraph& p) {
        const int n = static_cast<int>(out_.paragraphs.size()) - 1;
        line.paragraph = n;
        p.box = p.lines.empty() ? line.box : p.box.join(line.box);
        if (p.text.empty()) {
            p.text = line.text;
        } else {
            const std::u32string before = fromUtf8(p.text.size() > 16 ? std::string_view(p.text).substr(p.text.size() - 16) : std::string_view(p.text));
            const std::u32string after = fromUtf8(std::string_view(line.text).substr(0, 8));
            const size_t k = before.size();
            const bool row = p.table >= 0 || line.text.find('\t') != std::string::npos;
            if (!row && k > 1 && (before[k - 1] == '-' || before[k - 1] == 0x2010) && letter(before[k - 2]) && !after.empty() && lowerCase(after[0]))
                p.text.resize(p.text.size() - (before[k - 1] == '-' ? 1 : 3));
            else
                p.text.push_back(row ? '\n' : ' ');
            p.text += line.text;
        }
        p.lines.push_back(static_cast<int>(out_.lines.size()));
        out_.lines.push_back(std::move(line));
    }

    void tableLines(int index, int column) {
        const Table& t = out_.tables[static_cast<size_t>(index)];
        out_.paragraphs.emplace_back();
        Paragraph& p = out_.paragraphs.back();
        p.table = index;
        p.column = column;
        const std::vector<std::vector<int>>& inside = tableWords;
        for (size_t r = 0; r < t.rows.size(); ++r) {
            Line line;
            bool any = false;
            for (size_t c = 0; c < t.rows[r].size(); ++c) {
                if (c) line.text.push_back('\t');
                std::string cell = t.rows[r][c].text;
                std::replace(cell.begin(), cell.end(), '\n', ' ');
                line.text += cell;
                if (cell.empty()) continue;
                for (const int w : inside[static_cast<size_t>(index)]) {
                    const Word& word = out_.words[static_cast<size_t>(w)];
                    const gfx::Point middle = word.box.center();
                    if (!t.rows[r][c].box.contains(middle.x, middle.y)) continue;
                    line.words.push_back(w);
                    line.box = any ? line.box.join(word.box) : word.box;
                    p.size = std::max(p.size, word.size);
                    if (p.font < 0) p.font = word.font;
                    any = true;
                }
            }
            if (any) add(std::move(line), p);
        }
        if (p.lines.empty()) out_.paragraphs.pop_back();
    }

    /// Runs of rows whose stretches stand under one another.
    void unruledTables() {
        for (size_t i = 0; i < rows_.size();) {
            size_t end = i, many = 0;
            for (; end < rows_.size() && rows_[end].stretches[0].table < 0; ++end) {
                if (end > i && !(rows_[end].stretches[0].v > rows_[end - 1].stretches[0].v)) break;   // another column
                const bool several = rows_[end].stretches.size() > 1;
                if (!several && (end == i || rows_[end - 1].stretches.size() < 2)) break;   // two of one stretch are text
                many += several ? 1 : 0;
            }
            while (end > i && rows_[end - 1].stretches.size() < 2) --end;
            if (many >= 3) {
                std::vector<std::vector<std::vector<int>>> rows;
                for (size_t k = i; k < end; ++k) {
                    rows.emplace_back();
                    for (const Stretch& s : rows_[k].stretches) {
                        rows.back().emplace_back();
                        for (const Placed& w : s.words) rows.back().back().push_back(w.word);
                    }
                }
                Table t;
                if (alignedTable(out_, rows, t)) {
                    for (size_t k = i; k < end; ++k) rows_[k].table = static_cast<int>(out_.tables.size());
                    out_.tables.push_back(std::move(t));
                }
            }
            i = std::max(end, i + 1);
        }
    }

public:
    std::vector<std::vector<int>> tableWords;   // of the ruled tables

private:
    PageText& out_;
    Budget& budget_;
    std::vector<Row> rows_;
    int region_ = 0;
    int previous_ = -1;
    float leading_ = 0;
    bool wide_ = false;
};

} // namespace

PageText layOut(Collected&& page, Budget& budget) {
    PageText out;
    out.fonts = std::move(page.fonts);
    out.pictures = std::move(page.pictures);
    out.drawings = std::move(page.drawings);
    out.marks = std::move(page.marks);
    // By direction, the most used first.
    std::map<int, std::vector<const Glyph*>> turns;
    for (const Glyph& g : page.glyphs) {
        int degrees = static_cast<int>(std::lround(std::atan2(g.along.y, g.along.x) * 57.29578f));
        for (const int quarter : {-180, -90, 0, 90, 180}) if (std::abs(degrees - quarter) <= 5) degrees = quarter;
        turns[degrees == -180 ? 180 : degrees].push_back(&g);
    }
    std::vector<std::pair<int, std::vector<const Glyph*>>> order(turns.begin(), turns.end());
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second.size() > b.second.size(); });
    Reader reader(out, budget);
    bool tables = false;
    for (const auto& [degrees, glyphs] : order) {
        Frame frame;
        frame.degrees = static_cast<float>(degrees);
        const float r = static_cast<float>(degrees) * 0.017453292519943295f;
        frame.along = degrees == 0 ? gfx::Point{1, 0} : degrees == 90 ? gfx::Point{0, 1} : degrees == -90 ? gfx::Point{0, -1}
                                                    : degrees == 180  ? gfx::Point{-1, 0} : gfx::Point{std::cos(r), std::sin(r)};
        std::vector<Placed> words = reader.words(glyphs, frame);
        std::vector<Stretch> stands;
        if (degrees == 0 && !tables) {   // the page's own way up
            tables = true;
            reader.tableWords = ruledTables(out, page.rules);
            std::vector<bool> taken(out.words.size(), false);
            for (size_t t = 0; t < reader.tableWords.size(); ++t) {
                for (const int w : reader.tableWords[t]) taken[static_cast<size_t>(w)] = true;
                reader.stand(static_cast<int>(t), out.tables[t].box, stands);
            }
            std::erase_if(words, [&](const Placed& w) { return taken[static_cast<size_t>(w.word)]; });
        }
        std::vector<Stretch> all = reader.stretches(std::move(words));
        all.insert(all.end(), std::make_move_iterator(stands.begin()), std::make_move_iterator(stands.end()));
        reader.order(std::move(all), 0);
        reader.lines();
        if (budget.spent()) break;
    }
    for (Paragraph& p : out.paragraphs) {
        p.bold = true;
        for (const int l : p.lines)
            for (const int w : out.lines[static_cast<size_t>(l)].words) {
                const int f = out.words[static_cast<size_t>(w)].font;
                p.bold = p.bold && f >= 0 && out.fonts[static_cast<size_t>(f)].bold;
            }
    }
    int paragraph = -1;
    for (const Line& l : out.lines) {
        if (paragraph >= 0) out.text += l.paragraph == paragraph ? "\n" : "\n\n";
        paragraph = l.paragraph;
        out.text += l.text;
    }
    return out;
}

// ---- Searching -------------------------------------------------------------

std::vector<Match> search(const PageText& page, const std::string& query, bool matchCase, bool wholeWords, size_t most) {
    std::vector<Match> found;
    // Every character of the page in order, folded, with the word it is of; one space for any gap.
    struct Place {
        int word = -1;
        int index = 0;
        int line = 0;
    };
    std::u32string all;
    std::vector<Place> places;
    const auto folded = [&](char32_t c) {
        if (c == 0x2019 || c == 0x2018) c = '\'';
        else if (c == 0x201C || c == 0x201D) c = '"';
        else if (c == 0x2010 || c == 0x2011 || c == 0x2012 || c == 0x2013) c = '-';
        return matchCase ? c : foldCase(c);
    };
    for (size_t i = 0; i < page.lines.size(); ++i) {
        const Line& line = page.lines[i];
        // A word divided at the line's end is searched for whole.
        bool joined = false;
        if (all.size() > 1 && all.back() == '-' && letter(all[all.size() - 2]) && page.lines[i - 1].paragraph == line.paragraph && !line.words.empty()) {
            const std::u32string next = fromUtf8(page.words[static_cast<size_t>(line.words[0])].text);
            if (!next.empty() && lowerCase(next[0])) {
                all.pop_back();
                places.pop_back();
                joined = true;
            }
        }
        size_t from = 0;
        for (size_t k = 0; k < line.words.size(); ++k) {
            const Word& w = page.words[static_cast<size_t>(line.words[k])];
            const size_t at = line.text.find(w.text, from);
            const bool gap = k ? at != from : !joined;
            if (gap && !all.empty()) {
                all.push_back(' ');
                places.push_back({-1, 0, static_cast<int>(i)});
            }
            if (at != std::string::npos) from = at + w.text.size();
            int index = 0;
            for (const char32_t c : fromUtf8(w.text)) {
                all.push_back(folded(c));
                places.push_back({line.words[k], index++, static_cast<int>(i)});
            }
        }
    }
    std::u32string want;
    for (const char32_t c : fromUtf8(query)) {
        const bool blank = c <= 0x20 || c == 0xA0;
        if (!blank) want.push_back(folded(c));
        else if (!want.empty() && want.back() != ' ') want.push_back(' ');
    }
    while (!want.empty() && want.back() == ' ') want.pop_back();
    if (want.empty()) return found;
    const auto inWord = [](char32_t c) { return letter(c) || (c >= '0' && c <= '9') || c == '_' || c > 0x2E80; };
    for (size_t at = all.find(want); at != std::u32string::npos && found.size() < most; at = all.find(want, at + 1)) {
        const size_t end = at + want.size();
        if (wholeWords && ((at && inWord(all[at - 1]) && inWord(all[at])) || (end < all.size() && inWord(all[end]) && inWord(all[end - 1])))) continue;
        Match m;
        m.line = places[at].line;
        int line = -1;
        for (size_t i = at; i < end; ++i) {
            const Place& p = places[i];
            if (p.word < 0) {
                m.text.push_back(' ');
                continue;
            }
            const Word& w = page.words[static_cast<size_t>(p.word)];
            const std::u32string chars = fromUtf8(w.text);
            size_t last = i;
            while (last + 1 < end && places[last + 1].word == p.word) ++last;
            const size_t from = static_cast<size_t>(p.index), to = static_cast<size_t>(places[last].index);
            for (size_t k = from; k <= to && k < chars.size(); ++k) appendUtf8(m.text, chars[k]);
            // The part of the word's box from the first character to the last.
            float a = from && from <= w.ends.size() ? w.ends[from - 1] : 0, b = to < w.ends.size() ? w.ends[to] : 1;
            if (w.leftward) {
                std::swap(a, b);
                a = 1 - a;
                b = 1 - b;
            }
            gfx::Rect box = w.box;
            const int turn = (static_cast<int>(std::lround(w.angle)) + 360) % 360;
            if (turn == 0) box = {w.box.left + a * w.box.width(), w.box.top, w.box.left + b * w.box.width(), w.box.bottom};
            else if (turn == 180) box = {w.box.right - b * w.box.width(), w.box.top, w.box.right - a * w.box.width(), w.box.bottom};
            else if (turn == 90) box = {w.box.left, w.box.top + a * w.box.height(), w.box.right, w.box.top + b * w.box.height()};
            else if (turn == 270) box = {w.box.left, w.box.bottom - b * w.box.height(), w.box.right, w.box.bottom - a * w.box.height()};
            if (p.line == line) {
                m.boxes.back() = m.boxes.back().join(box);
            } else {
                m.boxes.push_back(box);
                m.context += (line >= 0 ? "\n" : "") + page.lines[static_cast<size_t>(p.line)].text;
                line = p.line;
            }
            i = last;
        }
        found.push_back(std::move(m));
    }
    return found;
}

} // namespace bro::pdf::read
