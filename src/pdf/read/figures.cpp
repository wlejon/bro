// Where the figures of a page are: what is drawn close together is one.

#include "pdf/read/article.h"

#include <algorithm>
#include <cmath>

namespace bro::pdf::read {

std::vector<gfx::IRect> clusters(std::vector<uint8_t> grid, int w, int h, int reach) {
    std::vector<gfx::IRect> boxes;
    std::vector<int> open;
    for (int start = 0; start < w * h; ++start) {
        if (!grid[static_cast<size_t>(start)]) continue;
        grid[static_cast<size_t>(start)] = 0;
        open.assign(1, start);
        gfx::IRect box{w, h, 0, 0};
        while (!open.empty()) {
            const int at = open.back(), x = at % w, y = at / w;
            open.pop_back();
            box = {std::min(box.left, x), std::min(box.top, y), std::max(box.right, x + 1), std::max(box.bottom, y + 1)};
            for (int j = std::max(0, y - reach); j <= std::min(h - 1, y + reach); ++j)
                for (int i = std::max(0, x - reach); i <= std::min(w - 1, x + reach); ++i) {
                    uint8_t& c = grid[static_cast<size_t>(j) * static_cast<size_t>(w) + static_cast<size_t>(i)];
                    if (!c) continue;
                    c = 0;
                    open.push_back(j * w + i);
                }
        }
        boxes.push_back(box);
    }
    return boxes;
}

std::vector<gfx::Rect> figuresOf(const PageText& page, float width, float height) {
    constexpr float kCell = 4;          // points: what is not further apart than about two of them is one
    constexpr float kMostCells = 1024;  // either way
    std::vector<gfx::Rect> found;
    if (!(width > 0) || !(height > 0)) return found;
    const float cell = std::max({kCell, width / kMostCells, height / kMostCells});
    const int w = static_cast<int>(width / cell) + 1, h = static_cast<int>(height / cell) + 1;
    std::vector<uint8_t> grid(static_cast<size_t>(w) * static_cast<size_t>(h), uint8_t{0});
    std::vector<gfx::Rect> drawn;
    const auto put = [&](gfx::Rect r) {
        if (!r.finite()) return;
        r = {std::max(r.left, 0.0f), std::max(r.top, 0.0f), std::min(r.right, width), std::min(r.bottom, height)};
        if (r.right < r.left || r.bottom < r.top) return;
        if (r.width() > width * 0.9f && r.height() > height * 0.9f) return;   // the paper itself, or a scan
        // Under a table there are its lines.
        for (const Table& t : page.tables) if (t.box.outset(3, 3).contains(r)) return;
        drawn.push_back(r);
        const int x0 = static_cast<int>(r.left / cell), x1 = std::min(w - 1, static_cast<int>(r.right / cell));
        const int y0 = static_cast<int>(r.top / cell), y1 = std::min(h - 1, static_cast<int>(r.bottom / cell));
        for (int y = y0; y <= y1; ++y) std::fill_n(grid.begin() + static_cast<std::ptrdiff_t>(y) * w + x0, x1 - x0 + 1, uint8_t{1});
    };
    const auto isLine = [](const gfx::Rect& r) { return r.height() < 2 && r.width() > 8; };
    const auto some = page.drawings.begin() + static_cast<std::ptrdiff_t>(std::min<size_t>(page.drawings.size(), 400));
    for (const Collected::Picture& p : page.pictures) put(p.box);
    for (const gfx::Rect& r : page.drawings) {
        // A line with nothing else drawn near it parts the text, or stands under a word.
        const gfx::Rect around = r.outset(0, 14);
        if (isLine(r) && std::none_of(page.drawings.begin(), some, [&](const gfx::Rect& o) { return !isLine(o) && !o.outset(0.1f, 0.1f).intersect(around).empty(); })) continue;
        put(r);
    }

    std::vector<gfx::Rect> boxes;
    for (const gfx::IRect& b : clusters(std::move(grid), w, h, 2))
        boxes.push_back({static_cast<float>(b.left) * cell, static_cast<float>(b.top) * cell, static_cast<float>(b.right) * cell, static_cast<float>(b.bottom) * cell});
    // One within another is part of it; and the box is that of what is in it.
    std::sort(boxes.begin(), boxes.end(), [](const gfx::Rect& a, const gfx::Rect& b) { return a.width() * a.height() > b.width() * b.height(); });
    for (const gfx::Rect& b : boxes) {
        if (found.size() >= 300) break;
        if (std::none_of(found.begin(), found.end(), [&](const gfx::Rect& f) { return f.contains(b.center().x, b.center().y); })) found.push_back(b);
    }
    for (gfx::Rect& f : found) {
        gfx::Rect exact{1e9f, 1e9f, -1e9f, -1e9f};
        for (const gfx::Rect& d : drawn)
            if (f.outset(1, 1).contains(d.center().x, d.center().y)) exact = {std::min(exact.left, d.left), std::min(exact.top, d.top), std::max(exact.right, d.right), std::max(exact.bottom, d.bottom)};
        if (exact.right > exact.left) f = exact;
    }
    // A frame around text is none.
    std::erase_if(found, [&](const gfx::Rect& f) {
        if (f.width() < 24 || f.height() < 16) return true;
        float written = 0;
        for (const Word& word : page.words) if (!word.hidden && f.contains(word.box.center().x, word.box.center().y)) written += word.box.width() * word.box.height();
        return written > 0.3f * f.width() * f.height();
    });
    std::sort(found.begin(), found.end(), [](const gfx::Rect& a, const gfx::Rect& b) { return a.top != b.top ? a.top < b.top : a.left < b.left; });
    return found;
}

} // namespace bro::pdf::read
