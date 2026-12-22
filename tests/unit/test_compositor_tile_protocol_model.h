#pragma once

// Exhaustive deterministic state-space model checkers for:
//   1. ScrollLayerSet paint / scroll / resize / DPR-scale / DOM-mutation
//      invalidation protocol (src/engine/scroll_layers.cpp)
//   2. TileTree quadtree tile-cache selection / production / eviction /
//      refresh / abandon / draw-cover protocol (src/tilecache/tile_tree.cpp)

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::compositor_tile_model {

// ============================================================================
// 1. ScrollLayerSet Invalidation Protocol Model
// ============================================================================

struct ScrollLayerFaults {
    // Reproduces real bug in ScrollLayerSet::scrollTo: ignores display DPR scale change!
    bool ignore_scale_change_in_scroll_to = false;
    // Ignores DOM paintStamp >= layer epoch when reusing in scrollTo!
    bool ignore_dom_paint_stamp = false;
    // Ignores scroll window bounds in scrollTo (presents blank/clipped margin)!
    bool ignore_window_bounds = false;
    // Allows scrollTo fast-path even when layer has 0 recorded/reusable parts!
    bool skip_empty_parts_check = false;
};

struct ScrollState {
    uint8_t domStamp = 1;       // DOM paintStamp (1..3)
    uint8_t layerEpoch = 0;     // Layer recorded epoch (0 = never recorded, 1..3)
    uint8_t domScale = 1;       // Current display scale (1 or 2)
    uint8_t layerScale = 0;     // Scale at which layer was recorded/rastered
    uint8_t scrollPos = 0;      // Current scroll offset (0..2); recorded window covers [winLo, winLo+1]
    uint8_t winLo = 0;          // Window lower bound (0..1)
    bool hasReusablePart = false;
    bool presentedStale = false;

    bool operator==(const ScrollState& o) const noexcept = default;
};

struct ScrollStateHash {
    size_t operator()(const ScrollState& s) const noexcept {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t x) { h ^= x; h *= 1099511628211ULL; };
        mix(s.domStamp);
        mix(s.layerEpoch);
        mix(s.domScale);
        mix(s.layerScale);
        mix(s.scrollPos);
        mix(s.winLo);
        mix(s.hasReusablePart ? 1u : 0u);
        mix(s.presentedStale ? 1u : 0u);
        return static_cast<size_t>(h);
    }
};

struct ProtocolResult {
    bool safe = true;
    size_t statesVisited = 0;
    size_t transitionsVisited = 0;
    std::string violation;
    std::vector<std::string> trace;
};

