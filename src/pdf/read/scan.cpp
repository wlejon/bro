#include "pdf/read/scan.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace bro::pdf::read {

namespace {

int lightOf(const uint8_t* p) { return (p[0] * 77 + p[1] * 151 + p[2] * 28) >> 8; }

/// What is darker than this is ink: between the dark and the light the page has (Otsu).
int inkBelow(const std::vector<uint8_t>& rgba) {
    double count[256] = {}, all = 0, sum = 0;
    const size_t n = rgba.size() / 4, step = std::max<size_t>(1, n / 1'000'000);
    for (size_t i = 0; i < n; i += step) {
        const int v = lightOf(rgba.data() + 4 * i);
        count[v] += 1;
        all += 1;
        sum += v;
    }
    double before = 0, part = 0, best = 0;
    int at = 128;
    for (int t = 0; t < 255; ++t) {
        before += count[t];
        part += t * count[t];
        if (before <= 0 || before >= all) continue;
        const double apart = part / before - (sum - part) / (all - before), v = before * (all - before) * apart * apart;
        if (v > best) best = v, at = t + 1;
    }
    return at;
}

} // namespace

float skewOf(const std::vector<uint8_t>& rgba, int w, int h) {
    if (w < 50 || h < 50) return 0;
    // The ink of a picture about 800 across, where a line of text is some pixels high.
    const int step = std::max(1, w / 800), ink = inkBelow(rgba);
    std::vector<std::pair<float, float>> dark;
    size_t seen = 0;
    for (int y = h / 40; y + step <= h - h / 40; y += step)
        for (int x = w / 40; x + step <= w - w / 40; x += step) {
            ++seen;
            int sum = 0;
            for (int j = 0; j < step; ++j) for (int i = 0; i < step; ++i) sum += lightOf(rgba.data() + (static_cast<size_t>(y + j) * static_cast<size_t>(w) + static_cast<size_t>(x + i)) * 4);
            if (sum < ink * step * step) dark.emplace_back(static_cast<float>(x) / static_cast<float>(step), static_cast<float>(y) / static_cast<float>(step));
        }
    if (dark.size() < 200 || dark.size() > seen / 2) return 0;

    // Along the lines the rows are full or empty: the most uneven rows are the straightest.
    const float middle = static_cast<float>(w) / static_cast<float>(step) / 2;
    const int margin = static_cast<int>(middle * 0.13f) + 2, rows = h / step + 2 * margin + 2;
    std::vector<int> row(static_cast<size_t>(rows));
    const auto uneven = [&](float degrees) {
        const float slope = std::tan(degrees * 0.017453293f);
        std::fill(row.begin(), row.end(), 0);
        for (const auto& [x, y] : dark) ++row[static_cast<size_t>(std::clamp(static_cast<int>(y - (x - middle) * slope) + margin, 0, rows - 1))];
        double sum = 0;
        for (size_t i = 1; i < row.size(); ++i) {
            const double d = row[i] - row[i - 1];
            sum += d * d;
        }
        return sum;
    };
    float best = 0;
    const double straight = uneven(0);
    double most = straight;
    const auto look = [&](float from, float to, float by) {
        for (float a = from; a <= to + by / 2; a += by) if (const double v = uneven(a); v > most) most = v, best = a;
    };
    look(-7, 7, 0.25f);
    look(best - 0.2f, best + 0.2f, 0.05f);
    return most > straight * 1.1 ? best : 0;
}

