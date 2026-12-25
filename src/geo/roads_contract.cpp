// The contraction hierarchy: junctions taken out one after another, the least
// important first, with an arc put in wherever the way through one was the
// shortest. Junctions that are not beside each other go at once, on all cores.

#include "geo/roads_reach.h"
#include "util/parallel.h"

#include <algorithm>
#include <mutex>

namespace bro::geo {

void Network::contract(std::vector<std::pair<uint32_t, Arc>> arcs, const std::function<void(double)>& told) {
    const auto n = static_cast<uint32_t>(rank_.size());
    std::vector<std::vector<Arc>> out(n), in(n);
    // The cheaper of two arcs between the same nodes stays.
    const auto put = [](std::vector<Arc>& list, const Arc& a) {
        for (Arc& have : list)
            if (have.to == a.to) {
                if (a.cost < have.cost) have = a;
                return;
            }
        list.push_back(a);
    };
    for (const auto& [from, a] : arcs) {
        if (from == a.to) continue;
        put(out[from], a);
        put(in[a.to], {from, a.cost, a.dm, a.via});
    }
    arcs = {};

    std::vector<uint8_t> going(n);  // in the batch that is being taken out
    struct Shortcut {
        uint32_t from;
        Arc arc;
    };
    // The arcs that taking `v` out needs. A search for a way around that gives up
    // early only adds an arc that was not needed.
    const auto needed = [&](uint32_t v, size_t effort, std::vector<Shortcut>& need) {
        thread_local Reach r;
        need.clear();
        for (const Arc& a : in[v]) {
            uint64_t far = 0;
            for (const Arc& b : out[v])
                if (b.to != a.to) far = std::max<uint64_t>(far, uint64_t{a.cost} + b.cost);
            if (!far) continue;
            r.clear();
            r.offer(a.to, 0, 0, Reach::kNone, 0, nullptr);
            for (size_t k = 0; k < effort; ++k) {
                const uint32_t i = r.take();
                if (i == Reach::kNone || r.e[i].cost > far) break;
                const uint32_t at = r.e[i].node, cost = r.e[i].cost;
                for (const Arc& c : out[at])
                    if (c.to != v && !going[c.to] && uint64_t{cost} + c.cost <= far) r.offer(c.to, cost + c.cost, 0, i, 0, nullptr);
            }
            for (const Arc& b : out[v]) {
                if (b.to == a.to) continue;
                const uint64_t cost = uint64_t{a.cost} + b.cost;
                const uint32_t i = r.find(b.to);
                if (i != Reach::kNone && r.e[i].cost <= cost) continue;
                if (cost >= kNever) continue;
                need.push_back({a.to, {b.to, static_cast<uint32_t>(cost), a.dm + b.dm, v}});
            }
        }
    };

    std::vector<float> priority(n);
    std::vector<uint16_t> depth(n);
    std::vector<uint8_t> stale(n, 1);
    std::vector<uint32_t> live(n), batch;
    std::iota(live.begin(), live.end(), 0u);
    std::vector<uint8_t> chosen(n);
    const auto scatter = [](uint32_t v) { return v * 0x9E3779B1u; };  // ties not in the order of numbers
    uint32_t next = 0;
    while (!live.empty()) {
        util::parallelFor(live.size(), 64, [&](size_t k) {
            const uint32_t v = live[k];
            if (!stale[v]) return;
            stale[v] = 0;
            thread_local std::vector<Shortcut> need;
            needed(v, 40, need);
            const double gone = std::max<double>(1, static_cast<double>(in[v].size() + out[v].size()));
            priority[v] = static_cast<float>(2 * static_cast<double>(need.size()) / gone + 0.02 * static_cast<double>(need.size()) + depth[v]);
        });
        const auto before = [&](uint32_t a, uint32_t b) { return priority[a] != priority[b] ? priority[a] < priority[b] : scatter(a) < scatter(b); };
        util::parallelFor(live.size(), 256, [&](size_t k) {
            const uint32_t v = live[k];
            for (const auto* list : {&out[v], &in[v]})
                for (const Arc& a : *list)
                    if (!before(v, a.to)) return;
            chosen[v] = 1;
        });
        batch.clear();
        for (const uint32_t v : live)
            if (chosen[v]) batch.push_back(v), going[v] = 1;
        std::vector<std::vector<Shortcut>> found(batch.size());
        util::parallelFor(batch.size(), 16, [&](size_t k) {
            thread_local std::vector<Shortcut> need;
            needed(batch[k], 400, need);
            found[k] = need;
        });
        for (size_t k = 0; k < batch.size(); ++k) {
            const uint32_t v = batch[k];
            rank_[v] = next++;
            const auto forget = [&](std::vector<Arc>& list) {
                const auto it = std::find_if(list.begin(), list.end(), [&](const Arc& a) { return a.to == v; });
                if (it != list.end()) *it = list.back(), list.pop_back();
            };
            for (const Arc& a : out[v]) forget(in[a.to]);
            for (const Arc& a : in[v]) forget(out[a.to]);
            for (const Shortcut& s : found[k]) {
                put(out[s.from], s.arc);
                put(in[s.arc.to], {s.from, s.arc.cost, s.arc.dm, s.arc.via});
            }
            for (const auto* list : {&out[v], &in[v]})
                for (const Arc& a : *list) {
                    stale[a.to] = 1;
                    depth[a.to] = std::max<uint16_t>(depth[a.to], static_cast<uint16_t>(depth[v] + 1));
                }
            out[v].shrink_to_fit();
            in[v].shrink_to_fit();
        }
        std::erase_if(live, [&](uint32_t v) { return going[v] != 0; });
        for (const uint32_t v : batch) going[v] = chosen[v] = 0;
        if (told) told(static_cast<double>(next) / n);
    }

    // Numbered by rank, so that what a search touches at the top lies together.
    std::vector<uint32_t> order(n);
    for (uint32_t v = 0; v < n; ++v) order[rank_[v]] = v;
    const auto flat = [&](std::vector<std::vector<Arc>>& lists, std::vector<uint32_t>& at, std::vector<Arc>& to) {
        at.assign(1, 0);
        for (uint32_t r = 0; r < n; ++r) {
            for (Arc a : lists[order[r]]) {
                a.to = rank_[a.to];
                if (!(a.via >> 31)) a.via = rank_[a.via], ++shortcuts_;
                to.push_back(a);
            }
            lists[order[r]] = {};
            at.push_back(static_cast<uint32_t>(to.size()));
        }
    };
    flat(out, upAt_, up_);
    flat(in, downAt_, down_);
    std::vector<uint32_t> outAt{0};
    std::vector<Arc> outArcs;
    outArcs.reserve(out_.size());
    for (uint32_t r = 0; r < n; ++r) {
        const uint32_t v = order[r];
        for (uint32_t k = outAt_[v]; k < outAt_[v + 1]; ++k) {
            outArcs.push_back(out_[k]);
            outArcs.back().to = rank_[out_[k].to];
        }
        outAt.push_back(static_cast<uint32_t>(outArcs.size()));
    }
    outAt_ = std::move(outAt);
    out_ = std::move(outArcs);
    for (uint32_t& h : head_)
        if (h != kNever) h = rank_[h];
    for (uint32_t& t : tails_) t = rank_[t];
}

}  // namespace bro::geo
