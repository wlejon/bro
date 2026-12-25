// Tables: those drawn with lines, found from the grid the lines make, and
// those that only stand in columns.

#include "pdf/read/text.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace bro::pdf::read {

namespace {

constexpr size_t kMostRules = 3000;   // of each way
constexpr float kNear = 2.5f;         // points: lines this close are one

/// A line at `at`, from `from` to `to`: level ones at a y, upright ones at an x.
struct Rule {
    float at = 0, from = 0, to = 0;
    int group = 0;
};

/// Pieces of one line joined.
std::vector<Rule> joined(std::vector<Rule> all) {
    std::sort(all.begin(), all.end(), [](const Rule& a, const Rule& b) { return a.at != b.at ? a.at < b.at : a.from < b.from; });
    std::vector<Rule> out;
    for (size_t i = 0; i < all.size();) {
        size_t end = i + 1;   // those at one height
        while (end < all.size() && all[end].at - all[i].at < 1.0f) ++end;
        std::sort(all.begin() + static_cast<std::ptrdiff_t>(i), all.begin() + static_cast<std::ptrdiff_t>(end),
                  [](const Rule& a, const Rule& b) { return a.from < b.from; });
        Rule now = all[i];
        for (size_t k = i + 1; k < end; ++k) {
            if (all[k].from <= now.to + kNear) now.to = std::max(now.to, all[k].to);
            else {
                out.push_back(now);
                now = all[k];
            }
        }
        out.push_back(now);
        i = end;
    }
    std::erase_if(out, [](const Rule& r) { return r.to - r.from < 5; });
    if (out.size() > kMostRules) out.resize(kMostRules);
    return out;
}

/// The different places among them, in order.
std::vector<float> places(const std::vector<const Rule*>& rules) {
    std::vector<float> all;
    for (const Rule* r : rules) all.push_back(r->at);
    std::sort(all.begin(), all.end());
    std::vector<float> out;
    for (const float v : all) if (out.empty() || v - out.back() > kNear) out.push_back(v);
    return out;
}

bool covers(const std::vector<const Rule*>& rules, float at, float from, float to) {
    const float middle = (from + to) / 2;
    return std::any_of(rules.begin(), rules.end(), [&](const Rule* r) { return std::fabs(r->at - at) <= kNear + 0.5f && r->from <= middle && r->to >= middle; });
}

bool blank(const std::string& s) { return s.find_first_not_of(" \n\t") == std::string::npos; }

/// Rows and columns with nothing in them, as between double lines, taken out.
void tighten(Table& t) {
    std::erase_if(t.rows, [](const std::vector<Table::Cell>& row) {
        return std::all_of(row.begin(), row.end(), [](const Table::Cell& c) { return blank(c.text) && c.box.height() < 6; });
    });
    if (t.rows.empty()) return;
    for (size_t c = t.rows[0].size(); c--;) {
        const bool empty = std::all_of(t.rows.begin(), t.rows.end(), [&](const std::vector<Table::Cell>& row) { return blank(row[c].text) && row[c].box.width() < 6; });
        if (empty) for (auto& row : t.rows) row.erase(row.begin() + static_cast<std::ptrdiff_t>(c));
    }
}

} // namespace

std::string textOf(const PageText& page, std::vector<int> words, const char* between) {
    const auto box = [&](int w) -> const gfx::Rect& { return page.words[static_cast<size_t>(w)].box; };
    std::sort(words.begin(), words.end(), [&](int a, int b) { return box(a).bottom < box(b).bottom; });
    std::string out;
    for (size_t i = 0; i < words.size();) {
        size_t end = i + 1;
        while (end < words.size() && box(words[end]).bottom - box(words[i]).bottom < 0.5f * box(words[i]).height()) ++end;
        std::sort(words.begin() + static_cast<std::ptrdiff_t>(i), words.begin() + static_cast<std::ptrdiff_t>(end),
                  [&](int a, int b) { return box(a).left < box(b).left; });
        if (i) out += between;
        for (size_t k = i; k < end; ++k) {
            const Word& w = page.words[static_cast<size_t>(words[k])];
            if (k > i && w.box.left - box(words[k - 1]).right > 0.17f * w.size) out.push_back(' ');
            out += w.text;
        }
        i = end;
    }
    return out;
}

