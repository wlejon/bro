// The water's surface to draw: fine near by, coarser far off, and not where the inside of a boat is.
#include "world_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>
#include <vector>

namespace bro::dynamics {

using namespace thin_detail;
using world_detail::BodyRec;

namespace {

constexpr double kAway = 0.05;        // of how far off it is: how long an edge may be
constexpr double kClose = 0.015;      // of a hull's reach: how long one through its side may be
constexpr int kDeepest = 30;

using Flat = WaterFaces::Flat;

double far(double x, double z) { return std::sqrt(x * x + z * z); }

// What was made of an edge, by its two ends.
struct Edges {
    std::vector<std::pair<std::uint64_t, std::int32_t>> at;
    static constexpr std::uint64_t kNo = ~std::uint64_t{0};
    void clear(std::size_t room) {
        std::size_t to = 64;
        while (to < 2 * room) to *= 2;
        at.assign(to, {kNo, 0});
    }
    std::pair<std::int32_t*, bool> find(std::int32_t a, std::int32_t b) {
        const std::uint64_t key = static_cast<std::uint64_t>(std::min(a, b)) << 32 | static_cast<std::uint32_t>(std::max(a, b));
        for (std::size_t i = key * 0x9E3779B97F4A7C15u >> 20 & (at.size() - 1);; i = (i + 1) & (at.size() - 1)) {
            if (at[i].first == key) return {&at[i].second, false};
            if (at[i].first != kNo) continue;
            at[i] = {key, -1};
            return {&at[i].second, true};
        }
    }
};

// Where the water's surface goes through a body's skin: rounds, each with what is inside on one side.
struct Waterline {
    struct Piece { Flat a, b; };
    std::vector<Piece> its;
    Flat middle;
    double reach = 0, fine = 0;

