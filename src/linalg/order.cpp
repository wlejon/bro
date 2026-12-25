// The order of elimination: approximate minimum degree on a quotient graph
// (Amestoy, Davis and Duff). An eliminated variable becomes an element, which
// stands for the clique of all it touched; variables that have come to touch the
// same are joined into one, and elements inside a newer one go into it.

#include "linalg/sparse.h"

#include <algorithm>
#include <cmath>

namespace bro::linalg {

namespace {

class Degree {
public:
    Degree(Index n, const int32_t* p, const int32_t* i) : n_(static_cast<int32_t>(n)) {
        const auto N = static_cast<size_t>(n);
        at_.resize(N), elems_.assign(N, 0), vars_.resize(N), degree_.resize(N), size_.assign(N, 0), weight_.assign(N, 1);
        head_.assign(N + 1, -1), next_.assign(N, -1), prev_.assign(N, -1), parent_.assign(N, -1), mark_.assign(N, -1), outside_.assign(N, 0), seen_.assign(N, -1);
        element_.assign(N, 0), dead_.assign(N, 0);
        pool_.reserve(static_cast<size_t>(p[n]) * 2);
        // One that touches nearly all goes last and is not reckoned with.
        const double full = std::max(16.0, 10 * std::sqrt(static_cast<double>(n)));
        for (int32_t j = 0; j < n_; ++j)
            if (p[j + 1] - p[j] > full) dead_[u(j)] = 1, last_.push_back(j);
        left_ = n_ - static_cast<int32_t>(last_.size());
        for (int32_t j = 0; j < n_; ++j) {
            at_[u(j)] = pool_.size();
            if (!dead_[u(j)])
                for (int32_t q = p[j]; q < p[j + 1]; ++q)
                    if (i[q] != j && !dead_[u(i[q])]) pool_.push_back(i[q]);
            vars_[u(j)] = static_cast<int32_t>(pool_.size() - at_[u(j)]);
            pool_.push_back(-1);  // room for the first element
        }
        for (int32_t j = n_ - 1; j >= 0; --j)
            if (!dead_[u(j)]) link(j, vars_[u(j)]);
        run();
    }

    std::vector<int32_t> order() const {
        // What was joined to an element goes right before it, after the elements in it.
        const auto N = static_cast<size_t>(n_);
        std::vector<int32_t> child(N, -1), beside(N, -1), out, stack;
        for (const bool elements : {false, true})  // put in front: elements are met first
            for (int32_t j = n_ - 1; j >= 0; --j)
                if (parent_[u(j)] >= 0 && (element_[u(j)] != 0) == elements) beside[u(j)] = child[u(parent_[u(j)])], child[u(parent_[u(j)])] = j;
        out.reserve(N);
        for (int32_t r = 0; r < n_; ++r) {
            if (parent_[u(r)] >= 0 || (dead_[u(r)] && !element_[u(r)])) continue;
            stack.push_back(r);
            while (!stack.empty()) {
                const int32_t v = stack.back(), c = child[u(v)];
                if (c < 0) {
                    out.push_back(v);
                    stack.pop_back();
                } else {
                    child[u(v)] = beside[u(c)];
                    stack.push_back(c);
                }
            }
        }
        out.insert(out.end(), last_.begin(), last_.end());
        return out;
    }

private:
    static size_t u(int32_t v) { return static_cast<size_t>(v); }

    void link(int32_t i, int32_t d) {
        degree_[u(i)] = d;
        prev_[u(i)] = -1, next_[u(i)] = head_[u(d)];
        if (head_[u(d)] >= 0) prev_[u(head_[u(d)])] = i;
        head_[u(d)] = i;
        least_ = std::min(least_, d);
    }
    void unlink(int32_t i) {
        if (prev_[u(i)] >= 0) next_[u(prev_[u(i)])] = next_[u(i)];
        else head_[u(degree_[u(i)])] = next_[u(i)];
        if (next_[u(i)] >= 0) prev_[u(next_[u(i)])] = prev_[u(i)];
    }

