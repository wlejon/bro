// What a grid of heights says of the land: light and slope, what can be seen, and
// where water goes.

#include "geo/measure.h"
#include "geo/raster.h"
#include "util/parallel.h"

#include <algorithm>
#include <atomic>
#include <queue>

namespace bro::geo {

namespace {

constexpr float kGap = std::numeric_limits<float>::quiet_NaN();

// Horn's rise eastward and southward, metres a metre, from the eight neighbours.
// One that is missing counts as level with the pixel.
struct Rise {
    double east, south;
};
template <class F>
Raster fromRise(const Raster& r, F&& value) {
    Raster out = r.like(1);
    const float* v = r.band(0);
    util::parallelFor(r.h, 4, [&](size_t row) {
        const Pt cell = r.cell(static_cast<double>(row) + 0.5);
        for (uint32_t x = 0; x < r.w; ++x) {
            const float mid = v[row * r.w + x];
            if (std::isnan(mid)) continue;
            const auto at = [&](int dx, int dy) -> double {
                const int64_t cx = int64_t{x} + dx, cy = static_cast<int64_t>(row) + dy;
                if (cx < 0 || cy < 0 || cx >= r.w || cy >= r.h) {
                    // Off the grid: as the slope goes on from the other side.
                    const int64_t ox = int64_t{x} - dx, oy = static_cast<int64_t>(row) - dy;
                    if (ox < 0 || oy < 0 || ox >= r.w || oy >= r.h) return mid;
                    const float o = v[static_cast<size_t>(oy) * r.w + static_cast<size_t>(ox)];
                    return std::isnan(o) ? mid : 2.0 * mid - o;
                }
                const float s = v[static_cast<size_t>(cy) * r.w + static_cast<size_t>(cx)];
                return std::isnan(s) ? mid : s;
            };
            const double a = at(-1, -1), b = at(0, -1), c = at(1, -1), d = at(-1, 0), f = at(1, 0), g = at(-1, 1), h = at(0, 1), i = at(1, 1);
            out.v[row * r.w + x] = value(Rise{((c + 2 * f + i) - (a + 2 * d + g)) / (8 * cell.x), ((g + 2 * h + i) - (a + 2 * b + c)) / (8 * cell.y)});
        }
    });
    return out;
}

double shade(Rise s, double azimuth, double altitude, double steep) {
    // The light's direction and the ground's normal, x east, y north, z up.
    const double az = azimuth * kRad, al = altitude * kRad;
    const double nx = -s.east * steep, ny = s.south * steep, n = std::sqrt(nx * nx + ny * ny + 1);
    return std::max(0.0, (std::cos(al) * (std::sin(az) * nx + std::cos(az) * ny) + std::sin(al)) / n);
}

}  // namespace

Raster hillshade(const Raster& r, double azimuth, double altitude, double steep, bool soft) {
    return fromRise(r, [&](Rise s) -> float {
        const double main = shade(s, azimuth, altitude, steep);
        if (!soft) return static_cast<float>(main);
        const double around = (shade(s, azimuth - 60, altitude, steep) + shade(s, azimuth + 60, altitude, steep)) / 2;
        const double sky = 1 / std::sqrt(1 + (s.east * s.east + s.south * s.south) * steep * steep);
        return static_cast<float>(std::min(1.0, main * 0.55 + around * 0.3 + sky * 0.15));
    });
}

Raster slope(const Raster& r, double steep) {
    return fromRise(r, [&](Rise s) { return static_cast<float>(std::atan(std::hypot(s.east, s.south) * steep) * kDeg); });
}

Raster aspect(const Raster& r) {
    return fromRise(r, [](Rise s) {
        if (std::fabs(s.east) < 1e-9 && std::fabs(s.south) < 1e-9) return kGap;
        const double a = std::atan2(-s.east, s.south) * kDeg;  // down the slope
        return static_cast<float>(a < 0 ? a + 360 : a);
    });
}

// ---- viewshed ----------------------------------------------------------------------------

Raster viewshed(const Raster& r, Pt from, double eye, double target, double reach) {
    const Pt c = r.pixel(from);
    if (!(c.x >= 0 && c.y >= 0 && c.x < r.w && c.y < r.h)) fail("the viewpoint is not on the raster");
    const float ground = sample(r, 0, c.x, c.y, Pick::Bilinear);
    if (std::isnan(ground)) fail("the raster has no height at the viewpoint");
    const Pt cell = r.cell(c.y);
    const double top = ground + eye, bend = (1 - 0.13) / (2 * kEarth);
    const double far = reach > 0 ? reach : kInf;
    const auto x0 = static_cast<int64_t>(c.x), y0 = static_cast<int64_t>(c.y);
    const auto left = static_cast<int64_t>(std::max(0.0, std::floor(c.x - far / cell.x))), right = static_cast<int64_t>(std::min(r.w - 1.0, std::ceil(c.x + far / cell.x)));
    const auto up = static_cast<int64_t>(std::max(0.0, std::floor(c.y - far / cell.y))), down = static_cast<int64_t>(std::min(r.h - 1.0, std::ceil(c.y + far / cell.y)));
    Raster out = r.like(1);
    for (int64_t y = up; y <= down; ++y)
        for (int64_t x = left; x <= right; ++x)
            if (!std::isnan(r.at(0, static_cast<uint32_t>(x), static_cast<uint32_t>(y))) &&
                std::hypot((static_cast<double>(x) + 0.5 - c.x) * cell.x, (static_cast<double>(y) + 0.5 - c.y) * cell.y) <= far)
                out.v[static_cast<size_t>(y) * r.w + static_cast<size_t>(x)] = 0;
    // A line of sight to every pixel at the edge; each pixel on the way is seen
    // when it stands above all before it.
    std::vector<std::pair<int64_t, int64_t>> edge;
    for (int64_t x = left; x <= right; ++x) edge.emplace_back(x, up), edge.emplace_back(x, down);
    for (int64_t y = up; y <= down; ++y) edge.emplace_back(left, y), edge.emplace_back(right, y);
    std::vector<std::atomic<uint8_t>> seen(r.cells());
    util::parallelFor(edge.size(), 16, [&](size_t k) {
        const double dx = static_cast<double>(edge[k].first) + 0.5 - c.x, dy = static_cast<double>(edge[k].second) + 0.5 - c.y;
        const int steps = static_cast<int>(std::ceil(std::max(std::fabs(dx), std::fabs(dy))));
        double most = -kInf;
        for (int i = 1; i <= steps; ++i) {
            const double x = c.x + dx * i / steps, y = c.y + dy * i / steps;
            const double d = std::hypot((x - c.x) * cell.x, (y - c.y) * cell.y);
            if (d > far) break;
            const float s = sample(r, 0, x, y, Pick::Bilinear);
            if (std::isnan(s) || d <= 0) continue;
            const double low = s - d * d * bend - top;
            if ((low + target) / d >= most) {
                const auto px = std::min(static_cast<uint32_t>(std::max(x, 0.0)), r.w - 1), py = std::min(static_cast<uint32_t>(std::max(y, 0.0)), r.h - 1);
                seen[size_t{py} * r.w + px].store(1, std::memory_order_relaxed);
            }
            most = std::max(most, low / d);
        }
    });
    seen[static_cast<size_t>(y0) * r.w + static_cast<size_t>(x0)] = 1;
    for (size_t i = 0; i < seen.size(); ++i)
        if (seen[i].load(std::memory_order_relaxed) && !std::isnan(out.v[i])) out.v[i] = 1;
    return out;
}

// ---- water ----------------------------------------------------------------------------------

namespace {

constexpr int kDx[8] = {1, 1, 0, -1, -1, -1, 0, 1}, kDy[8] = {0, 1, 1, 1, 0, -1, -1, -1};
constexpr uint8_t kOff = 8, kNone = 9;

/// The cell a cell drains to; ~0 when it is off the grid.
uint32_t next(const Raster& r, const Drainage& d, uint32_t i) {
    const uint8_t k = d.way[i];
    if (k >= kOff) return ~0u;
    return static_cast<uint32_t>(static_cast<int64_t>(i) + kDx[k] + int64_t{kDy[k]} * r.w);
}

}  // namespace

// The flood of Barnes, Lehman and Mulla: from the edges inward, always on from the
// lowest cell reached, so every cell drains to the one it was reached from. Slopes
// that are steeper another way are then followed instead.
Drainage drainage(const Raster& r) {
    if (r.cells() > 0xFFFFFFF0u) fail("the raster is too large to drain; clip it first");
    Drainage d;
    d.filled = r.like(1);
    std::copy_n(r.band(0), r.cells(), d.filled.v.begin());
    auto& z = d.filled.v;
    const auto n = static_cast<uint32_t>(r.cells());
    d.way.assign(n, kNone);
    d.order.reserve(n);
    struct Open {
        float z;
        uint32_t turn, at;
        bool operator<(const Open& o) const { return z != o.z ? z > o.z : turn > o.turn; }
    };
    std::priority_queue<Open> open;
    std::vector<uint8_t> done(n);
    uint32_t turn = 0;
    const auto around = [&](uint32_t i, auto&& f) {
        const int64_t x = i % r.w, y = i / r.w;
        for (int k = 0; k < 8; ++k) {
            const int64_t cx = x + kDx[k], cy = y + kDy[k];
            f(k, cx < 0 || cy < 0 || cx >= r.w || cy >= r.h ? ~0u : static_cast<uint32_t>(cy * r.w + cx));
        }
    };
    for (uint32_t i = 0; i < n; ++i) {
        if (std::isnan(z[i])) {
            done[i] = 1;
            continue;
        }
        bool edge = false;
        around(i, [&](int, uint32_t o) { edge = edge || o == ~0u || std::isnan(z[o]); });
        if (!edge) continue;
        done[i] = 1;
        d.way[i] = kOff;
        open.push({z[i], turn++, i});
    }
    while (!open.empty()) {
        const uint32_t i = open.top().at;
        open.pop();
        d.order.push_back(i);
        around(i, [&](int k, uint32_t o) {
            if (o == ~0u || done[o]) return;
            done[o] = 1;
            d.way[o] = static_cast<uint8_t>((k + 4) % 8);
            z[o] = std::max(z[o], z[i]);
            open.push({z[o], turn++, o});
        });
    }
    // Among its lower neighbours a cell drains down the steepest. Heights only go
    // down that way, so there is no way round in a circle.
    util::parallelFor(r.h, 8, [&](size_t row) {
        const Pt cell = r.cell(static_cast<double>(row) + 0.5);
        const double diagonal = std::hypot(cell.x, cell.y);
        for (uint32_t x = 0; x < r.w; ++x) {
            const auto i = static_cast<uint32_t>(row * r.w + x);
            if (d.way[i] == kNone) continue;
            double best = 0;
            around(i, [&](int k, uint32_t o) {
                if (o == ~0u || std::isnan(z[o])) return;
                const double fall = (static_cast<double>(z[i]) - z[o]) / (k % 2 ? diagonal : k % 4 ? cell.y : cell.x);
                if (fall > best) best = fall, d.way[i] = static_cast<uint8_t>(k);
            });
        }
    });
    // Reached later is never lower; on a level floor the way is to one reached
    // earlier. Backwards, then, every cell comes before the one it drains to.
    std::reverse(d.order.begin(), d.order.end());
    return d;
}

Raster flow(const Raster& r, const Drainage& d) {
    Raster out = r.like(1);
    std::vector<double> sum(r.cells(), 1);
    for (const uint32_t i : d.order) {
        out.v[i] = static_cast<float>(sum[i]);
        if (const uint32_t to = next(r, d, i); to != ~0u) sum[to] += sum[i];
    }
    return out;
}

Raster watersheds(const Raster& r, const Drainage& d, const Raster& flow, std::span<const Pt> outlets, uint32_t snap) {
    Raster out = r.like(1);
    for (size_t k = 0; k < outlets.size(); ++k) {
        const Pt c = r.pixel(outlets[k]);
        if (!(c.x >= 0 && c.y >= 0 && c.x < r.w && c.y < r.h)) continue;
        const auto x0 = static_cast<int64_t>(c.x), y0 = static_cast<int64_t>(c.y), reach = static_cast<int64_t>(std::min(snap, 1000u));
        size_t best = static_cast<size_t>(y0) * r.w + static_cast<size_t>(x0);
        for (int64_t y = std::max<int64_t>(0, y0 - reach); y <= std::min<int64_t>(r.h - 1, y0 + reach); ++y)
            for (int64_t x = std::max<int64_t>(0, x0 - reach); x <= std::min<int64_t>(r.w - 1, x0 + reach); ++x)
                if (const size_t i = static_cast<size_t>(y) * r.w + static_cast<size_t>(x); flow.v[i] > flow.v[best] || std::isnan(flow.v[best])) best = i;
        out.v[best] = static_cast<float>(k + 1);
    }
    for (size_t k = d.order.size(); k-- > 0;) {  // from the outlets up
        const uint32_t i = d.order[k], to = next(r, d, i);
        if (std::isnan(out.v[i]) && to != ~0u) out.v[i] = out.v[to];
    }
    return out;
}

Raster basins(const Raster& r, const Drainage& d, const Raster& flow, double least) {
    Raster out = r.like(1);
    float count = 0;
    for (size_t k = d.order.size(); k-- > 0;) {
        const uint32_t i = d.order[k], to = next(r, d, i);
        if (to != ~0u) out.v[i] = out.v[to];
        else if (flow.v[i] > least) out.v[i] = ++count;
    }
    return out;
}

Layer streams(const Raster& r, const Drainage& d, const Raster& flow, double least) {
    const auto wet = [&](uint32_t i) { return flow.v[i] > least; };
    std::vector<uint8_t> into(r.cells()), order(r.cells()), equals(r.cells());
    for (const uint32_t i : d.order) {
        if (!wet(i)) continue;
        // Two of the same order make one of the next.
        if (order[i] == 0) order[i] = 1;
        else if (equals[i] > 1) ++order[i];
        const uint32_t to = next(r, d, i);
        if (to == ~0u) continue;
        ++into[to];
        if (order[i] > order[to]) order[to] = order[i], equals[to] = 1;
        else if (order[i] == order[to]) ++equals[to];
    }
    Layer out;
    out.name = "streams";
    out.epsg = r.epsg;
    const auto place = [&](uint32_t i) { return r.place(i % r.w + 0.5, i / r.w + 0.5); };
    for (const uint32_t i : d.order) {
        if (!wet(i) || into[i] == 1) continue;  // springs and junctions begin a line
        uint32_t last = i;
        out.point(place(i));
        for (uint32_t to = next(r, d, i); to != ~0u; to = next(r, d, to)) {
            out.point(place(to));
            if (into[to] != 1) break;
            last = to;
        }
        if (!out.closePart(Part::Line)) continue;
        out.cell("order", Cell::number(order[i]));
        out.cell("cells", Cell::number(flow.v[last]));
        out.closeFeature();
    }
    return out;
}

}  // namespace bro::geo
