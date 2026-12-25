#pragma once

// The state of one search: a small hash table, since a search touches some
// hundred nodes of millions.

#include "geo/roads.h"

namespace bro::geo {

struct Network::Reach {
    static constexpr uint32_t kNone = ~0u;
    struct Entry {
        uint32_t node, cost, dm;
        uint32_t parent;  // the entry before, or kNone at a start
        uint32_t start;   // which start, where there is no parent
        const Arc* arc;   // from the parent
        bool done;
    };
    std::vector<Entry> e;

    Reach() : table_(1024, 0) {}

    void clear() {
        // A table that one long search has made large is not kept for short ones.
        if (table_.size() > 65536 && e.size() < 4096) table_.assign(1024, 0);
        else if (!e.empty()) std::fill(table_.begin(), table_.end(), 0u);
        e.clear();
        heap_ = {};
    }
    uint32_t find(uint32_t node) const {
        const uint32_t v = table_[slotOf(node)];
        return v ? v - 1 : kNone;
    }
    void offer(uint32_t node, uint32_t cost, uint32_t dm, uint32_t parent, uint32_t start, const Arc* arc) {
        uint32_t s = slotOf(node);
        if (table_[s]) {
            Entry& x = e[table_[s] - 1];
            if (x.cost <= cost) return;
            x = {node, cost, dm, parent, start, arc, false};
            heap_.push({cost, table_[s] - 1});
            return;
        }
        if ((e.size() + 1) * 2 > table_.size()) {
            table_.assign(table_.size() * 4, 0);
            for (uint32_t i = 0; i < e.size(); ++i) table_[slotOf(e[i].node)] = i + 1;
            s = slotOf(node);
        }
        e.push_back({node, cost, dm, parent, start, arc, false});
        table_[s] = static_cast<uint32_t>(e.size());
        heap_.push({cost, static_cast<uint32_t>(e.size() - 1)});
    }
    /// The nearest entry not yet done, which then is; kNone at the end.
    uint32_t take() {
        while (!heap_.empty()) {
            const auto [cost, i] = heap_.top();
            heap_.pop();
            if (e[i].done || e[i].cost != cost) continue;
            e[i].done = true;
            return i;
        }
        return kNone;
    }

private:
    uint32_t slotOf(uint32_t node) const {
        const auto mask = static_cast<uint32_t>(table_.size() - 1);
        uint32_t s = static_cast<uint32_t>((node * 0x9E3779B97F4A7C15ull) >> 32) & mask;
        while (table_[s] && e[table_[s] - 1].node != node) s = (s + 1) & mask;
        return s;
    }

    std::vector<uint32_t> table_;  // one more than the entry's number
    std::priority_queue<std::pair<uint32_t, uint32_t>, std::vector<std::pair<uint32_t, uint32_t>>, std::greater<>> heap_;
};

}  // namespace bro::geo