std::vector<std::vector<int>> ruledTables(PageText& page, const std::vector<gfx::Rect>& rules) {
    std::vector<std::vector<int>> taken;
    std::vector<Rule> level, upright;
    for (const gfx::Rect& r : rules) {
        if (r.width() >= r.height()) level.push_back({(r.top + r.bottom) / 2, r.left, r.right});
        if (r.height() >= r.width()) upright.push_back({(r.left + r.right) / 2, r.top, r.bottom});
    }
    level = joined(std::move(level));
    upright = joined(std::move(upright));
    if (level.size() < 2 || upright.size() < 2) return taken;

    // Lines that meet belong together.
    std::vector<int> parent(level.size() + upright.size());
    std::iota(parent.begin(), parent.end(), 0);
    const auto root = [&](int i) {
        while (parent[static_cast<size_t>(i)] != i) i = parent[static_cast<size_t>(i)] = parent[static_cast<size_t>(parent[static_cast<size_t>(i)])];
        return i;
    };
    for (size_t i = 0; i < level.size(); ++i)
        for (size_t k = 0; k < upright.size(); ++k) {
            const Rule &h = level[i], &v = upright[k];
            if (v.at >= h.from - kNear && v.at <= h.to + kNear && h.at >= v.from - kNear && h.at <= v.to + kNear)
                parent[static_cast<size_t>(root(static_cast<int>(i)))] = root(static_cast<int>(level.size() + k));
        }
    for (size_t i = 0; i < level.size(); ++i) level[i].group = root(static_cast<int>(i));
    for (size_t k = 0; k < upright.size(); ++k) upright[k].group = root(static_cast<int>(level.size() + k));
    std::vector<int> groups;
    for (const Rule& r : level) if (std::find(groups.begin(), groups.end(), r.group) == groups.end()) groups.push_back(r.group);

    std::vector<bool> used(page.words.size(), false);
    for (const int g : groups) {
        std::vector<const Rule*> hs, vs;
        for (const Rule& r : level) if (r.group == g) hs.push_back(&r);
        for (const Rule& r : upright) if (r.group == g) vs.push_back(&r);
        const std::vector<float> ys = places(hs), xs = places(vs);
        if (ys.size() < 2 || xs.size() < 2) continue;
        const size_t rows = ys.size() - 1, columns = xs.size() - 1;
        if (rows * columns < 2 || columns > 200 || rows * columns > 50'000) continue;

        // The words of each square of the grid.
        std::vector<std::vector<int>> inside(rows * columns);
        std::vector<int> all;
        for (size_t w = 0; w < page.words.size(); ++w) {
            if (used[w]) continue;
            const gfx::Point p = page.words[w].box.center();
            if (p.x < xs.front() || p.x >= xs.back() || p.y < ys.front() || p.y >= ys.back()) continue;
            const size_t c = static_cast<size_t>(std::upper_bound(xs.begin(), xs.end(), p.x) - xs.begin()) - 1;
            const size_t r = static_cast<size_t>(std::upper_bound(ys.begin(), ys.end(), p.y) - ys.begin()) - 1;
            inside[r * columns + c].push_back(static_cast<int>(w));
            all.push_back(static_cast<int>(w));
        }
        if (all.empty()) continue;

        Table t;
        t.ruled = true;
        t.box = {xs.front(), ys.front(), xs.back(), ys.back()};
        t.rows.assign(rows, std::vector<Table::Cell>(columns));
        std::vector<bool> covered(rows * columns, false);
        size_t full = 0, cells = 0;
        for (size_t r = 0; r < rows; ++r)
            for (size_t c = 0; c < columns; ++c) {
                Table::Cell& cell = t.rows[r][c];
                cell.box = {xs[c], ys[r], xs[c + 1], ys[r + 1]};
                if (covered[r * columns + c]) {
                    cell.across = cell.down = 0;
                    continue;
                }
                // It goes on until there is a line.
                size_t right = c + 1, bottom = r + 1;
                while (right < columns && !covered[r * columns + right] && !covers(vs, xs[right], ys[r], ys[r + 1])) ++right;
                const auto open = [&] {
                    for (size_t k = c; k < right; ++k) if (covered[bottom * columns + k] || covers(hs, ys[bottom], xs[k], xs[k + 1])) return false;
                    return true;
                };
                while (bottom < rows && open()) ++bottom;
                cell.across = static_cast<int>(right - c);
                cell.down = static_cast<int>(bottom - r);
                cell.box = {xs[c], ys[r], xs[right], ys[bottom]};
                std::vector<int> words;
                for (size_t y = r; y < bottom; ++y)
                    for (size_t x = c; x < right; ++x) {
                        covered[y * columns + x] = true;
                        const std::vector<int>& here = inside[y * columns + x];
                        words.insert(words.end(), here.begin(), here.end());
                    }
                cell.text = textOf(page, std::move(words), "\n");
                full += blank(cell.text) ? 0 : 1;
                ++cells;
            }
        tighten(t);
        // A frame around text, or the grid of a chart, is not a table.
        if (cells < 2 || full < 2 || full * 5 < cells || t.rows.empty() || t.rows[0].empty() || t.rows.size() * t.rows[0].size() < 2) continue;
        for (const int w : all) used[static_cast<size_t>(w)] = true;
        page.tables.push_back(std::move(t));
        taken.push_back(std::move(all));
    }
    return taken;
}

bool alignedTable(const PageText& page, const std::vector<std::vector<std::vector<int>>>& rows, Table& out) {
    struct Span {
        float from, to;
    };
    const auto boxOf = [&](const std::vector<int>& words) {
        gfx::Rect r = page.words[static_cast<size_t>(words[0])].box;
        for (const int w : words) r = r.join(page.words[static_cast<size_t>(w)].box);
        return r;
    };
    std::vector<Span> spans;
    float size = 0;
    size_t several = 0;
    for (const auto& row : rows) {
        if (row.size() < 2) continue;   // a line that runs on, or a heading: it does not say where columns are
        ++several;
        for (const auto& stretch : row) {
            const gfx::Rect b = boxOf(stretch);
            spans.push_back({b.left, b.right});
            size = std::max(size, page.words[static_cast<size_t>(stretch[0])].size);
            if (std::fabs(page.words[static_cast<size_t>(stretch[0])].angle) > 1) return false;
        }
    }
    if (several < 3) return false;
    std::sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) { return a.from < b.from; });
    std::vector<Span> columns;
    for (const Span& s : spans) {
        if (columns.empty() || s.from > columns.back().to + 0.3f * size) columns.push_back(s);
        else columns.back().to = std::max(columns.back().to, s.to);
    }
    if (columns.size() < 2 || columns.size() > 100) return false;
    if (columns.size() == 2 && columns[0].to - columns[0].from < 2.5f * size) return false;   // bullets or numbers beside a list
    const auto columnOf = [&](const gfx::Rect& b) {
        const float middle = (b.left + b.right) / 2;
        size_t best = 0;
        for (size_t c = 0; c < columns.size(); ++c) if (b.left >= columns[c].from - 0.5f * size || middle >= columns[c].from) best = c;
        return best;
    };
    size_t cells = 0;
    for (const auto& row : rows) {
        std::vector<Table::Cell> line(columns.size());
        for (const auto& stretch : row) {
            const gfx::Rect b = boxOf(stretch);
            Table::Cell& cell = line[columnOf(b)];
            const std::string text = textOf(page, stretch, " ");
            cell.box = cell.text.empty() ? b : cell.box.join(b);
            cell.text += (cell.text.empty() ? "" : " ") + text;
            out.box = out.box.join(b);
        }
        for (const Table::Cell& c : line) cells += c.text.empty() ? 0 : 1;
        // A row of one cell that is not the first column's goes on from the row above.
        if (row.size() == 1 && !out.rows.empty() && line[0].text.empty()) {
            for (size_t c = 0; c < line.size(); ++c) {
                if (line[c].text.empty()) continue;
                Table::Cell& above = out.rows.back()[c];
                above.text += (above.text.empty() ? "" : "\n") + line[c].text;
                above.box = above.box.join(line[c].box);
            }
            continue;
        }
        out.rows.push_back(std::move(line));
    }
    // Half of the cells or more must have something in them.
    return out.rows.size() >= 3 && cells * 2 >= out.rows.size() * columns.size();
}

} // namespace bro::pdf::read