inline ProtocolResult exploreScrollLayerProtocolModel(const ScrollLayerFaults& f) {
    ProtocolResult res;
    std::unordered_map<ScrollState, size_t, ScrollStateHash> visited;
    struct Node {
        ScrollState st;
        int parent = -1;
        std::string action;
    };
    std::vector<Node> nodes;
    std::deque<size_t> q;

    auto enqueue = [&](const ScrollState& next, int parent, std::string action) -> bool {
        ++res.transitionsVisited;
        if (next.presentedStale) {
            res.safe = false;
            res.violation = "scrollTo fast-path presented stale/invalid cached scroll layer (" + action + ")";
            std::vector<std::string> rev;
            rev.push_back(std::move(action));
            for (int p = parent; p >= 0; p = nodes[static_cast<size_t>(p)].parent) {
                if (!nodes[static_cast<size_t>(p)].action.empty()) {
                    rev.push_back(nodes[static_cast<size_t>(p)].action);
                }
            }
            std::reverse(rev.begin(), rev.end());
            res.trace = std::move(rev);
            return false;
        }
        if (visited.find(next) == visited.end()) {
            const size_t id = nodes.size();
            visited.emplace(next, id);
            nodes.push_back(Node{next, parent, std::move(action)});
            q.push_back(id);
            ++res.statesVisited;
        }
        return true;
    };

    ScrollState init;
    visited.emplace(init, 0);
    nodes.push_back(Node{init, -1, "init"});
    q.push_back(0);
    res.statesVisited = 1;

    while (!q.empty()) {
        const size_t cid = q.front();
        q.pop_front();
        const ScrollState s = nodes[cid].st;

        // 1) Full paint pass (beginScrollLayer + replay) -> updates layer to current DOM/scale/scroll
        {
            ScrollState n = s;
            n.layerEpoch = static_cast<uint8_t>(s.domStamp + 1);
            n.layerScale = s.domScale;
            n.winLo = (s.scrollPos >= 2) ? 1 : 0;  // window [winLo, winLo + 1] holds scrollPos
            n.hasReusablePart = true;
            if (!enqueue(n, static_cast<int>(cid), "full_paint_pass")) return res;
        }

        // 2) Non-reusable paint pass (e.g. beginScrollLayer without endScrollLayer(true))
        if (s.hasReusablePart) {
            ScrollState n = s;
            n.hasReusablePart = false;
            if (!enqueue(n, static_cast<int>(cid), "mark_part_non_reusable")) return res;
        }

        // 3) DOM mutation under scroller (`markPaintDirty` bumps domStamp up to 3)
        if (s.domStamp < 3) {
            ScrollState n = s;
            ++n.domStamp;
            if (!enqueue(n, static_cast<int>(cid), "dom_mutate_paint_dirty")) return res;
        }

        // 4) Display DPR scale change (1x <-> 2x)
        {
            ScrollState n = s;
            n.domScale = (s.domScale == 1) ? 2 : 1;
            if (!enqueue(n, static_cast<int>(cid),
                         n.domScale == 2 ? "dpr_scale_1x_to_2x" : "dpr_scale_2x_to_1x")) {
                return res;
            }
        }

        // 5) Fast-path scrollTo(targetPos, domScale)
        for (uint8_t targetPos = 0; targetPos <= 2; ++targetPos) {
            const bool stampOk = (s.layerEpoch > 0 && s.domStamp < s.layerEpoch);
            const bool partsOk = s.hasReusablePart;
            const bool scaleOk = (s.layerScale == s.domScale);
            const bool winOk = (targetPos >= s.winLo && targetPos <= s.winLo + 1);

            const bool accepted =
                (f.ignore_dom_paint_stamp ? (s.layerEpoch > 0) : stampOk) &&
                (f.skip_empty_parts_check ? true : partsOk) &&
                (f.ignore_scale_change_in_scroll_to ? true : scaleOk) &&
                (f.ignore_window_bounds ? true : winOk);

            if (accepted) {
                ScrollState n = s;
                n.scrollPos = targetPos;
                // Ground truth: fast-path is ONLY valid when ALL four invariants hold!
                if (!(stampOk && partsOk && scaleOk && winOk)) {
                    n.presentedStale = true;
                }
                if (!enqueue(n, static_cast<int>(cid),
                             "scrollTo(pos=" + std::to_string(targetPos) + ")")) {
                    return res;
                }
            }
        }
    }
    return res;
}

// ============================================================================
// 2. TileTree Quadtree Cache Protocol Model
// ============================================================================
//
// Models a 2-level quadtree (Root 0 + Children 1..2; simplified binary refinement
// capturing exact parent-child slot/generation/eviction/draw-cover semantics)
// with bounded capacity = 3 slots + 1 sibling tile (Node 3: alternate root)
// forcing real slot contention and eviction while allowing all of Root A + {A0, A1}
// to become Ready together!

struct TileTreeFaults {
    // Reproduces real bug in TileTree: evicting an unwanted Ready parent while
    // its child is still in-flight (Producing / again) reading parentSlot!
    bool evict_parent_with_inflight_child = false;
    // Allows taking a child production before parent is Ready or earlier batch!
    bool allow_child_before_parent_ready = false;
    // Abandoning a parent fails to cascade abandon to its in-flight children!
    bool abandon_without_child_cascade = false;
    // drawSet draws BOTH parent and children simultaneously (overlapping cover)!
    bool draw_overlap_parent_and_children = false;
};

// Nodes:
//   0: Root A (parent = -1, children = {1, 2})
//   1: Child A0 (parent = 0)
//   2: Child A1 (parent = 0)
//   3: Root B (parent = -1, competes for slots when capacity = 2!)
enum class TileState : uint8_t { Missing = 0, Producing = 1, Ready = 2 };

