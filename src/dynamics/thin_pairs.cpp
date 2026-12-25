// Which edges, points and triangles of a world's thin things may come to touch each other before long
// (thin_solve.h). They are looked for some substeps ahead, each point taken to go on as it goes; while
// all are near enough to where that has them, the same ones will do. The few that are not (what whips
// about, what has just been struck) are looked for again by themselves.
#include "thin_solve.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <vector>

namespace bro::dynamics {

using namespace thin_detail;

namespace {

constexpr std::size_t kBoxes = 512;   // to a thread at a time
constexpr double kFar = 0.03;         // m: as far as what may touch is looked for
constexpr int kAhead = 8;             // substeps, at most, that what may touch is looked for ahead
constexpr double kAstray = 0.2;       // of how far a point goes by then: how far it may be from where it was going
constexpr double kRoam = 0.02;        // m: and never more than that
constexpr std::size_t kFewStray = 10; // one of so many points astray, or fewer: found again by themselves

}  // namespace

// Whether point i is not near enough to where it was going when pairs were looked for.
bool ThinSolve::astray(std::size_t i) const {
    const D3 off = pt[i].x - listed[i];
    const double most = roam[i] * roam[i];
    const D3 is = off - going[i] * (since * h), will = off + pt[i].v * h - going[i] * ((since + 1) * h);
    return dot(is, is) > most || dot(will, will) > most;
}

// The parts of the thin things that can touch.
void ThinSolve::parts() {
    std::uint32_t id = 0;
    const auto add = [&](std::size_t thing, std::int32_t edge, std::int32_t a, std::int32_t b, std::int32_t c) {
        const std::int32_t o = base[thing];
        elements.push_back({o + a, o + b, o + c, static_cast<std::int32_t>(thing), edge, id, t.things[thing]->desc.radius * 1.25f, {}});
    };
    bool sheets = false;
    // Each thing's of one kind, the led ones' last; their numbers go by the things alone, so that what
    // is known of two stays theirs when a thing begins or ends to be led.
    const auto all = [&](int kind, auto many, auto each) {
        std::vector<std::uint32_t> from;
        for (const auto& k : t.things) { from.push_back(id); if (k) id += static_cast<std::uint32_t>(many(*k)); }
        const std::uint32_t next = id;
        for (const bool those : {false, true}) {
            if (those) led[kind] = elements.size();
            for (std::size_t q = 0; q < t.things.size(); q++) {
                const Thin* k = t.things[q].get();
                if (!k || lone[q] || lists[q].led != those) continue;
                id = from[q];
                each(q, *k);
            }
        }
        id = next;
    };
    all(0, [](const Thin& k) { return k.edges.size(); }, [&](std::size_t q, const Thin& k) {
        sheets = sheets || k.sheet();
        for (std::size_t i = 0; i < k.edges.size(); i++, id++)
            if (const Thin::Edge& e = k.edges[i]; !e.cut) add(q, static_cast<std::int32_t>(i), e.a, e.b, e.b);
    });
    // (A point meets triangles alone.)
    points = elements.size();
    all(1, [&](const Thin& k) { return sheets ? k.count() : 0; }, [&](std::size_t q, const Thin& k) {
        for (std::int32_t i = 0; i < static_cast<std::int32_t>(sheets ? k.count() : 0); i++, id++) add(q, kNone, i, i, i);
    });
    faces = elements.size();
    all(2, [](const Thin& k) { return k.desc.triangles.size() / 3; }, [&](std::size_t q, const Thin& k) {
        for (std::size_t i = 0; i < k.desc.triangles.size(); i += 3, id++) {
            const std::int32_t* c = &k.desc.triangles[i];
            add(q, static_cast<std::int32_t>(i), c[0], c[1], c[2]);
        }
    });
}

// How far from where it goes a point may be, and the box of an element of such points at both ends of the time.
void ThinSolve::expect(std::size_t i) {
    going[i] = pt[i].v;
    listed[i] = pt[i].x - pt[i].v * (since * h);
    if (lone[thingOf(static_cast<std::int32_t>(i))]) { roam[i] = 1e30; return; }   // (wherever it goes, it meets nothing)
    roam[i] = 0.5 * static_cast<double>(pt[i].radius) + std::min(kRoam, kAstray * length(pt[i].v - goes) * until * h);
}

void ThinSolve::box(Element& e) const {
    e.in = {};
    for (int w = 0; w < 2; w++)
        for (std::int32_t q : {e.a, e.b, e.c}) {
            const auto at = static_cast<std::size_t>(q);
            e.in.take(w, listed[at] + (going[at] - goes) * (w * until * h), e.reach + roam[at]);
        }
}

// Whether the two of a couple may come within `by` of each other while its points are no farther from
// where they go than they may be. (Between the ends of the time they come together no faster than any
// point of the one goes to any of the other; boxes about what lies aslant tell little.)
bool ThinSolve::nears(const Couple& c, double by) const {
    const int ones = c.kind == Contact::Face ? 1 : 2;
    double stray[2] = {}, goes2 = 0;
    D3 x[4], go[4];
    for (int i = 0; i < 4; i++) {
        const auto at = static_cast<std::size_t>(c.p[i]);
        x[i] = listed[at];
        go[i] = going[at] * (until * h);
        stray[i < ones ? 0 : 1] = std::max(stray[i < ones ? 0 : 1], roam[at]);
    }
    for (int i = 0; i < ones; i++) for (int j = ones; j < 4; j++) goes2 = std::max(goes2, dot(go[i] - go[j], go[i] - go[j]));
    const double close = by + stray[0] + stray[1], come = std::sqrt(goes2);
    const auto apart = [&] {
        D3 d;
        if (ones == 1) {
            double o[3];
            nearestOfFace(x[0], x[1], x[2], x[3], o);
            d = x[0] - x[1] * o[0] - x[2] * o[1] - x[3] * o[2];
        } else {
            double s, u;
            nearestOfEdges(x[0], x[1], x[2], x[3], s, u);
            d = x[0] * (1 - s) + x[1] * s - x[2] * (1 - u) - x[3] * u;
        }
        return length(d);
    };
    const double first = apart();
    // (By then they are no more than `come` nearer, or farther: mostly that is enough to tell.)
    if (first <= close) return true;
    if (first > close + come) return false;
    for (int i = 0; i < 4; i++) x[i] += go[i];
    return first + apart() <= 2 * close + come;
}

// Two elements whose boxes meet, as a contact still to be worked out, when they may touch.
void ThinSolve::meet(std::int32_t i, std::int32_t j, std::vector<Couple>& out) const {
    const std::vector<Element>& el = elements;
    const std::size_t edges = points;
    if (i > j) std::swap(i, j);
    const Element &a = el[static_cast<std::size_t>(i)], &b = el[static_cast<std::size_t>(j)];
    const auto ui = static_cast<std::size_t>(i), uj = static_cast<std::size_t>(j);
    const bool edgeEdge = uj < edges, face = ui >= edges && ui < faces && uj >= faces;
    if (!edgeEdge && !face) return;
    if (!knotOf.empty())
        for (const std::int32_t p : {a.a, a.b, a.c})
            if (const std::int32_t place = knotOf[static_cast<std::size_t>(p)]; place != kNone)
                for (const std::int32_t q : {b.a, b.b, b.c}) if (knotOf[static_cast<std::size_t>(q)] == place) return;
    const Thin &ka = *t.things[static_cast<std::size_t>(a.thing)], &kb = *t.things[static_cast<std::size_t>(b.thing)];
    Couple p;
    p.kind = face ? Contact::Face : Contact::Edges;
    p.own = a.thing == b.thing && !ka.sheet();
    p.apart = static_cast<double>(ka.desc.radius) + kb.desc.radius;
    if (face) {
        const std::int32_t* c = &kb.desc.triangles[static_cast<std::size_t>(b.edge)];
        const std::int32_t o = base[static_cast<std::size_t>(b.thing)];
        p.p[0] = a.a; p.p[1] = o + c[0]; p.p[2] = o + c[1]; p.p[3] = o + c[2];
    } else {
        p.p[0] = a.a; p.p[1] = a.b; p.p[2] = b.a; p.p[3] = b.b;
    }
    if (a.thing == b.thing) {
        if (!ka.desc.touchSelf) return;
        if (ka.sheet()) {
            // (Neighbours stay as they were made.)
            for (int m = 0; m < (face ? 1 : 2); m++) for (int n = face ? 1 : 2; n < 4; n++) if (p.p[m] == p.p[n]) return;
        } else {
            // A cord cannot meet itself sooner than it can turn back (half round, as thick as it is).
            const double sa = ka.along(ka.edges[static_cast<std::size_t>(a.edge)].a), ea = sa + ka.edges[static_cast<std::size_t>(a.edge)].rest;
            const double sb = ka.along(ka.edges[static_cast<std::size_t>(b.edge)].a), eb = sb + ka.edges[static_cast<std::size_t>(b.edge)].rest;
            double gap = std::max(sb - ea, sa - eb);
            if (ka.desc.closed) gap = std::min(gap, ka.length() - (std::max(ea, eb) - std::min(sa, sb)));
            if (gap < 1.6 * p.apart) return;
        }
    } else if (!(ka.desc.layers & kb.desc.mask) || !(kb.desc.layers & ka.desc.mask)) {
        return;
    }
    if (!nears(p, static_cast<double>(a.reach) + b.reach)) return;
    if (a.thing == b.thing && ka.sheet()) {
        // What was made nearer than it is thick may be as near as it was made.
        const std::int32_t o = base[static_cast<std::size_t>(a.thing)];
        double near2 = 1e30;
        for (int m = 0; m < (face ? 1 : 2); m++) for (int n = face ? 1 : 2; n < 4; n++) near2 = std::min(near2, ka.restDistance2(p.p[m] - o, p.p[n] - o));
        p.apart = std::min(p.apart, 0.7 * std::sqrt(near2));
    }
    p.friction = std::sqrt(ka.desc.friction * kb.desc.friction);
    p.key = static_cast<std::uint64_t>(a.id) << 32 | static_cast<std::uint64_t>(b.id) << 1;
    out.push_back(p);
}

// Each lot of them that lie near each other in a box, those boxes by lots in others, up to the last lot:
// what misses a box misses all that is in it.
ThinSolve::Tree ThinSolve::grow(const std::vector<std::int32_t>& those) const {
    const std::vector<Element>& el = elements;
    Tree tree;
    Span about;
    for (const std::int32_t i : those) about.take(el[static_cast<std::size_t>(i)].in);
    const float* all = about.at;
    const D3 lo{all[0], all[1], all[2]};
    const double wide = std::max({1e-9, -all[6] - lo.x, -all[7] - lo.y, -all[8] - lo.z});
    // By place: the bits of the three in turn, so that what is near in one number is near in all.
    const auto spread = [](double u) {
        auto v = static_cast<std::uint32_t>(std::clamp(u, 0.0, 1.0) * 1023);
        v = (v | v << 16) & 0x030000ff;
        v = (v | v << 8) & 0x0300f00f;
        v = (v | v << 4) & 0x030c30c3;
        return (v | v << 2) & 0x09249249;
    };
    struct Cell { std::uint32_t at; std::int32_t i; };
    std::vector<Cell> cells, sorted(those.size());
    cells.reserve(those.size());
    tree.order.reserve(those.size());
    for (const std::int32_t i : those) {
        const float* in = el[static_cast<std::size_t>(i)].in.at;
        const D3 c = (D3{in[0] - in[6], in[1] - in[7], in[2] - in[8]} * 0.5 - lo) * (1 / wide);
        cells.push_back({spread(c.x) << 2 | spread(c.y) << 1 | spread(c.z), i});
    }
    for (int by = 0; by < 30; by += 10) {   // ten bits at a time, each keeping the order of the last
        std::size_t many[1025] = {};
        for (const Cell& c : cells) many[(c.at >> by & 1023) + 1]++;
        for (int i = 0; i < 1024; i++) many[i + 1] += many[i];
        for (const Cell& c : cells) sorted[many[c.at >> by & 1023]++] = c;
        cells.swap(sorted);
    }
    for (const Cell& c : cells) tree.order.push_back(c.i);
    if (cells.empty()) return tree;
    tree.level.emplace_back((cells.size() + kLeaf - 1) / kLeaf);
    for (std::size_t i = 0; i < cells.size(); i++) tree.level[0][i / kLeaf].set(i % kLeaf, el[static_cast<std::size_t>(cells[i].i)].in);
    while (tree.level.back().size() > 1) {
        const std::vector<Spans>& under = tree.level.back();
        std::vector<Spans> over((under.size() + kLeaf - 1) / kLeaf);
        for (std::size_t i = 0; i < under.size(); i++) over[i / kLeaf].set(i % kLeaf, under[i].all());
        tree.level.push_back(std::move(over));
    }
    return tree;
}

// Each lot of the one with those of the other that it may touch; of one with itself, each two once.
template <class Of>
void ThinSolve::among(const Tree& one, const Tree& other, const Of& which) {
    const bool itself = &one == &other;
    if (one.order.empty() || other.order.empty()) return;
    gatherAll(one.level[0].size(), 4, couples, [&](std::size_t first, std::size_t last, std::vector<Couple>& out) {
        for (std::size_t s = first; s < last; s++) {
            const Spans& mine = one.level[0][s];
            const Span all = mine.all();
            const std::size_t many = std::min(kLeaf, one.order.size() - s * kLeaf);
            struct Part { std::size_t level, lot; } todo[64];
            int n = 0;
            for (todo[n++] = {other.level.size() - 1, 0}; n > 0;) {
                const auto [level, lot] = todo[--n];
                const Spans& those = other.level[level][lot];
                if (level > 0) {
                    for (unsigned near = those.near(all); near;) {   // (the last first: they are taken from the end)
                        const auto k = static_cast<std::size_t>(std::bit_width(near) - 1);
                        near ^= 1u << k;
                        const std::size_t in = lot * kLeaf + k;
                        std::size_t end = in + 1;                    // the first lot after those in it
                        for (std::size_t l = level; l > 1; l--) end *= kLeaf;
                        if (!itself || end > s) todo[n++] = {level - 1, in};
                    }
                    continue;
                }
                for (std::size_t i = 0; i < many; i++) {
                    unsigned near = those.near(mine.of(i));
                    if (itself && lot == s) near &= ~0u << (i + 1);
                    for (; near; near &= near - 1) {
                        const std::int32_t a = one.order[s * kLeaf + i], b = other.order[lot * kLeaf + static_cast<std::size_t>(std::countr_zero(near))];
                        if (which(a, b)) meet(a, b, out);
                    }
                }
            }
        }
    });
}

void ThinSolve::findPairs() {
    if (elements.empty() && roam.size() == pt.size()) return;   // (nothing here can touch anything thin)
    if (roam.size() != pt.size() || since >= until) return pairs();
    strays.clear();
    for (std::size_t i = 0; i < pt.size(); i++) if (astray(i)) strays.push_back(static_cast<std::int32_t>(i));
    if (strays.empty()) return;
    if (strays.size() * kFewStray > pt.size() || !pairsOf()) pairs();
}

// What the strays may come to touch, in place of what they might have. False when that will not do.
bool ThinSolve::pairsOf() {
    std::vector<std::uint8_t> stray(pt.size(), 0), again(elements.size(), 0);
    for (const std::int32_t i : strays) {
        stray[static_cast<std::size_t>(i)] = 1;
        expect(static_cast<std::size_t>(i));
    }
    const auto its = [&](std::int32_t i) { return stray[static_cast<std::size_t>(i)] != 0; };
    team.run((elements.size() + kBoxes - 1) / kBoxes, [&](std::size_t lot) {
        for (std::size_t i = lot * kBoxes; i < std::min(elements.size(), (lot + 1) * kBoxes); i++)
            if (Element& e = elements[i]; its(e.a) || its(e.b) || its(e.c)) again[i] = 1, box(e);
    });
    const std::size_t ends[4] = {0, points, faces, elements.size()};
    std::vector<std::int32_t> those[3];
    for (std::size_t kind = 0; kind < 3; kind++)
        for (std::size_t i = ends[kind]; i < ends[kind + 1]; i++) {
            if (!again[i]) continue;
            if (i >= led[kind]) return false;
            const Element& e = elements[i];
            those[kind].push_back(static_cast<std::int32_t>(i));
            // (What is led was only taken where any of the others were.)
            Span all = others;
            all.take(e.in);
            if (led[kind] < ends[kind + 1] && !all.same(others)) return false;
            Tree& tree = trees[kind];
            auto place = static_cast<std::size_t>(inOrder[i]);
            tree.level[0][place / kLeaf].set(place % kLeaf, e.in);
            for (std::size_t l = 1; l < tree.level.size(); l++) place /= kLeaf, tree.level[l][place / kLeaf].take(place % kLeaf, e.in);
        }
    std::erase_if(couples, [&](const Couple& c) { return its(c.p[0]) || its(c.p[1]) || its(c.p[2]) || its(c.p[3]); });
    const auto any = [](std::int32_t, std::int32_t) { return true; };
    const Tree lines = grow(those[0]), dots = grow(those[1]), sides = grow(those[2]);
    among(lines, trees[0], [&](std::int32_t i, std::int32_t j) { return !again[static_cast<std::size_t>(j)] || i < j; });
    among(lines, trees[3], any);
    among(dots, trees[2], any);
    among(dots, trees[5], any);
    among(sides, trees[1], [&](std::int32_t, std::int32_t j) { return !again[static_cast<std::size_t>(j)]; });
    among(sides, trees[4], any);
    return true;
}

// What of the thin things may come to touch before long.
void ThinSolve::pairs() {
    if (lone.empty()) {
        const auto& all = t.things;
        lone.assign(all.size(), 1);
        for (std::size_t a = 0; a < all.size(); a++)
            for (std::size_t b = 0; b < all.size() && all[a]; b++)
                if (all[b] && (a == b ? all[a]->desc.touchSelf : (all[a]->desc.layers & all[b]->desc.mask) && (all[b]->desc.layers & all[a]->desc.mask))) lone[a] = 0;
    }
    // (What all of them do together brings none of them nearer.)
    goes = {};
    for (const Point& p : pt) goes += p.v;
    goes = goes * (1.0 / static_cast<double>(std::max<std::size_t>(1, pt.size())));
    // (For as long as suits all but the few fastest.)
    std::vector<double> fast(pt.size());
    for (std::size_t i = 0; i < pt.size(); i++) fast[i] = length(pt[i].v - goes);
    const std::size_t most = fast.size() - 1 - fast.size() / (4 * kFewStray);
    std::nth_element(fast.begin(), fast.begin() + static_cast<std::ptrdiff_t>(most), fast.end());
    until = static_cast<int>(std::clamp(kFar / std::max(1e-9, fast[most] * h), 2.0, static_cast<double>(kAhead)));
    since = 0;
    listed.resize(pt.size());
    going.resize(pt.size());
    roam.resize(pt.size());
    for (std::size_t i = 0; i < pt.size(); i++) expect(i);
    couples.clear();
    if (elements.empty()) parts();
    if (elements.size() < 2) return;
    team.run((elements.size() + kBoxes - 1) / kBoxes, [&](std::size_t lot) {
        for (std::size_t i = lot * kBoxes; i < std::min(elements.size(), (lot + 1) * kBoxes); i++) box(elements[i]);
    });
    others = {};
    for (std::size_t i = 0; i < led[0]; i++) others.take(elements[i].in);
    const std::size_t ends[4] = {0, points, faces, elements.size()};
    inOrder.resize(elements.size());
    team.run(6, [&](std::size_t which) {
        const std::size_t kind = which % 3;
        const bool those = which >= 3;
        // (Of the led ones, which only the others can meet, those where any of the others are.)
        std::vector<std::int32_t> list;
        for (std::size_t i = those ? led[kind] : ends[kind]; i < (those ? ends[kind + 1] : led[kind]); i++)
            if (!those || !others.apart(elements[i].in)) list.push_back(static_cast<std::int32_t>(i));
        Tree& tree = trees[which];
        tree = grow(list);
        for (std::size_t i = 0; i < tree.order.size(); i++) inOrder[static_cast<std::size_t>(tree.order[i])] = static_cast<std::int32_t>(i);
    });
    const auto any = [](std::int32_t, std::int32_t) { return true; };
    among(trees[0], trees[0], any);
    among(trees[0], trees[3], any);
    among(trees[1], trees[2], any);
    among(trees[1], trees[5], any);
    among(trees[4], trees[2], any);
}

}  // namespace bro::dynamics
