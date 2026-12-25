// Colours, texts and layers found and changed by name.

#include "lottie/model.h"

#include <algorithm>
#include <cmath>

namespace bro::lottie {

namespace {

std::vector<std::string_view> partsOf(std::string_view where) {
    std::vector<std::string_view> out;
    while (!where.empty()) {
        const size_t slash = where.find('/');
        if (const std::string_view p = where.substr(0, slash); !p.empty()) out.push_back(p);
        if (slash == std::string_view::npos) break;
        where.remove_prefix(slash + 1);
    }
    return out;
}

/// Whether the names wanted are among `path`'s in order.
bool fits(const std::vector<std::string_view>& wanted, const std::vector<std::string>& path) {
    size_t n = 0;
    for (const std::string& name : path)
        if (n < wanted.size() && (wanted[n] == "*" || wanted[n] == name)) ++n;
    return n == wanted.size();
}

template <class A, class Fn>
void eachItem(A& items, std::vector<std::string>& path, Fn&& fn) {
    for (auto& it : items) {
        path.push_back(it.name);
        fn(it, path);
        eachItem(it.items, path, fn);
        path.pop_back();
    }
}

/// `fn(layer, path)` for every layer, a composition's under the layer that
/// shows it first.
template <class A, class Fn>
void eachLayer(A& a, Fn&& fn) {
    std::vector<uint8_t> seen(a.comps.size());
    std::vector<std::string> path;
    const auto walk = [&](const auto& self, size_t comp) -> void {
        if (seen[comp]) return;
        seen[comp] = 1;
        for (auto& l : a.comps[comp].layers) {
            path.push_back(l.name);
            fn(l, path);
            if (l.kind == Layer::Kind::Comp && l.ref >= 0) self(self, static_cast<size_t>(l.ref));
            path.pop_back();
        }
    };
    if (!a.comps.empty()) walk(walk, 0);
}

bool stroked(const Item& it) { return it.kind == Item::Kind::Stroke || it.kind == Item::Kind::GradientStroke; }
bool graded(const Item& it) { return it.kind == Item::Kind::GradientFill || it.kind == Item::Kind::GradientStroke; }

/// The colours a track has among its numbers: every `step`, after `skip`.
std::vector<Color> coloursOf(const Track& t, int count, int step, int skip) {
    std::vector<Color> out;
    if (t.dims < 3) return out;
    for (size_t key = 0; key * static_cast<size_t>(t.dims) < t.from.size(); ++key)
        for (int i = 0; i < count; ++i) {
            const float* v = &t.from[key * static_cast<size_t>(t.dims) + static_cast<size_t>(i * step + skip)];
            const Color c{v[0], v[1], v[2], 1};
            if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
        }
    return out;
}

bool same(const float* v, const Color& c) {
    return std::fabs(v[0] - c.r) < 0.003f && std::fabs(v[1] - c.g) < 0.003f && std::fabs(v[2] - c.b) < 0.003f;
}
int swapIn(Track& t, int count, int step, int skip, const Color& from, const Color& to) {
    int changed = 0;
    if (t.dims < 3) return 0;
    for (auto* values : {&t.from, &t.to})
        for (size_t key = 0; key + static_cast<size_t>(t.dims) <= values->size(); key += static_cast<size_t>(t.dims))
            for (int i = 0; i < count; ++i) {
                float* v = &(*values)[key + static_cast<size_t>(i * step + skip)];
                if (!same(v, from)) continue;
                v[0] = to.r, v[1] = to.g, v[2] = to.b;
                ++changed;
            }
    return changed ? 1 : 0;
}

}  // namespace

std::vector<Named> named(const Animation& a) {
    std::vector<Named> out;
    eachLayer(a, [&](const Layer& l, const std::vector<std::string>& path) {
        if (l.kind == Layer::Kind::Solid) out.push_back({path, "solid", {l.color}, {}});
        if (l.kind == Layer::Kind::Text)
            for (const TextDoc& d : l.text.docs) {
                Named n{path, "text", {}, d.text};
                if (d.fill) n.colours.push_back(*d.fill);
                out.push_back(std::move(n));
            }
        std::vector<std::string> in = path;
        eachItem(l.items, in, [&](const Item& it, const std::vector<std::string>& at) {
            if (!it.paints()) return;
            if (graded(it)) out.push_back({at, "gradient", coloursOf(it.stops, it.colours, 4, 1), {}});
            else out.push_back({at, stroked(it) ? "stroke" : "fill", coloursOf(it.a, 1, 0, 0), {}});
        });
    });
    return out;
}

int setColour(Animation& a, std::string_view where, const Color& colour, std::string_view which) {
    const auto wanted = partsOf(where);
    const bool fills = which != "stroke", strokes = which != "fill";
    int changed = 0;
    eachLayer(a, [&](Layer& l, const std::vector<std::string>& path) {
        if (fits(wanted, path)) {
            if (l.kind == Layer::Kind::Solid && fills) l.color = {colour.r, colour.g, colour.b, l.color.a}, ++changed;
            for (TextDoc& d : l.text.docs) {
                if (fills && d.fill) d.fill = colour, ++changed;
                if (strokes && d.stroke) d.stroke = colour, ++changed;
            }
        }
        std::vector<std::string> in = path;
        eachItem(l.items, in, [&](Item& it, const std::vector<std::string>& at) {
            if (!it.paints() || !(stroked(it) ? strokes : fills) || !fits(wanted, at)) return;
            if (graded(it)) {
                // One colour all over, its alphas as they are.
                for (auto* values : {&it.stops.from, &it.stops.to})
                    for (size_t key = 0; key + static_cast<size_t>(it.stops.dims) <= values->size(); key += static_cast<size_t>(std::max(1, it.stops.dims)))
                        for (int i = 0; i < it.colours; ++i) {
                            float* v = &(*values)[key + static_cast<size_t>(i) * 4 + 1];
                            v[0] = colour.r, v[1] = colour.g, v[2] = colour.b;
                        }
            } else {
                it.a.set({colour.r, colour.g, colour.b});
            }
            ++changed;
        });
    });
    settle(a);
    return changed;
}

int swapColour(Animation& a, const Color& from, const Color& to) {
    int changed = 0;
    const auto one = [&](Color& c) {
        const float v[3] = {c.r, c.g, c.b};
        if (same(v, from)) c = {to.r, to.g, to.b, c.a}, ++changed;
    };
    eachLayer(a, [&](Layer& l, const std::vector<std::string>& path) {
        if (l.kind == Layer::Kind::Solid) one(l.color);
        for (TextDoc& d : l.text.docs) {
            if (d.fill) one(*d.fill);
            if (d.stroke) one(*d.stroke);
        }
        std::vector<std::string> in = path;
        eachItem(l.items, in, [&](Item& it, const std::vector<std::string>&) {
            if (!it.paints()) return;
            changed += graded(it) ? swapIn(it.stops, it.colours, 4, 1, from, to) : swapIn(it.a, 1, 0, 0, from, to);
        });
    });
    settle(a);
    return changed;
}

int setText(Animation& a, std::string_view where, const std::string& text, const Outside& outside) {
    const auto wanted = partsOf(where);
    int changed = 0;
    eachLayer(a, [&](Layer& l, const std::vector<std::string>& path) {
        if (l.kind != Layer::Kind::Text || !fits(wanted, path)) return;
        for (TextDoc& d : l.text.docs) {
            d.text = text;
            layText(a, d, outside);
        }
        ++changed;
    });
    settle(a);
    return changed;
}

int setHidden(Animation& a, std::string_view where, bool hidden) {
    const auto wanted = partsOf(where);
    int changed = 0;
    // The one named, not what lies in it.
    const auto last = [&](const std::string& name) { return wanted.back() == "*" || wanted.back() == name; };
    eachLayer(a, [&](Layer& l, const std::vector<std::string>& path) {
        if (wanted.empty() || (last(l.name) && fits(wanted, path))) l.hidden = hidden, ++changed;
        if (wanted.empty()) return;
        std::vector<std::string> in = path;
        eachItem(l.items, in, [&](Item& it, const std::vector<std::string>& at) {
            if (it.kind == Item::Kind::Group && last(it.name) && fits(wanted, at)) it.hidden = hidden, ++changed;
        });
    });
    settle(a);
    return changed;
}

}  // namespace bro::lottie
