#pragma once

// A tree of boxes over a skin's triangles: rays through it, the nearest of it, and
// how far two of them are apart.

#include "cad/body.h"

namespace bro::cad {

struct Hit {
    double t = kInf;
    uint32_t tri = ~0u;
    explicit operator bool() const { return tri != ~0u; }
};
struct Near {
    double d = kInf;
    uint32_t tri = ~0u;
    V3 at;
};
struct Apart {
    double d = kInf;
    V3 a, b;
    uint32_t ta = ~0u, tb = ~0u;
};

class Tree {
public:
    explicit Tree(Skin s);
    const Skin& skin() const { return s_; }
    V3 normal(uint32_t t) const;
    /// The first triangle met between `from` and `to` along the ray. `which` may
    /// turn a triangle down.
    template <class Which>
    Hit ray(V3 o, V3 d, double from, double to, Which which) const {
        Hit h;
        h.t = to;
        const V3 inv{1 / d.x, 1 / d.y, 1 / d.z};
        uint32_t stack[64];
        int n = 0;
        stack[n++] = 0;
        while (n) {
            const Node& k = nodes_[stack[--n]];
            if (!crosses(k.box, o, inv, from, h.t)) continue;
            if (k.count) {
                for (uint32_t i = k.first; i < k.first + k.count; ++i) {
                    const double t = through(order_[i], o, d);
                    if (t > from && t < h.t && which(order_[i])) h.t = t, h.tri = order_[i];
                }
            } else if (n < 62) {
                stack[n++] = k.first;
                stack[n++] = k.first + 1;
            }
        }
        if (!h) h.t = kInf;
        return h;
    }
    Hit ray(V3 o, V3 d, double from = 0, double to = kInf) const {
        return ray(o, d, from, to, [](uint32_t) { return true; });
    }
    Near nearest(V3 p, double within = kInf) const;
    bool inside(V3 p) const;
    /// The nearest points of the two, where they are nearer than `within`.
    Apart apart(const Tree& other, double within = kInf) const;

private:
    struct Node {
        Bounds box;
        uint32_t first = 0, count = 0;  // triangles, or with count 0 two nodes
    };
    void make(uint32_t node, uint32_t from, uint32_t to, const std::vector<V3>& mid);
    static bool crosses(const Bounds& b, V3 o, V3 inv, double from, double to);
    double through(uint32_t t, V3 o, V3 d) const;

    Skin s_;
    std::vector<Node> nodes_;
    std::vector<uint32_t> order_;
};

/// The point of a triangle nearest to p.
V3 nearestOn(V3 p, V3 a, V3 b, V3 c);

}  // namespace bro::cad
