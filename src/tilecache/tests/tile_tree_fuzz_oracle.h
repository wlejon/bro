#pragma once

// Deep stateful randomized property oracle & targeted edge-case conformance
// tests for bro::tilecache::TileTree (eviction, slot conservation, in-flight
// parent->child abandon cascading, refreshRegion spatial precision, drawSet
// front-to-back ordering & non-overlap coverage, Domain::locate cross-root
// round-trips, and lookupHash determinism).

#include "tilecache/tile_tree.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::tilecache::fuzz_oracle {

struct Rng64 {
    uint64_t state = 0x9E3779B97F4A7C15ULL;
    uint64_t next() {
        uint64_t x = state;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        state = x;
        return x * 2685821657736338717ULL;
    }
    uint32_t range(uint32_t n) { return n ? static_cast<uint32_t>(next() % n) : 0; }
    double unit() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }
    double uniform(double lo, double hi) { return lo + (hi - lo) * unit(); }
};

struct InFlightEntry {
    TileId id;
    uint32_t slot = 0;
    bool wasReadyAgain = false;
};

template <typename CheckFn>
void verifyAllInvariants(const TileTree& tree,
                         const std::unordered_map<uint64_t, InFlightEntry>& inFlight,
                         const View& lastView,
                         bool viewHasFrustum,
                         const std::string& tag,
                         CheckFn&& chk) {
    const Config& cfg = tree.config();
    const uint32_t cap = cfg.capacity;

    chk(tree.resident() <= cap, tag + ": resident() <= capacity");
    chk(tree.wanted() <= cap, tag + ": wanted() <= capacity");
    chk(tree.stale() <= tree.wanted(), tag + ": stale() <= wanted()");
    chk(tree.pending() <= tree.wanted(), tag + ": pending() <= wanted()");
    chk(tree.known() <= 10u * cap + cfg.domain.rootCount() + 64u, tag + ": known() bounded");

    // 1. Ready tiles slot uniqueness, bounds, and exact slot conservation!
    const auto ready = tree.readyTiles();
    std::unordered_set<uint32_t> usedSlots;
    std::unordered_map<uint64_t, uint32_t> readyMap;
    for (const Production& p : ready) {
        chk(p.slot < cap, tag + ": ready slot in [0, capacity)");
        chk(usedSlots.insert(p.slot).second, tag + ": ready slots unique");
        chk(tree.slotOf(p.id) == static_cast<int32_t>(p.slot), tag + ": slotOf matches readyTiles");
        readyMap[p.id.key()] = p.slot;
    }
    // Count in-flight fresh tiles (not `again` re-productions of already-ready tiles).
    uint32_t freshInFlight = 0;
    for (const auto& [k, e] : inFlight) {
        if (e.wasReadyAgain) {
            // Re-produced ready tile keeps its own ready slot and must NEVER be evicted while in flight!
            auto rit = readyMap.find(k);
            chk(rit != readyMap.end() && rit->second == e.slot, tag + ": in-flight re-production never evicted");
        } else {
            // Fresh Producing tile owns a distinct slot not in readyTiles!
            chk(e.slot < cap, tag + ": in-flight slot in [0, capacity)");
            chk(usedSlots.insert(e.slot).second, tag + ": in-flight slot disjoint from ready & other in-flight");
            chk(tree.slotOf(e.id) < 0, tag + ": fresh in-flight tile not yet ready");
            ++freshInFlight;
        }
    }
    chk(ready.size() + freshInFlight == tree.resident(),
        tag + ": exact slot conservation ready(" + std::to_string(ready.size()) + ") + freshInFlight(" +
            std::to_string(freshInFlight) + ") == resident(" + std::to_string(tree.resident()) + ")");

    // 2. drawSet invariants: valid slots, parentSlot accuracy, non-overlap, [0,1] blend,
    //    front-to-back distance order, and exact root-area coverage when unculled & roots ready.
    const auto draw = tree.drawSet();
    std::unordered_set<uint64_t> drawnKeys;
    double area = 0.0;
    double prevDist = -std::numeric_limits<double>::infinity();
    for (const DrawTile& d : draw) {
        chk(drawnKeys.insert(d.id.key()).second, tag + ": drawSet has no duplicate TileIds");
        const int32_t sl = tree.slotOf(d.id);
        chk(sl >= 0 && static_cast<uint32_t>(sl) == d.slot, tag + ": drawn tile is ready with matching slot");
        const int32_t expectParent = (d.id.level > 0) ? tree.slotOf(d.id.parent()) : -1;
        chk(d.parentSlot == expectParent, tag + ": drawn tile parentSlot matches slotOf(parent)");
        chk(d.blend >= 0.0f && d.blend <= 1.0f && std::isfinite(d.blend), tag + ": blend in [0, 1]");
        for (int e = 0; e < 4; ++e) chk(d.coarser[e] <= 15u, tag + ": coarser delta <= 15");
        area += std::ldexp(1.0, -2 * static_cast<int>(d.id.level));

        const double dx = d.bounds.center.x - lastView.position.x;
        const double dy = d.bounds.center.y - lastView.position.y;
        const double dz = d.bounds.center.z - lastView.position.z;
        const double dist = std::sqrt(dx * dx + dy * dy + dz * dz) - d.bounds.radius;
        if (std::isfinite(dist)) {
            chk(dist + 1e-6 >= prevDist, tag + ": drawSet sorted front-to-back by nearest bound distance");
            prevDist = dist;
        }
    }
    for (const DrawTile& d : draw) {
        for (TileId a = d.id; a.level > 0;) {
            a = a.parent();
            chk(!drawnKeys.count(a.key()), tag + ": drawSet has no ancestor/descendant overlap");
        }
    }
    if (!viewHasFrustum) {
        uint32_t readyRoots = 0;
        for (uint32_t r = 0; r < cfg.domain.rootCount(); ++r) {
            if (tree.slotOf({r, 0, 0, 0}) >= 0) ++readyRoots;
        }
        chk(std::fabs(area - static_cast<double>(readyRoots)) < 1e-9,
            tag + ": unculled drawSet area matches ready root count");
    }
}