    // A variable's list is its elements, then its variables, at at_. It never grows:
    // each step takes from it at least the place the new element needs.
    void run() {
        std::vector<std::pair<uint64_t, int32_t>> alike;
        for (int32_t done = 0, step = 0; done < left_; ++step) {
            while (head_[u(least_)] < 0) ++least_;
            const int32_t p = head_[u(least_)];
            unlink(p);
            element_[u(p)] = 1;
            int32_t whole = weight_[u(p)];

            // The clique: all p touches, itself or through its elements.
            const size_t start = pool_.size();
            int32_t reach = 0;
            mark_[u(p)] = step;
            const auto take = [&](int32_t v) {
                if (dead_[u(v)] || element_[u(v)] || mark_[u(v)] == step) return;
                mark_[u(v)] = step;
                pool_.push_back(v);
                reach += weight_[u(v)];
            };
            for (int32_t k = 0; k < elems_[u(p)]; ++k) {
                const int32_t e = pool_[at_[u(p)] + u(k)];
                if (dead_[u(e)]) continue;
                for (int32_t q = 0; q < vars_[u(e)]; ++q) take(pool_[at_[u(e)] + u(q)]);
                dead_[u(e)] = 1, parent_[u(e)] = p;
            }
            for (int32_t k = 0; k < vars_[u(p)]; ++k) take(pool_[at_[u(p)] + u(elems_[u(p)] + k)]);
            const auto count = static_cast<int32_t>(pool_.size() - start);

            // How much of each element they are in lies outside this one.
            for (int32_t k = 0; k < count; ++k) {
                const int32_t i = pool_[start + u(k)];
                for (int32_t q = 0; q < elems_[u(i)]; ++q) {
                    const int32_t e = pool_[at_[u(i)] + u(q)];
                    if (dead_[u(e)]) continue;
                    if (seen_[u(e)] != step) seen_[u(e)] = step, outside_[u(e)] = size_[u(e)];
                    outside_[u(e)] -= weight_[u(i)];
                }
            }

            alike.clear();
            for (int32_t k = 0; k < count; ++k) {
                const int32_t i = pool_[start + u(k)];
                unlink(i);
                int32_t* const list = pool_.data() + at_[u(i)];
                const int32_t e0 = elems_[u(i)], v0 = vars_[u(i)];
                int32_t es = 0, far = 0;
                uint64_t key = 0;
                keep_.clear();
                for (int32_t q = 0; q < e0; ++q) {
                    const int32_t e = list[q];
                    if (dead_[u(e)]) continue;
                    if (outside_[u(e)] <= 0) {  // wholly inside the new one
                        dead_[u(e)] = 1, parent_[u(e)] = p;
                        continue;
                    }
                    far += outside_[u(e)], key += static_cast<uint64_t>(e) * 0x9E3779B97F4A7C15ull;
                    keep_.push_back(e), ++es;
                }
                for (int32_t q = 0; q < v0; ++q) {
                    const int32_t v = list[e0 + q];
                    if (dead_[u(v)] || element_[u(v)] || mark_[u(v)] == step) continue;
                    far += weight_[u(v)], key += static_cast<uint64_t>(v) * 0x9E3779B97F4A7C15ull;
                    keep_.push_back(v);
                }
                if (keep_.empty()) {  // it touches nothing else: gone with p at no cost
                    dead_[u(i)] = 1, parent_[u(i)] = p;
                    whole += weight_[u(i)];
                    reach -= weight_[u(i)];
                    continue;
                }
                list[0] = p;
                std::copy(keep_.begin(), keep_.end(), list + 1);
                elems_[u(i)] = es + 1, vars_[u(i)] = static_cast<int32_t>(keep_.size()) - es;
                degree_[u(i)] = std::min(far, degree_[u(i)]);  // the rest is added below
                alike.emplace_back(key, i);
            }
            done += whole;
            size_[u(p)] = reach;

            // Those that touch the same become one.
            std::sort(alike.begin(), alike.end());
            for (size_t a = 0; a < alike.size(); ++a) {
                const int32_t i = alike[a].second;
                if (dead_[u(i)]) continue;
                bool marked = false;
                for (size_t b = a + 1; b < alike.size() && alike[b].first == alike[a].first; ++b) {
                    const int32_t j = alike[b].second;
                    if (dead_[u(j)] || elems_[u(j)] != elems_[u(i)] || vars_[u(j)] != vars_[u(i)]) continue;
                    const int32_t size = elems_[u(i)] + vars_[u(i)];
                    if (!marked) {
                        ++stamp_, marked = true;
                        if (same_.empty()) same_.assign(u(n_), 0);
                        for (int32_t q = 1; q < size; ++q) same_[u(pool_[at_[u(i)] + u(q)])] = stamp_;
                    }
                    bool equal = true;
                    for (int32_t q = 1; q < size && equal; ++q) equal = same_[u(pool_[at_[u(j)] + u(q)])] == stamp_;
                    if (!equal) continue;
                    weight_[u(i)] += weight_[u(j)];
                    dead_[u(j)] = 1, parent_[u(j)] = i;
                }
            }

            // What stays of the clique, back among those to choose from.
            size_t to = start;
            for (int32_t k = 0; k < count; ++k) {
                const int32_t i = pool_[start + u(k)];
                if (dead_[u(i)]) continue;
                pool_[to++] = i;
                const int32_t d = std::clamp(degree_[u(i)] + reach - weight_[u(i)], 0, std::max(0, left_ - done - weight_[u(i)]));
                link(i, d);
            }
            pool_.resize(to);
            at_[u(p)] = start, vars_[u(p)] = static_cast<int32_t>(to - start), elems_[u(p)] = 0;
        }
    }