void turn(std::vector<uint8_t>& rgba, int w, int h, float degrees) {
    const float s = std::sin(degrees * 0.017453293f), c = std::cos(degrees * 0.017453293f);
    const float cx = static_cast<float>(w - 1) / 2, cy = static_cast<float>(h - 1) / 2;
    const std::vector<uint8_t> from = std::exchange(rgba, std::vector<uint8_t>(rgba.size(), uint8_t{255}));
    static constexpr uint8_t kPaper[4] = {255, 255, 255, 255};
    const auto at = [&](int x, int y) {
        return x < 0 || y < 0 || x >= w || y >= h ? kPaper : from.data() + (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
    };
    uint8_t* to = rgba.data();
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x, to += 4) {
            const float dx = static_cast<float>(x) - cx, dy = static_cast<float>(y) - cy, u = cx + dx * c + dy * s, v = cy - dx * s + dy * c;
            const int i = static_cast<int>(std::floor(u)), j = static_cast<int>(std::floor(v));
            if (i < -1 || j < -1 || i >= w || j >= h) continue;
            const float fx = u - static_cast<float>(i), fy = v - static_cast<float>(j);
            const uint8_t *a = at(i, j), *b = at(i + 1, j), *d = at(i, j + 1), *e = at(i + 1, j + 1);
            for (int k = 0; k < 4; ++k)
                to[k] = static_cast<uint8_t>((static_cast<float>(a[k]) * (1 - fx) + static_cast<float>(b[k]) * fx) * (1 - fy) + (static_cast<float>(d[k]) * (1 - fx) + static_cast<float>(e[k]) * fx) * fy + 0.5f);
        }
}

int despeckle(std::vector<uint8_t>& rgba, int w, int h, float scale) {
    const size_t all = static_cast<size_t>(w) * static_cast<size_t>(h);
    // Its soft edge goes with a spot: what is not quite paper counts.
    const int ink = (inkBelow(rgba) + 255) / 2;
    std::vector<uint8_t> dark(all);
    for (size_t i = 0; i < all; ++i) dark[i] = lightOf(rgba.data() + 4 * i) < ink ? 1 : 0;

    const float small = std::max(1.0f, 1.1f * scale), apart = 5 * scale;   // a full stop of 10 points is about 1.2 across
    const int cell = std::max(1, static_cast<int>(apart)), across = w / cell + 1, down = h / cell + 1;
    std::vector<uint8_t> written(static_cast<size_t>(across) * static_cast<size_t>(down));   // the cells with anything larger in them
    std::vector<size_t> open, spot, pixels;   // `pixels` of all the spots
    struct Spot { size_t from, to; int x, y; };
    std::vector<Spot> spots;
    for (size_t start = 0; start < all; ++start) {
        if (!dark[start]) continue;
        dark[start] = 0;
        open.assign(1, start);
        spot.clear();
        int x0 = w, y0 = h, x1 = 0, y1 = 0;
        bool large = false;
        while (!open.empty()) {
            const size_t at = open.back();
            open.pop_back();
            const int x = static_cast<int>(at % static_cast<size_t>(w)), y = static_cast<int>(at / static_cast<size_t>(w));
            x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
            large = large || static_cast<float>(x1 - x0 + 1) > small || static_cast<float>(y1 - y0 + 1) > small;
            if (large) written[static_cast<size_t>(y / cell) * static_cast<size_t>(across) + static_cast<size_t>(x / cell)] = 1;
            else spot.push_back(at);
            for (int j = std::max(0, y - 1); j <= std::min(h - 1, y + 1); ++j)
                for (int i = std::max(0, x - 1); i <= std::min(w - 1, x + 1); ++i) {
                    const size_t k = static_cast<size_t>(j) * static_cast<size_t>(w) + static_cast<size_t>(i);
                    if (!dark[k]) continue;
                    dark[k] = 0;
                    open.push_back(k);
                }
        }
        if (large) continue;
        const size_t from = pixels.size();
        pixels.insert(pixels.end(), spot.begin(), spot.end());
        spots.push_back({from, pixels.size(), (x0 + x1) / 2, (y0 + y1) / 2});
    }
    int gone = 0;
    for (const Spot& s : spots) {
        bool alone = true;
        for (int j = std::max(0, s.y / cell - 1); alone && j <= std::min(down - 1, s.y / cell + 1); ++j)
            for (int i = std::max(0, s.x / cell - 1); alone && i <= std::min(across - 1, s.x / cell + 1); ++i) alone = !written[static_cast<size_t>(j) * static_cast<size_t>(across) + static_cast<size_t>(i)];
        if (!alone) continue;
        for (size_t i = s.from; i < s.to; ++i) std::fill_n(rgba.begin() + static_cast<std::ptrdiff_t>(pixels[i] * 4), 4, uint8_t{255});
        ++gone;
    }
    return gone;
}

} // namespace bro::pdf::read