template <typename CheckFn>
void runScenarioFuzz(const std::string& label, const Config& cfg, uint64_t seed, int steps, CheckFn&& chk) {
    TileTree tree(cfg);
    Rng64 rng{seed};
    std::unordered_map<uint64_t, InFlightEntry> inFlight;
    std::vector<uint64_t> inFlightOrder;

    auto makeRandomView = [&]() {
        View v;
        v.projScale = rng.uniform(400.0, 1200.0);
        if (cfg.domain.kind == Domain::Kind::Plane) {
            const double spanX = cfg.domain.size * cfg.domain.rootsX;
            const double spanZ = cfg.domain.size * cfg.domain.rootsY;
            v.position = {
                cfg.domain.origin[0] + rng.uniform(-0.1 * spanX, 1.1 * spanX),
                rng.uniform(4.0, cfg.domain.size * 0.6),
                cfg.domain.origin[1] + rng.uniform(-0.1 * spanZ, 1.1 * spanZ),
            };
        } else {
            double ux = rng.uniform(-1.0, 1.0), uy = rng.uniform(-1.0, 1.0), uz = rng.uniform(-1.0, 1.0);
            double len = std::sqrt(ux * ux + uy * uy + uz * uz);
            if (len < 1e-6) { ux = 0.0; uy = 1.0; uz = 0.0; len = 1.0; }
            const double alt = rng.uniform(50.0, cfg.domain.radius * 0.5);
            v.position = {ux / len * (cfg.domain.radius + alt),
                          uy / len * (cfg.domain.radius + alt),
                          uz / len * (cfg.domain.radius + alt)};
        }
        if (rng.range(3) == 0) {
            v.frustum = true;
            const double yaw = rng.uniform(0.0, 6.2831853);
            v.forward = {std::cos(yaw), -0.35, std::sin(yaw)};
            const double fl = std::sqrt(v.forward.x * v.forward.x + v.forward.y * v.forward.y + v.forward.z * v.forward.z);
            v.forward = {v.forward.x / fl, v.forward.y / fl, v.forward.z / fl};
            v.right = {-v.forward.z, 0.0, v.forward.x};
            const double rl = std::sqrt(v.right.x * v.right.x + v.right.z * v.right.z);
            if (rl > 1e-6) v.right = {v.right.x / rl, 0.0, v.right.z / rl};
            else v.right = {1.0, 0.0, 0.0};
            v.up = {v.right.y * v.forward.z - v.right.z * v.forward.y,
                    v.right.z * v.forward.x - v.right.x * v.forward.z,
                    v.right.x * v.forward.y - v.right.y * v.forward.x};
            v.tanHalfX = v.tanHalfY = 0.7;
        }
        if (rng.range(4) == 0 && cfg.domain.kind == Domain::Kind::Plane) {
            v.focus.push_back({{cfg.domain.origin[0] + rng.uniform(0.0, cfg.domain.size), 0.0,
                                cfg.domain.origin[1] + rng.uniform(0.0, cfg.domain.size)},
                               rng.uniform(2.0, 20.0), rng.uniform(0.5, 4.0)});
        }
        return v;
    };

    // Recursively mirror TileTree::abandon() cascading on BOTH inFlight and inFlightOrder.
    auto eraseKeyFromOrder = [&](uint64_t k) {
        for (size_t i = 0; i < inFlightOrder.size(); ++i) {
            if (inFlightOrder[i] == k) {
                inFlightOrder[i] = inFlightOrder.back();
                inFlightOrder.pop_back();
                return;
            }
        }
    };
    auto eraseAbandonedRecursive = [&](const TileId& id, auto& self) -> void {
        const uint64_t k = id.key();
        if (!inFlight.erase(k)) return;
        eraseKeyFromOrder(k);
        for (uint32_t c = 0; c < 4; ++c) {
            if (id.level < cfg.maxLevel) self(id.child(c), self);
        }
    };

    View curView = makeRandomView();
    tree.select(curView);
    verifyAllInvariants(tree, inFlight, curView, curView.frustum, label + "/init", chk);

    for (int s = 0; s < steps; ++s) {
        const uint32_t op = rng.range(100);
        if (op < 28) {
            // Select a new view (moving camera / toggling frustum / focus)
            curView = makeRandomView();
            tree.select(curView);
        } else if (op < 58) {
            // Take a batch of productions (with or without cost budget)
            const uint32_t n = 1 + rng.range(12);
            std::vector<Production> batch;
            if (rng.range(3) == 0) {
                const double bgt = rng.uniform(0.5, 6.0);
                batch = tree.takeProductions(n, bgt, [](uint32_t lvl) { return 0.5 + 0.1 * lvl; });
            } else {
                batch = tree.takeProductions(n);
            }
            // Pass 1: collect all keys in this batch and verify no duplicates or double-production.
            std::unordered_set<uint64_t> batchKeys;
            for (const Production& p : batch) {
                chk(batchKeys.insert(p.id.key()).second, label + ": no duplicate tiles in single batch");
                chk(inFlight.count(p.id.key()) == 0, label + ": already in-flight tile must not be handed out twice");
            }
            // Pass 2: verify parent-child batch disjointness (catches child-before-parent too!)
            //         and exact parentSlot parity against parent's live ready/in-flight slot.
            for (const Production& p : batch) {
                const bool wasReady = (tree.slotOf(p.id) >= 0);
                if (p.id.level > 0) {
                    const TileId pid = p.id.parent();
                    chk(!batchKeys.count(pid.key()), label + ": parent and child never in same batch");
                    int32_t expectParentSlot = tree.slotOf(pid);
                    if (expectParentSlot < 0) {
                        auto pit = inFlight.find(pid.key());
                        if (pit != inFlight.end()) expectParentSlot = static_cast<int32_t>(pit->second.slot);
                    }
                    chk(expectParentSlot >= 0 && p.parentSlot == expectParentSlot,
                        label + ": non-root production parentSlot matches parent's live slot");
                }
                inFlight[p.id.key()] = {p.id, p.slot, wasReady};
                inFlightOrder.push_back(p.id.key());
            }
        } else if (op < 80) {
            // Complete (markReady) a random in-flight tile (possibly out of order!)
            if (!inFlight.empty()) {
                const size_t idx = rng.range(static_cast<uint32_t>(inFlightOrder.size()));
                const uint64_t k = inFlightOrder[idx];
                inFlightOrder[idx] = inFlightOrder.back();
                inFlightOrder.pop_back();
                auto it = inFlight.find(k);
                chk(it != inFlight.end(), label + ": inFlightOrder synced with inFlight on markReady");
                if (it != inFlight.end()) {
                    const TileId tid = it->second.id;
                    inFlight.erase(it);
                    tree.markReady(tid);
                    if (rng.range(3) == 0) tree.setRange(tid, {rng.uniform(-5.0, 2.0), rng.uniform(2.0, 20.0)});
                    if (rng.range(4) == 0) tree.setDetail(tid, rng.uniform(0.0, 4.0));
                }
            }
        } else if (op < 90) {
            // Abandon a random in-flight tile (testing parent->child cascade!)
            if (!inFlight.empty()) {
                const size_t idx = rng.range(static_cast<uint32_t>(inFlightOrder.size()));
                const uint64_t k = inFlightOrder[idx];
                auto it = inFlight.find(k);
                chk(it != inFlight.end(), label + ": inFlightOrder synced with inFlight on abandon");
                if (it != inFlight.end()) {
                    const TileId tid = it->second.id;
                    eraseAbandonedRecursive(tid, eraseAbandonedRecursive);
                    tree.abandon(tid);
                }
            }
        } else if (op < 95) {
            // Local refreshRegion
            Vec3d c = curView.position;
            c.y = (cfg.domain.kind == Domain::Kind::Plane) ? 0.0 : c.y;
            const double rad = (cfg.domain.kind == Domain::Kind::Plane) ? rng.uniform(10.0, 150.0) : rng.uniform(1000.0, 2e5);
            tree.refreshRegion(c, rad);
        } else if (op < 98) {
            // Full refresh
            tree.refresh();
        } else {
            // Full clear
            tree.clear();
            inFlight.clear();
            inFlightOrder.clear();
            tree.select(curView);
        }
        chk(inFlightOrder.size() == inFlight.size(), label + ": inFlightOrder.size() == inFlight.size()");
        verifyAllInvariants(tree, inFlight, curView, curView.frustum, label + "/s" + std::to_string(s), chk);
    }
}