    // How far off it is; less than 0 inside.
    double from(double x, double z) const {
        const double off = far(x - middle.x, z - middle.z) - reach;
        if (off > 0.5 * reach) return off;
        double least = 1e30;
        int turns = 0;
        for (const Piece& p : its) {
            const double dx = p.b.x - p.a.x, dz = p.b.z - p.a.z, ax = x - p.a.x, az = z - p.a.z, l2 = dx * dx + dz * dz;
            const double s = l2 > 0 ? std::clamp((ax * dx + az * dz) / l2, 0.0, 1.0) : 0, ex = ax - s * dx, ez = az - s * dz;
            least = std::min(least, ex * ex + ez * ez);
            const double side = dx * az - dz * ax;
            if (p.a.z <= z && p.b.z > z) turns += side > 0;
            else if (p.a.z > z && p.b.z <= z) turns -= side < 0;
        }
        return (turns > 0 ? -1 : 1) * std::sqrt(least);
    }
};

// `height`(place): of the water there, about or in it. `faces`: of the skin, those to go by.
template <class Height>
Waterline lineOf(const WaterSkin& skin, const std::vector<std::int32_t>& faces, b3BodyId id, const Height& height) {
    Waterline line;
    const b3WorldTransform to = b3Body_GetTransform(id);
    std::vector<D3> x(skin.p.size() + skin.lids.size());
    std::vector<double> over(x.size());
    for (std::size_t i = 0; i < x.size(); i++) {
        const b3Vec3 r = b3RotateVector(to.q, toB3(i < skin.p.size() ? skin.p[i] : skin.lids[i - skin.p.size()]));
        x[i] = {to.p.x + r.x, to.p.y + r.y, to.p.z + r.z};
        over[i] = x[i].y - height(x[i]);
    }
    const auto cut = [&](const std::vector<std::int32_t>& t) {
        for (std::size_t i = 0; i < t.size(); i += 3) {
            Flat up, down;
            bool crosses = false;
            for (std::size_t e = 0; e < 3; e++) {
                auto a = static_cast<std::size_t>(t[i + e]), b = static_cast<std::size_t>(t[i + (e + 1) % 3]);
                if ((over[a] > 0) == (over[b] > 0)) continue;
                crosses = true;
                Flat& at = over[b] > 0 ? up : down;
                if (a > b) std::swap(a, b);   // (to the last bit where the face beside it has it)
                const double s = over[a] / (over[a] - over[b]);
                at = {x[a].x + (x[b].x - x[a].x) * s, x[a].z + (x[b].z - x[a].z) * s};
            }
            if (crosses) line.its.push_back({up, down});
        }
    };
    cut(faces);
    cut(skin.lid);
    if (line.its.empty()) return line;
    Flat lo{1e30, 1e30}, hi{-1e30, -1e30};
    for (const Waterline::Piece& p : line.its) {
        lo = {std::min(lo.x, p.a.x), std::min(lo.z, p.a.z)};
        hi = {std::max(hi.x, p.a.x), std::max(hi.z, p.a.z)};
    }
    line.middle = {(lo.x + hi.x) / 2, (lo.z + hi.z) / 2};
    line.reach = far(hi.x - lo.x, hi.z - lo.z) / 2;
    line.fine = std::max(1e-3, kClose * skin.reach);
    return line;
}

// Many x many squares `first` wide from x0, z0.
WaterFaces squares(double x0, double z0, double first, std::int32_t many) {
    WaterFaces s;
    for (std::int32_t j = 0; j <= many; j++) for (std::int32_t i = 0; i <= many; i++) s.v.push_back({x0 + i * first, z0 + j * first});
    for (std::int32_t j = 0; j < many; j++)
        for (std::int32_t i = 0; i < many; i++) {
            const auto p = static_cast<std::uint32_t>(j * (many + 1) + i), q = p + static_cast<std::uint32_t>(many) + 1;
            s.t.insert(s.t.end(), {p, q, p + 1, p + 1, q, q + 1});
        }
    return s;
}

// Those faces cut in two until their edges are no longer than coarse(x, z) (`ready`: they are), and at the
// hulls' sides finer; of them what is out of the hulls, or inside.
// Whether an edge is cut goes by that edge alone, so the two faces at it always agree.
// `was`: for each of its points which of from's it is, -1 for a new one.
template <class Coarse>
WaterFaces surfaceOf(const WaterFaces& from, const std::vector<Waterline>& hulls, bool inside, bool ready, const Coarse& coarse, std::vector<std::int32_t>* was = nullptr) {
    WaterFaces s;
    struct Vertex { double x, z, hull, fine; };   // hull: from the nearest, less than 0 inside; and how fine that is to be
    std::vector<Vertex> v;
    v.reserve(from.v.size() + 4096);
    const auto add = [&](double x, double z) {
        Vertex p{x, z, 1e30, 0};
        for (const Waterline& h : hulls) if (const double d = h.from(x, z); d < p.hull) p.hull = d, p.fine = h.fine;
        v.push_back(p);
        return static_cast<std::int32_t>(v.size()) - 1;
    };
    for (const Flat& p : from.v) add(p.x, p.z);
    using Three = std::array<std::int32_t, 3>;
    std::vector<Three> open, next, done;
    for (std::size_t i = 0; i < from.t.size(); i += 3) {
        const Three t{static_cast<std::int32_t>(from.t[i]), static_cast<std::int32_t>(from.t[i + 1]), static_cast<std::int32_t>(from.t[i + 2])};
        const Vertex &a = v[from.t[i]], &b = v[from.t[i + 1]], &c = v[from.t[i + 2]];
        const double near = std::min({std::abs(a.hull), std::abs(b.hull), std::abs(c.hull)});
        const auto to = [](const Vertex& p, const Vertex& q) { return (p.x - q.x) * (p.x - q.x) + (p.z - q.z) * (p.z - q.z); };
        const double l2 = std::max({to(a, b), to(b, c), to(c, a)});
        // (Fine enough already and far from any hull: most of a sea that was made before.)
        (ready && near * near >= l2 ? done : open).push_back(t);
    }
    Edges mids;
    const auto middle = [&](std::int32_t i, std::int32_t j) {
        const auto [to, fresh] = mids.find(i, j);
        if (!fresh) return *to;
        const Vertex a = v[static_cast<std::size_t>(i)], b = v[static_cast<std::size_t>(j)];
        const double l = far(a.x - b.x, a.z - b.z), x = (a.x + b.x) / 2, z = (a.z + b.z) / 2;
        // (A square's diagonal is as long as may be when its sides are.)
        bool cuts = !ready && l > 1.5 * coarse(x, z);
        cuts = cuts || (std::min(std::abs(a.hull), std::abs(b.hull)) < l && l > std::max(a.fine, b.fine));
        if (cuts) *to = add(x, z);
        return *to;
    };
    for (int deep = 0; deep < kDeepest && !open.empty(); deep++) {
        next.clear();
        mids.clear(2 * open.size());
        for (const Three& t : open) {
            Three m;
            int cuts = 0;
            for (std::size_t e = 0; e < 3; e++) m[e] = middle(t[e], t[(e + 1) % 3]), cuts += m[e] >= 0;
            if (!cuts) { done.push_back(t); continue; }
            std::size_t e = 0;   // where the one cut edge is, or the first of two that follow each other
            if (cuts == 1) while (m[e] < 0) e++;
            if (cuts == 2) while (m[e] < 0 || m[(e + 1) % 3] < 0) e++;
            const std::int32_t a = t[e], b = t[(e + 1) % 3], c = t[(e + 2) % 3], ab = m[e], bc = m[(e + 1) % 3], ca = m[(e + 2) % 3];
            if (cuts == 1) next.insert(next.end(), {Three{a, ab, c}, Three{ab, b, c}});
            else if (cuts == 2) next.insert(next.end(), {Three{ab, b, bc}, Three{a, ab, bc}, Three{a, bc, c}});
            else next.insert(next.end(), {Three{a, ab, ca}, Three{ab, b, bc}, Three{ca, bc, c}, Three{ab, bc, ca}});
        }
        std::swap(open, next);
    }
    done.insert(done.end(), open.begin(), open.end());

    // What is on the wrong side is left out.
    std::vector<std::int32_t> kept;
    std::size_t crossed = 0;
    const auto wrong = [&](std::int32_t i) { return (v[static_cast<std::size_t>(i)].hull < 0) != inside; };
    for (const Three& t : done) crossed += wrong(t[0]) != wrong(t[1]) || wrong(t[1]) != wrong(t[2]);
    mids.clear(2 * crossed);
    const auto side = [&](std::int32_t i, std::int32_t j) {
        const auto [to, fresh] = mids.find(i, j);
        if (!fresh) return *to;
        const Vertex a = v[static_cast<std::size_t>(std::min(i, j))], b = v[static_cast<std::size_t>(std::max(i, j))];
        const double at = a.hull / (a.hull - b.hull);
        v.push_back({a.x + (b.x - a.x) * at, a.z + (b.z - a.z) * at, 0, 0});
        return *to = static_cast<std::int32_t>(v.size()) - 1;
    };
    kept.reserve(3 * done.size());
    for (const Three& t : done) {
        if (wrong(t[0]) == wrong(t[1]) && wrong(t[1]) == wrong(t[2])) {
            if (!wrong(t[0])) kept.insert(kept.end(), {t[0], t[1], t[2]});
            continue;
        }
        std::int32_t k[4];
        int n = 0;
        for (std::size_t e = 0; e < 3; e++) {
            const std::int32_t a = t[e], b = t[(e + 1) % 3];
            const bool out = wrong(a), then = wrong(b);
            if (!out) k[n++] = a;
            if (out != then) k[n++] = side(a, b);
        }
        for (int e = 1; e + 1 < n; e++) kept.insert(kept.end(), {k[0], k[e], k[e + 1]});
    }
    std::vector<std::int32_t> now(v.size(), -1);
    for (const std::int32_t i : kept) {
        std::int32_t& to = now[static_cast<std::size_t>(i)];
        if (to < 0) {
            to = static_cast<std::int32_t>(s.v.size());
            s.v.push_back({v[static_cast<std::size_t>(i)].x, v[static_cast<std::size_t>(i)].z});
            if (was) was->push_back(static_cast<std::size_t>(i) < from.v.size() ? i : -1);
        }
        s.t.push_back(static_cast<std::uint32_t>(to));
    }
    return s;
}

}  // namespace

World::WaterMesh World::waterMesh(double atX, double atZ, double size, double cell) {
    WaterMesh out;
    Impl& s = *impl_;
    if (!s.sea.any() || !(size > 0) || !(cell > 0) || !std::isfinite(atX + atZ + size + cell)) return out;
    std::vector<Waterline> hulls;
    std::vector<std::pair<WaterFaces, double>> held;   // what is in them, and how high
    for (std::uint32_t slot = 0; slot < s.bodies.size(); slot++) {
        const BodyRec& r = s.bodies[slot];
        if (!r.alive || !b3Body_IsValid(r.id)) continue;
        const auto it = s.skins.find(slot);
        if (it == s.skins.end() || it->second.lid.empty() || !B3_ID_EQUALS(it->second.body, r.id)) continue;
        const b3Pos p = b3Body_GetPosition(r.id);
        if (std::max(std::abs(p.x - atX), std::abs(p.z - atZ)) > size) continue;
        if (Waterline line = lineOf(it->second, it->second.t, r.id, [&](D3 x) { return s.sea.at(x).height; }); !line.its.empty()) hulls.push_back(std::move(line));
        if (!(it->second.held > 0)) continue;
        const double level = levelIn(it->second, r.id);
        const std::vector<Waterline> in{lineOf(it->second, it->second.room, r.id, [&](D3) { return level; })};
        if (in[0].its.empty()) continue;
        const double wide = in[0].reach / 4;
        held.push_back({surfaceOf(squares(in[0].middle.x - 5 * wide, in[0].middle.z - 5 * wide, wide, 10), in, true, false, [&](double, double) { return wide; }), level});
    }

    // But for the hulls' sides it is kept from call to call, until what it is fine about has gone some way.
    WaterFaces& kept = s.waterFaces;
    const double strays = 4 * cell;
    std::vector<WaterFaces::Fine> fine{{atX, atZ, 0}};
    for (const Waterline& h : hulls) fine.push_back({h.middle.x, h.middle.z, h.reach});
    bool same = kept.size == size && kept.cell == cell && kept.about.size() == fine.size();
    for (std::size_t i = 0; i < fine.size() && same; i++)
        same = far(fine[i].x - kept.about[i].x, fine[i].z - kept.about[i].z) + std::abs(fine[i].reach - kept.about[i].reach) <= strays;
    // How long an edge about there may be, but for a hull's side: what waves are shorter than two of it are not drawn.
    const auto coarse = [&](double x, double z) {
        double off = 1e30;
        for (const WaterFaces::Fine& a : kept.about) off = std::min(off, far(x - a.x, z - a.z) - a.reach - strays);
        return std::max(cell, kAway * off);
    };
    if (!same) {
        kept.about = fine;
        // The first squares are the cell doubled so many times, and lie where the world has them: they do not swim along.
        double first = cell;
        while (first < size / 8) first *= 2;
        const auto many = static_cast<std::int32_t>(std::ceil(size / first)) + 1;
        const double x0 = (std::floor(atX / first) - many / 2) * first, z0 = (std::floor(atZ / first) - many / 2) * first;
        WaterFaces made = surfaceOf(squares(x0, z0, first, many), {}, false, false, coarse);
        kept.v = std::move(made.v);
        kept.t = std::move(made.t);
        kept.size = size;
        kept.cell = cell;
    }
    // Only the faces at a hull's side are cut; the rest are as they were, or left out inside. What is farther from
    // any side than its own edges are long is not cut, so the two agree where they meet.
    constexpr std::size_t lot = 512;
    std::vector<Flat> fresh;   // the points that are not kept's, numbered after them
    if (hulls.empty()) out.indices = kept.t;
    else {
        std::vector<double> off(kept.v.size(), 1e30);   // from the nearest side, less than 0 inside
        s.fanout().run((off.size() + lot - 1) / lot, [&](std::size_t q) {
            for (std::size_t i = q * lot; i < std::min(off.size(), (q + 1) * lot); i++)
                for (const Waterline& h : hulls) off[i] = std::min(off[i], h.from(kept.v[i].x, kept.v[i].z));
        });
        WaterFaces about;
        std::vector<std::uint32_t> whose;   // which of kept's each of about's points is
        std::vector<std::int32_t> now(kept.v.size(), -1);
        out.indices.reserve(kept.t.size() + 4096);
        for (std::size_t i = 0; i < kept.t.size(); i += 3) {
            const std::uint32_t* t = &kept.t[i];
            const Flat &a = kept.v[t[0]], &b = kept.v[t[1]], &c = kept.v[t[2]];
            const auto to = [](const Flat& p, const Flat& q) { return (p.x - q.x) * (p.x - q.x) + (p.z - q.z) * (p.z - q.z); };
            const double near = std::min({std::abs(off[t[0]]), std::abs(off[t[1]]), std::abs(off[t[2]])});
            if (near * near >= std::max({to(a, b), to(b, c), to(c, a)})) {
                if (off[t[0]] >= 0) out.indices.insert(out.indices.end(), t, t + 3);
                continue;
            }
            for (int e = 0; e < 3; e++) {
                std::int32_t& at = now[t[e]];
                if (at < 0) at = static_cast<std::int32_t>(about.v.size()), about.v.push_back(kept.v[t[e]]), whose.push_back(t[e]);
                about.t.push_back(static_cast<std::uint32_t>(at));
            }
        }
        std::vector<std::int32_t> was;
        const WaterFaces cut = surfaceOf(about, hulls, false, true, coarse, &was);
        std::vector<std::uint32_t> to(cut.v.size());
        for (std::size_t i = 0; i < to.size(); i++) {
            if (was[i] >= 0) { to[i] = whose[static_cast<std::size_t>(was[i])]; continue; }
            to[i] = static_cast<std::uint32_t>(kept.v.size() + fresh.size());
            fresh.push_back(cut.v[i]);
        }
        for (const std::uint32_t i : cut.t) out.indices.push_back(to[i]);
    }
    const std::size_t all = kept.v.size() + fresh.size();
    out.positions.resize(3 * all);
    out.normals.resize(3 * all);
    s.fanout().run((all + lot - 1) / lot, [&](std::size_t q) {
        for (std::size_t i = q * lot; i < std::min(all, (q + 1) * lot); i++) {
            const Flat& p = i < kept.v.size() ? kept.v[i] : fresh[i - kept.v.size()];
            const D3 at = s.sea.surface(p.x, p.z, coarse(p.x, p.z));
            const double l = std::sqrt(1 + at.x * at.x + at.z * at.z);
            const float x[3] = {static_cast<float>(p.x), static_cast<float>(at.y), static_cast<float>(p.z)};
            const float n[3] = {static_cast<float>(-at.x / l), static_cast<float>(1 / l), static_cast<float>(-at.z / l)};
            std::copy(x, x + 3, &out.positions[3 * i]);
            std::copy(n, n + 3, &out.normals[3 * i]);
        }
    });
    for (const auto& [in, level] : held) {
        const auto from = static_cast<std::uint32_t>(out.positions.size() / 3);
        for (const Flat& p : in.v) {
            out.positions.insert(out.positions.end(), {static_cast<float>(p.x), static_cast<float>(level), static_cast<float>(p.z)});
            out.normals.insert(out.normals.end(), {0, 1, 0});
        }
        for (const std::uint32_t i : in.t) out.indices.push_back(from + i);
    }
    return out;
}

}  // namespace bro::dynamics