struct TileNodeModel {
    TileState state = TileState::Missing;
    int8_t slot = -1;       // -1 or 0..2 (capacity = 3)
    uint8_t gen = 0;        // 0..1
    uint8_t takenGen = 0;   // 0..1
    bool again = false;     // re-producing in place after refresh
    bool operator==(const TileNodeModel& o) const noexcept = default;
};

struct TileCacheState {
    uint8_t view = 0;       // 0 = wants {0,1,2} (Root A refined), 1 = wants {3} (Root B only)
    uint8_t generation = 0; // 0..1
    std::array<TileNodeModel, 4> nodes{};

    bool operator==(const TileCacheState& o) const noexcept = default;
};

struct TileCacheStateHash {
    size_t operator()(const TileCacheState& s) const noexcept {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t x) { h ^= x; h *= 1099511628211ULL; };
        mix(s.view);
        mix(s.generation);
        for (const auto& n : s.nodes) {
            mix(static_cast<uint8_t>(n.state));
            mix(static_cast<uint8_t>(n.slot + 2));
            mix(n.gen);
            mix(n.takenGen);
            mix(n.again ? 1u : 0u);
        }
        return static_cast<size_t>(h);
    }
};

inline bool tileWanted(const TileCacheState& s, uint8_t idx) noexcept {
    if (s.view == 0) return idx <= 2;
    return idx == 3;
}

// Computes the actual drawSet cover of Root A (domain [0, 1]) and Root B (domain [1, 2])
// following TileTree::coverInto semantics (with optional overlap fault injected).
inline std::vector<uint8_t> computeTileDrawCover(const TileCacheState& s, const TileTreeFaults& f) {
    std::vector<uint8_t> out;
    if (s.view == 0) {
        const bool c1 = s.nodes[1].state == TileState::Ready;
        const bool c2 = s.nodes[2].state == TileState::Ready;
        const bool r0 = s.nodes[0].state == TileState::Ready;
        if (c1 && c2) {
            if (f.draw_overlap_parent_and_children && r0) out.push_back(0);
            out.push_back(1);
            out.push_back(2);
        } else if (r0) {
            out.push_back(0);
        }
    } else if (s.nodes[3].state == TileState::Ready) {
        out.push_back(3);
    }
    return out;
}

inline bool checkTileCacheInvariants(const TileCacheState& s, const TileTreeFaults& f, std::string& err) {
    // Inv 1: No two live tiles share the same GPU slot!
    std::array<int8_t, 3> slotOwner = {-1, -1, -1};
    for (uint8_t i = 0; i < 4; ++i) {
        const auto& n = s.nodes[i];
        if (n.state == TileState::Missing) {
            if (n.slot != -1 || n.again) {
                err = "Missing tile still holds slot or again flag";
                return false;
            }
        } else {
            if (n.slot < 0 || n.slot >= 3) {
                err = "Producing/Ready tile has invalid slot";
                return false;
            }
            if (slotOwner[static_cast<size_t>(n.slot)] != -1) {
                err = "two tiles alias the exact same GPU slot";
                return false;
            }
            slotOwner[static_cast<size_t>(n.slot)] = static_cast<int8_t>(i);
        }
    }

    // Inv 2: Any in-flight child (1 or 2) MUST have its parent (0) resident AND either
    // producing/refreshing for >= child's takenGen or already Ready at >= child's takenGen!
    // Naturally catches ALL THREE parent-child faults without any synthetic violation flags:
    //   - evict_parent_with_inflight_child (parent slot becomes -1)
    //   - allow_child_before_parent_ready  (parent missing or stale < child.takenGen)
    //   - abandon_without_child_cascade    (parent becomes missing or stale after abandon!)
    for (uint8_t c : {uint8_t(1), uint8_t(2)}) {
        const auto& cn = s.nodes[c];
        if (cn.state == TileState::Producing || cn.again) {
            const auto& pn = s.nodes[0];
            const bool parentValid =
                pn.slot >= 0 &&
                (((pn.state == TileState::Producing || pn.again) && pn.takenGen >= cn.takenGen) ||
                 (pn.state == TileState::Ready && pn.gen >= cn.takenGen));
            if (!parentValid) {
                err = "in-flight child has missing, evicted, or stale parent (parentSlot UAF / dependency violation)";
                return false;
            }
        }
    }

    // Inv 3: Actual geometric draw-cover check on computeTileDrawCover(s, f):
    // Root A covers halves {0, 1}; Child A0 covers {0}; Child A1 covers {1}.
    // No half may be covered more than once (overlap), and whenever Root A is Ready
    // in view 0, both halves must be covered cleanly!
    const std::vector<uint8_t> drawn = computeTileDrawCover(s, f);
    std::array<uint8_t, 2> rootACoverCount = {0, 0};
    for (uint8_t id : drawn) {
        if (id == 0) { ++rootACoverCount[0]; ++rootACoverCount[1]; }
        else if (id == 1) { ++rootACoverCount[0]; }
        else if (id == 2) { ++rootACoverCount[1]; }
    }
    if (rootACoverCount[0] > 1 || rootACoverCount[1] > 1) {
        err = "drawSet emitted overlapping parent and child tiles simultaneously";
        return false;
    }
    if (s.view == 0 && s.nodes[0].state == TileState::Ready &&
        (rootACoverCount[0] != 1 || rootACoverCount[1] != 1)) {
        err = "drawSet failed to cover ready Root A exactly once";
        return false;
    }
    return true;
}