template <typename CheckFn>
void runTargetedTileTreeConformance(CheckFn&& chk) {
    // 1. Multi-batch parent->child abandon cascade:
    //    Batch 1 takes root (slot s0); Batch 2 takes root's 4 children (slots s1..s4) while root is STILL Producing!
    //    Abandoning root MUST cascade to all 4 children, freeing all 5 slots (resident() == 0)!
    {
        Config c;
        c.domain.kind = Domain::Kind::Plane;
        c.domain.origin[0] = -256;
        c.domain.origin[1] = -256;
        c.domain.size = 512;
        c.tileSize = 32;
        c.capacity = 32;
        c.maxLevel = 8;
        c.pixelsPerCell = 2;
        TileTree tree(c);
        View v;
        v.position = {10, 5, 10};
        v.projScale = 800.0;
        tree.select(v);

        auto b1 = tree.takeProductions(1);
        chk(b1.size() == 1 && b1[0].id.level == 0, "cascade: batch 1 takes root");
        auto b2 = tree.takeProductions(4);
        chk(b2.size() == 4, "cascade: batch 2 takes 4 children of in-flight root from earlier batch");
        chk(tree.resident() == 5, "cascade: 5 slots held before abandon");
        tree.abandon(b1[0].id);
        chk(tree.resident() == 0, "cascade: abandoning root cascades to all 4 children and frees all 5 slots");
        chk(tree.readyTiles().empty(), "cascade: no ready tiles after cascade abandon");
        // Verify all 5 slots can be cleanly re-allocated without leaks!
        auto b3 = tree.takeProductions(1);
        chk(b3.size() == 1 && b3[0].id.level == 0, "cascade: root re-taken cleanly after abandon");
        tree.markReady(b3[0].id);
        chk(tree.resident() == 1, "cascade: root ready cleanly");
    }

    // 2. refreshRegion spatial precision:
    //    2x2 multi-root plane: refreshRegion around root 0's center must mark root 0 stale
    //    while leaving strictly disjoint root 3 fresh (gen unchanged)!
    {
        Config c;
        c.domain.kind = Domain::Kind::Plane;
        c.domain.origin[0] = 0;
        c.domain.origin[1] = 0;
        c.domain.size = 100;
        c.domain.rootsX = 2;
        c.domain.rootsY = 2;
        c.tileSize = 16;
        c.capacity = 128;
        c.maxLevel = 6;
        c.pixelsPerCell = 8;
        TileTree tree(c);
        View v;
        v.position = {100, 300, 100};
        v.projScale = 500.0;
        tree.select(v);
        for (int g = 0; g < 64; ++g) {
            auto b = tree.takeProductions(16);
            if (b.empty()) break;
            for (const auto& p : b) tree.markReady(p.id);
        }
        chk(tree.stale() == 0 && tree.pending() == 0, "refreshRegion: all 2x2 tiles initially fresh");
        // Tiny sphere at (10, 0, 10) inside root 0 ([0,100]^2), strictly disjoint from root 3 ([100,200]^2)!
        tree.refreshRegion({10.0, 0.0, 10.0}, 1.0);
        chk(tree.stale() > 0 && tree.stale() < tree.wanted(),
            "refreshRegion: marks intersecting tiles stale while preserving strictly disjoint tiles fresh");
        // Negative radius is a no-op; NaN falls back to full refresh().
        const uint32_t staleBefore = tree.stale();
        tree.refreshRegion({150.0, 0.0, 150.0}, -5.0);
        chk(tree.stale() == staleBefore, "refreshRegion: negative radius is a no-op");
        tree.refreshRegion({std::nan(""), 0.0, 0.0}, 1.0);
        chk(tree.stale() == tree.wanted(), "refreshRegion: NaN coordinate falls back to full refresh()");
    }

    // 3. Domain::locate round-trip & lookupHash determinism across Plane 2x2 and CubeSphere 6 faces.
    {
        Domain plane;
        plane.kind = Domain::Kind::Plane;
        plane.origin[0] = -100;
        plane.origin[1] = -100;
        plane.size = 100;
        plane.rootsX = 2;
        plane.rootsY = 2;
        bool planeRoundTrip = true;
        for (uint32_t r = 0; r < 4; ++r) {
            for (uint32_t lvl = 0; lvl <= 4; ++lvl) {
                const uint32_t n = 1u << lvl;
                for (uint32_t x : {0u, n / 2, n - 1}) {
                    for (uint32_t y : {0u, n / 2, n - 1}) {
                        const TileId id{r, lvl, x, y};
                        const Vec3d mid = plane.point(id, 0.5, 0.5);
                        TileId found;
                        if (!plane.locate(mid, lvl, found) || !(found == id)) planeRoundTrip = false;
                        chk(lookupHash(id) == lookupHash(found), "lookupHash deterministic for equal TileId");
                    }
                }
            }
        }
        chk(planeRoundTrip, "Plane 2x2 Domain::locate round-trips tile centers");
        TileId off;
        chk(!plane.locate({-150.0, 0.0, 0.0}, 2, off), "Plane Domain::locate rejects out-of-domain point");

        Domain sphere;
        sphere.kind = Domain::Kind::CubeSphere;
        sphere.radius = 1000.0;
        bool sphereRoundTrip = true;
        for (uint32_t r = 0; r < 6; ++r) {
            for (uint32_t lvl = 0; lvl <= 4; ++lvl) {
                const uint32_t n = 1u << lvl;
                for (uint32_t x : {0u, n / 2, n - 1}) {
                    for (uint32_t y : {0u, n / 2, n - 1}) {
                        const TileId id{r, lvl, x, y};
                        const Vec3d mid = sphere.point(id, 0.5, 0.5);
                        TileId found;
                        if (!sphere.locate(mid, lvl, found) || !(found == id)) sphereRoundTrip = false;
                    }
                }
            }
        }
        chk(sphereRoundTrip, "CubeSphere 6-face Domain::locate round-trips tile centers");
    }

    // 4. Seeded stateful randomized property fuzzing across 4 diverse configurations!
    {
        Config pSmall;
        pSmall.domain.kind = Domain::Kind::Plane;
        pSmall.domain.origin[0] = -256;
        pSmall.domain.origin[1] = -256;
        pSmall.domain.size = 512;
        pSmall.tileSize = 32;
        pSmall.capacity = 24;
        pSmall.maxLevel = 8;
        pSmall.pixelsPerCell = 4;
        runScenarioFuzz("plane_cap24", pSmall, 0xC0FFEE123456789ULL, 250, chk);

        Config pTiny = pSmall;
        pTiny.capacity = 16;
        runScenarioFuzz("plane_tiny_cap16", pTiny, 0xFACEFEED99887766ULL, 250, chk);

        Config pMulti = pSmall;
        pMulti.domain.rootsX = 2;
        pMulti.domain.rootsY = 2;
        pMulti.capacity = 64;
        pMulti.pixelsPerDetail = 2;
        runScenarioFuzz("plane2x2_detail_cap64", pMulti, 0xBEEF0000CAFEBABEULL, 250, chk);

        Config cs;
        cs.domain.kind = Domain::Kind::CubeSphere;
        cs.domain.radius = 6.371e6;
        cs.tileSize = 32;
        cs.capacity = 64;
        cs.maxLevel = 14;
        cs.maxHeight = 8000;
        cs.pixelsPerCell = 8;
        runScenarioFuzz("cubesphere_cap64", cs, 0x1337DEADBEEF42ULL, 250, chk);
    }
}

}  // namespace bro::tilecache::fuzz_oracle