    int32_t n_, left_ = 0, least_ = 0, stamp_ = 0;
    std::vector<int32_t> pool_, last_, keep_, same_;
    std::vector<size_t> at_;
    std::vector<int32_t> elems_, vars_, degree_, size_, weight_, head_, next_, prev_, parent_, mark_, outside_, seen_;
    std::vector<uint8_t> element_, dead_;
};

}  // namespace

std::vector<int32_t> minimumDegree(Index n, const int32_t* p, const int32_t* i) {
    if (n <= 0) return {};
    return Degree(n, p, i).order();
}

Sparse symmetricPattern(const Csc& a, bool normal) {
    Csc bare = a;
    bare.x = nullptr;
    const Sparse t = transpose(bare);
    Sparse out;
    out.m = out.n = a.n;
    std::vector<int32_t> mark(static_cast<size_t>(a.n), -1);
    const double full = std::max(16.0, 10 * std::sqrt(static_cast<double>(a.n)));
    int64_t all = 0;
    for (int32_t j = 0; j < a.n; ++j) {
        const auto take = [&](int32_t k) {
            if (k == j || mark[static_cast<size_t>(k)] == j) return;
            mark[static_cast<size_t>(k)] = j;
            out.i.push_back(k);
            ++all;
        };
        if (normal) {
            for (int32_t q = a.p[j]; q < a.p[j + 1]; ++q) {
                const auto r = static_cast<size_t>(a.i[q]);
                if (t.p[r + 1] - t.p[r] > full) continue;
                for (int32_t k = t.p[r]; k < t.p[r + 1]; ++k) take(t.i[static_cast<size_t>(k)]);
            }
        } else {
            for (int32_t q = a.p[j]; q < a.p[j + 1]; ++q) take(a.i[q]);
            for (int32_t q = t.p[static_cast<size_t>(j)]; q < t.p[static_cast<size_t>(j) + 1]; ++q) take(t.i[static_cast<size_t>(q)]);
        }
        if (all > 2'000'000'000) throw Failure("input", "sparse: the matrix has too many entries to order");
        out.p.push_back(static_cast<int32_t>(all));
    }
    return out;
}

}  // namespace bro::linalg