inline ProtocolResult exploreTileTreeProtocolModel(const TileTreeFaults& f) {
    ProtocolResult res;
    std::unordered_map<TileCacheState, size_t, TileCacheStateHash> visited;
    struct Node {
        TileCacheState st;
        int parent = -1;
        std::string action;
    };
    std::vector<Node> nodes;
    std::deque<size_t> q;

    auto enqueue = [&](const TileCacheState& next, int parent, std::string action) -> bool {
        ++res.transitionsVisited;
        std::string err;
        if (!checkTileCacheInvariants(next, f, err)) {
            res.safe = false;
            res.violation = std::move(err);
            std::vector<std::string> rev;
            rev.push_back(std::move(action));
            for (int p = parent; p >= 0; p = nodes[static_cast<size_t>(p)].parent) {
                if (!nodes[static_cast<size_t>(p)].action.empty()) {
                    rev.push_back(nodes[static_cast<size_t>(p)].action);
                }
            }
            std::reverse(rev.begin(), rev.end());
            res.trace = std::move(rev);
            return false;
        }
        if (visited.find(next) == visited.end()) {
            const size_t id = nodes.size();
            visited.emplace(next, id);
            nodes.push_back(Node{next, parent, std::move(action)});
            q.push_back(id);
            ++res.statesVisited;
        }
        return true;
    };

    TileCacheState init;
    visited.emplace(init, 0);
    nodes.push_back(Node{init, -1, "init"});
    q.push_back(0);
    res.statesVisited = 1;

    auto hasInFlightChild = [](const TileCacheState& st, uint8_t idx) noexcept -> bool {
        if (idx != 0) return false;
        return (st.nodes[1].state == TileState::Producing || st.nodes[1].again ||
                st.nodes[2].state == TileState::Producing || st.nodes[2].again);
    };

    auto findFreeSlot = [](const TileCacheState& st) noexcept -> int8_t {
        std::array<bool, 3> used = {false, false, false};
        for (const auto& n : st.nodes) {
            if (n.slot >= 0 && n.slot < 3) used[static_cast<size_t>(n.slot)] = true;
        }
        for (int8_t s = 0; s < 3; ++s) if (!used[static_cast<size_t>(s)]) return s;
        return -1;
    };

    while (!q.empty()) {
        const size_t cid = q.front();
        q.pop_front();
        const TileCacheState s = nodes[cid].st;

        // 1) Switch view (select): flips between Root A refined {0,1,2} and Root B {3}
        //    and evicts stale unwanted Ready tiles (respecting !hasInFlightChild unless fault).
        {
            TileCacheState n = s;
            n.view = s.view == 0 ? 1 : 0;
            if (n.generation > 0) {
                for (uint8_t i = 0; i < 4; ++i) {
                    auto& nd = n.nodes[i];
                    if (nd.state == TileState::Ready && nd.gen < n.generation && !nd.again &&
                        !tileWanted(n, i)) {
                        if (!hasInFlightChild(n, i) || f.evict_parent_with_inflight_child) {
                            nd.state = TileState::Missing;
                            nd.slot = -1;
                        }
                    }
                }
            }
            if (!enqueue(n, static_cast<int>(cid), n.view == 1 ? "select(RootB)" : "select(RootA)")) {
                return res;
            }
        }

        // 2) Refresh (bump generation 0 -> 1)
        if (s.generation < 1) {
            TileCacheState n = s;
            ++n.generation;
            if (!enqueue(n, static_cast<int>(cid), "refresh()")) return res;
        }

        // 3) takeProduction for any wanted Missing tile (or stale Ready tile)
        for (uint8_t i = 0; i < 4; ++i) {
            if (!tileWanted(s, i)) continue;
            const auto& curN = s.nodes[i];
            const bool isChild = (i == 1 || i == 2);
            const bool parentReady = !isChild ||
                (s.nodes[0].slot >= 0 &&
                 (((s.nodes[0].state == TileState::Producing || s.nodes[0].again) &&
                   s.nodes[0].takenGen == s.generation) ||
                  (s.nodes[0].state == TileState::Ready && s.nodes[0].gen == s.generation)));

            if (curN.state == TileState::Missing) {
                if (!parentReady && !f.allow_child_before_parent_ready) continue;
                TileCacheState n = s;
                int8_t slot = findFreeSlot(n);
                if (slot < 0) {
                    // Evict an unwanted Ready victim (finest first: 2, 1, 3, 0)
                    for (uint8_t v : {uint8_t(2), uint8_t(1), uint8_t(3), uint8_t(0)}) {
                        auto& vn = n.nodes[v];
                        if (vn.state == TileState::Ready && !vn.again && !tileWanted(n, v)) {
                            if (!hasInFlightChild(n, v) || f.evict_parent_with_inflight_child) {
                                slot = vn.slot;
                                vn.slot = -1;
                                vn.state = TileState::Missing;
                                break;
                            }
                        }
                    }
                }
                if (slot >= 0) {
                    n.nodes[i].slot = slot;
                    n.nodes[i].state = TileState::Producing;
                    n.nodes[i].takenGen = n.generation;
                    if (!enqueue(n, static_cast<int>(cid), "take(tile=" + std::to_string(i) + ")")) {
                        return res;
                    }
                }
            } else if (curN.state == TileState::Ready && curN.gen < s.generation && !curN.again) {
                if (!parentReady) continue;
                TileCacheState n = s;
                n.nodes[i].again = true;
                n.nodes[i].takenGen = n.generation;
                if (!enqueue(n, static_cast<int>(cid), "retake_stale(tile=" + std::to_string(i) + ")")) {
                    return res;
                }
            }
        }

        // 4) markReady for any Producing or `again` tile
        for (uint8_t i = 0; i < 4; ++i) {
            if (s.nodes[i].state == TileState::Producing || s.nodes[i].again) {
                TileCacheState n = s;
                n.nodes[i].state = TileState::Ready;
                n.nodes[i].again = false;
                n.nodes[i].gen = n.nodes[i].takenGen;
                if (!enqueue(n, static_cast<int>(cid), "markReady(tile=" + std::to_string(i) + ")")) {
                    return res;
                }
            }
        }

        // 5) abandon for any Producing or `again` tile (cascading to in-flight children)
        for (uint8_t i = 0; i < 4; ++i) {
            if (s.nodes[i].state == TileState::Producing || s.nodes[i].again) {
                TileCacheState n = s;
                if (n.nodes[i].again) {
                    n.nodes[i].again = false;
                } else {
                    n.nodes[i].state = TileState::Missing;
                    n.nodes[i].slot = -1;
                }
                if (i == 0 && !f.abandon_without_child_cascade) {
                    for (uint8_t c : {uint8_t(1), uint8_t(2)}) {
                        if (n.nodes[c].again) {
                            n.nodes[c].again = false;
                        } else if (n.nodes[c].state == TileState::Producing) {
                            n.nodes[c].state = TileState::Missing;
                            n.nodes[c].slot = -1;
                        }
                    }
                }
                if (!enqueue(n, static_cast<int>(cid), "abandon(tile=" + std::to_string(i) + ")")) {
                    return res;
                }
            }
        }
    }
    return res;
}

}  // namespace bro::compositor_tile_model
