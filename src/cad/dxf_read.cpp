// The outlines of a DXF file: its entities as pieces of lines, arcs and splines, and
// those joined end to end into closed rings, layer by layer.

#include "cad/files.h"
#include "util/from_chars.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <map>
#include <set>
#include <string_view>

namespace bro::cad {

namespace {

struct Pair {
    int code = 0;
    std::string_view text;
};
struct Entity {
    std::string type;
    std::vector<Pair> pairs;

    std::string_view text(int code) const {
        for (const Pair& p : pairs)
            if (p.code == code) return p.text;
        return {};
    }
    double num(int code, double or_ = 0) const;
    int flags(int code) const { return wholeOf(num(code)); }
    V2 point(int code) const { return {num(code), num(code + 10)}; }
    /// Drawn on the back of the plane, so that x goes the other way.
    bool behind() const { return num(230, 1) < 0; }
};

double number(std::string_view s, double or_) {
    if (!s.empty() && s[0] == '+') s.remove_prefix(1);
    double v = or_;
    const std::from_chars_result r = util::from_chars(s.data(), s.data() + s.size(), v);
    return r.ec == std::errc() && std::isfinite(v) ? v : or_;
}
double Entity::num(int code, double or_) const { return number(text(code), or_); }

/// Where a block's plane goes in the drawing.
struct Place {
    V2 o, x{1, 0}, y{0, 1};
    V2 dir(V2 p) const { return x * p.x + y * p.y; }
    V2 at(V2 p) const { return o + dir(p); }
    Place then(const Place& in) const { return {at(in.o), dir(in.x), dir(in.y)}; }
    bool even() const { return std::abs(len(x) - len(y)) < 1e-9 * len(x) && std::abs(dot(x, y)) < 1e-9 * dot(x, x); }
};

struct Block {
    V2 base;
    std::vector<Entity> all;
};

/// The arc between two ends that a polyline's bulge says: the tangent of a quarter of
/// its turn, counterclockwise when positive.
Seg bulged(V2 a, V2 b, double bulge) {
    if (std::abs(bulge) < 1e-9) return Seg::line(a, b);
    const V2 d = b - a, left{-d.y, d.x};
    return Seg::arc(a, b, (a + b) * 0.5 + left * ((1 - bulge * bulge) / (4 * bulge)), bulge > 0);
}

std::vector<V2> walked(const Seg& g) {
    if (g.kind == Seg::Line) return {g.a, g.b};
    std::vector<V2> r;
    for (int i = 0; i <= 32; ++i) r.push_back(g.at(i / 32.0));
    return r;
}

struct Layer {
    std::vector<Seg> loose;
    std::vector<Ring> rings;
};

class Reader {
public:
    Reader(const std::string& text, double gap) : gap_(gap) { split(text); }

    DxfRead run() {
        for (const Entity& e : entities_) entity(e, Place{{}, {unit_, 0}, {0, unit_}}, "", 0);
        for (auto& [name, l] : layers_) joined(name, l);
        for (const auto& [type, n] : left_) out_.warnings.push_back(std::to_string(n) + " " + type + (n == 1 ? " is" : " are") + " not read");
        if (out_.sheets.empty() && out_.open.empty()) out_.warnings.push_back("the file has no outlines");
        return std::move(out_);
    }

private:
    // ---- the file ----
    void split(const std::string& text) {
        if (text.rfind("AutoCAD Binary DXF", 0) == 0) fail("this DXF file is a binary one; it is to be saved as text (ASCII)");
        std::vector<Pair> all;
        size_t at = 0;
        const auto next = [&](std::string_view& s) {
            if (at >= text.size()) return false;
            size_t end = text.find('\n', at);
            if (end == std::string::npos) end = text.size();
            s = std::string_view(text).substr(at, end - at);
            at = end + 1;
            while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
            return true;
        };
        std::string_view code, value;
        while (next(code)) {
            if (code.empty() && at >= text.size()) break;
            Pair p;
            const auto r = std::from_chars(code.data(), code.data() + code.size(), p.code);
            if (r.ec != std::errc() || !next(value)) fail("this is not a DXF file: line " + std::to_string(2 * all.size() + 1) + " is no group code");
            p.text = value;
            all.push_back(p);
        }
        std::string section;
        Block* block = nullptr;
        for (size_t i = 0; i < all.size();) {
            if (all[i].code != 0) {
                if (section == "HEADER" && all[i].code == 9 && all[i].text == "$INSUNITS" && i + 1 < all.size()) units(wholeOf(number(all[i + 1].text, 0)));
                ++i;
                continue;
            }
            Entity e;
            e.type = std::string(all[i].text);
            for (++i; i < all.size() && all[i].code != 0; ++i) {
                // The header is one long entity after its section's name.
                if (e.type == "SECTION" && all[i].code == 9) break;
                e.pairs.push_back(all[i]);
            }
            if (e.type == "SECTION") section = std::string(e.text(2)), block = nullptr;
            else if (e.type == "ENDSEC") section.clear();
            else if (section == "BLOCKS" && e.type == "BLOCK") {
                block = &blocks_[std::string(e.text(2))];
                block->base = e.point(10);
            } else if (e.type == "ENDBLK") block = nullptr;
            else if (section == "BLOCKS" && block) block->all.push_back(std::move(e));
            else if (section == "ENTITIES") entities_.push_back(std::move(e));
        }
        if (all.empty()) fail("this is not a DXF file: it is empty");
        fold(entities_);
        for (auto& [name, b] : blocks_) fold(b.all);
        if (!said_) out_.warnings.push_back("the file does not say its units; millimetres are taken");
    }
    void units(int u) {
        static const std::map<int, double> k{{1, 25.4}, {2, 304.8}, {4, 1}, {5, 10}, {6, 1000}, {8, 25.4e-6}, {9, 0.0254}, {10, 914.4}, {13, 1e-3}, {14, 100}};
        const auto it = k.find(u);
        if (it != k.end()) unit_ = it->second, said_ = true;
    }
    // The vertices of a POLYLINE come after it as entities; here into its own pairs,
    // as a LWPOLYLINE has them.
    static void fold(std::vector<Entity>& all) {
        std::vector<Entity> r;
        for (size_t i = 0; i < all.size(); ++i) {
            if (all[i].type != "POLYLINE") {
                r.push_back(std::move(all[i]));
                continue;
            }
            Entity p = std::move(all[i]);
            // Its own 10 and 20 are no vertex.
            std::erase_if(p.pairs, [](const Pair& q) { return q.code == 10 || q.code == 20 || q.code == 42; });
            for (; i + 1 < all.size() && all[i + 1].type == "VERTEX"; ++i) {
                const Entity& v = all[i + 1];
                if (v.flags(70) & 16) continue;  // a corner of a spline's frame
                for (const Pair& q : v.pairs)
                    if (q.code == 10 || q.code == 20 || q.code == 42) p.pairs.push_back(q);
            }
            if (i + 1 < all.size() && all[i + 1].type == "SEQEND") ++i;
            r.push_back(std::move(p));
        }
        all = std::move(r);
    }

    // ---- entities ----
    void add(const std::string& layer, const Seg& g, const Place& at) {
        Layer& l = layers_[layer];
        if (g.kind == Seg::Arc && !at.even()) {
            // A circle that is not scaled alike both ways is an ellipse.
            const int n = std::abs(g.sweep) > kPi ? 2 : 1;
            for (int k = 0; k < n; ++k) {
                std::vector<V2> p;
                for (int i = 0; i <= 24; ++i) p.push_back(at.at(g.at((k + i / 24.0) / n)));
                l.loose.push_back(Seg::spline(p));
            }
            return;
        }
        if (g.kind == Seg::Line && len(at.dir(g.b - g.a)) < 1e-6) return;
        l.loose.push_back(g.moved(at.o, at.x, at.y));
    }

    void entity(const Entity& e, const Place& outer, const std::string& from, int deep) {
        if (e.flags(67) == 1) return;  // on the paper, not in the drawing
        std::string layer(e.text(8));
        if (layer.empty()) layer = "0";
        if (layer == "0" && !from.empty()) layer = from;
        const std::string& t = e.type;
        // Lines, splines and ellipses are given in space, the others in their own plane.
        const Place own = e.behind() ? outer.then({{}, {-1, 0}, {0, 1}}) : outer;
        if (t == "LINE") {
            add(layer, Seg::line(e.point(10), e.point(11)), outer);
        } else if (t == "CIRCLE") {
            if (e.num(40) > 0) add(layer, Seg::circle(e.point(10), e.num(40)), own);
        } else if (t == "ARC") {
            const V2 c = e.point(10);
            const double r = e.num(40), a = e.num(50) * kPi / 180, b = e.num(51) * kPi / 180;
            if (r > 0) add(layer, Seg::arc(c + V2{std::cos(a), std::sin(a)} * r, c + V2{std::cos(b), std::sin(b)} * r, c, true), own);
        } else if (t == "ELLIPSE") {
            ellipse(e, layer, outer);
        } else if (t == "SPLINE") {
            spline(e, layer, outer);
        } else if (t == "LWPOLYLINE" || t == "POLYLINE") {
            if (t == "POLYLINE" && (e.flags(70) & (16 | 64))) {
                ++left_["mesh"];
                return;
            }
            polyline(e, layer, own);
        } else if (t == "INSERT") {
            insert(e, layer, own, deep);
        } else if (t != "VERTEX" && t != "SEQEND" && t != "VIEWPORT" && t != "ATTDEF" && t != "ATTRIB" && t != "POINT") {
            ++left_[t];
        }
    }

    void ellipse(const Entity& e, const std::string& layer, const Place& at) {
        const V2 c = e.point(10), m = e.point(11);
        const V2 n = V2{-m.y, m.x} * (e.num(40, 1) * (e.behind() ? -1 : 1));
        const double a = e.num(41, 0);
        double sweep = e.num(42, kTau) - a;
        if (sweep <= 1e-9) sweep += kTau;
        if (len(m) < 1e-9 || len(n) < 1e-9) return;
        const int parts = sweep > kPi + 1e-9 ? 2 : 1;
        for (int k = 0; k < parts; ++k) {
            std::vector<V2> p;
            for (int i = 0; i <= 24; ++i) {
                const double s = a + sweep * (k + i / 24.0) / parts;
                p.push_back(at.at(c + m * std::cos(s) + n * std::sin(s)));
            }
            layers_[layer].loose.push_back(Seg::spline(p));
        }
    }

    void spline(const Entity& e, const std::string& layer, const Place& at) {
        NurbsCurve n;
        std::vector<V2> fit;
        n.degree = wholeOf(e.num(71, 3));
        for (const Pair& p : e.pairs) {
            const double v = number(p.text, 0);
            if (p.code == 40) n.knots.push_back(v);
            if (p.code == 41) n.weights.push_back(v);
            if (p.code == 10) n.points.push_back({v, 0, 0});
            if (p.code == 20 && !n.points.empty()) n.points.back().y = v;
            if (p.code == 11) fit.push_back({v, 0});
            if (p.code == 21 && !fit.empty()) fit.back().y = v;
        }
        if (n.weights.size() != n.points.size()) n.weights.assign(n.points.size(), 1);
        const size_t least = static_cast<size_t>(std::max(n.degree, 1)) + 1;
        const bool whole = n.degree >= 1 && n.points.size() >= least && n.knots.size() == n.points.size() + least && std::is_sorted(n.knots.begin(), n.knots.end()) && n.to() > n.from();
        if (!whole && fit.size() < 2) {
            out_.warnings.push_back("a spline on layer '" + layer + "' is not whole, and is left out");
            return;
        }
        // Through points close together, in two pieces, since it may close on itself.
        std::vector<V2> p;
        if (whole) {
            const int count = 2 * std::clamp(static_cast<int>(n.points.size()) * 4, 16, 512);
            for (int i = 0; i <= count; ++i) {
                const V3 q = n.at(n.from() + (n.to() - n.from()) * i / count);
                p.push_back(at.at({q.x, q.y}));
            }
        } else {
            const Seg s = Seg::spline(fit);
            const int count = 2 * std::clamp(static_cast<int>(fit.size()) * 4, 16, 512);
            for (int i = 0; i <= count; ++i) p.push_back(at.at(s.at(static_cast<double>(i) / count)));
        }
        const auto half = p.begin() + static_cast<std::ptrdiff_t>(p.size() / 2);
        layers_[layer].loose.push_back(Seg::spline({p.begin(), half + 1}));
        layers_[layer].loose.push_back(Seg::spline({half, p.end()}));
    }

    void polyline(const Entity& e, const std::string& layer, const Place& at) {
        std::vector<std::pair<V2, double>> v;
        for (const Pair& p : e.pairs) {
            if (p.code == 10) v.push_back({{number(p.text, 0), 0}, 0});
            if (v.empty()) continue;
            if (p.code == 20) v.back().first.y = number(p.text, 0);
            if (p.code == 42) v.back().second = number(p.text, 0);
        }
        // The first again at the end, or twice one after another.
        const bool closed = (e.flags(70) & 1) != 0;
        std::vector<std::pair<V2, double>> k;
        for (size_t i = 0; i < v.size(); ++i) {
            const bool last = i + 1 == v.size();
            const V2 next = !last ? v[i + 1].first : closed ? v[0].first : V2{kInf, kInf};
            if (!(len(at.dir(next - v[i].first)) < 1e-6)) k.push_back(v[i]);
        }
        const size_t n = k.size();
        if (n < 2) return;
        for (size_t i = 0; i + (closed ? 0 : 1) < n; ++i) add(layer, bulged(k[i].first, k[(i + 1) % n].first, k[i].second), at);
    }

    void insert(const Entity& e, const std::string& layer, const Place& outer, int deep) {
        const auto b = blocks_.find(std::string(e.text(2)));
        if (b == blocks_.end()) {
            ++left_["INSERT"];
            return;
        }
        if (deep > 16) fail("the file's blocks go round in a circle");
        const double a = e.num(50) * kPi / 180, sx = e.num(41, 1), sy = e.num(42, 1), c = std::cos(a), s = std::sin(a);
        const int columns = std::clamp(wholeOf(e.num(70, 1)), 1, 1000), rows = std::clamp(wholeOf(e.num(71, 1)), 1, 1000);
        for (int j = 0; j < rows; ++j)
            for (int i = 0; i < columns; ++i) {
                Place p{e.point(10), V2{c, s} * sx, V2{-s, c} * sy};
                const V2 step{i * e.num(44), j * e.num(45)};
                p.o = p.o + V2{c, s} * step.x + V2{-s, c} * step.y - p.dir(b->second.base);
                const Place whole = outer.then(p);
                for (const Entity& k : b->second.all) {
                    if (++made_ > 2000000) fail("the file has more than two million entities");
                    entity(k, whole, layer, deep + 1);
                }
            }
    }

    // ---- rings ----
    void joined(const std::string& name, Layer& l) {
        std::vector<Seg>& g = l.loose;
        // What is there twice cuts twice and closes with itself: once is enough.
        std::map<std::array<int64_t, 6>, size_t> once;
        std::vector<Seg> kept;
        const auto cell = [&](double v) { return std::llround(std::fmax(-1e18, std::fmin(1e18, v / gap_))); };
        const auto key = [&](V2 p) { return std::array<int64_t, 2>{cell(p.x), cell(p.y)}; };
        size_t twice = 0;
        for (Seg& s : g) {
            auto a = key(s.a), b = key(s.b);
            const auto m = key(s.at(0.5));
            if (b < a) std::swap(a, b);
            if (once.emplace(std::array<int64_t, 6>{a[0], a[1], b[0], b[1], m[0], m[1]}, 0).second) kept.push_back(std::move(s));
            else ++twice;
        }
        g = std::move(kept);
        if (twice) out_.warnings.push_back(std::to_string(twice) + " pieces on layer '" + name + "' are there twice, and taken once");

        // Ends that are near are one node.
        std::vector<V2> nodes;
        std::map<std::array<int64_t, 2>, std::vector<int>> cells;
        const auto nodeAt = [&](V2 p) {
            const auto c = key(p);
            for (int64_t i = -1; i <= 1; ++i)
                for (int64_t j = -1; j <= 1; ++j)
                    if (const auto it = cells.find({c[0] + i, c[1] + j}); it != cells.end())
                        for (const int k : it->second)
                            if (len(nodes[static_cast<size_t>(k)] - p) <= gap_) return k;
            nodes.push_back(p);
            cells[c].push_back(static_cast<int>(nodes.size() - 1));
            return static_cast<int>(nodes.size() - 1);
        };
        std::vector<std::array<int, 2>> ends(g.size());
        std::vector<char> used(g.size(), 0);
        for (size_t i = 0; i < g.size(); ++i) {
            ends[i] = {nodeAt(g[i].a), nodeAt(g[i].b)};
            if (ends[i][0] != ends[i][1]) continue;
            used[i] = 1;  // by itself: a circle, or no longer than the gap
            if (g[i].kind == Seg::Arc && std::abs(g[i].sweep) > kPi) {
                g[i].b = g[i].a;
                g[i].sweep = g[i].sweep > 0 ? kTau : -kTau;
                l.rings.push_back({g[i]});
            } else if (g[i].kind == Seg::Spline && len(g[i].at(0.5) - g[i].a) > gap_) {
                out_.open.push_back({name, walked(g[i])});
            }
        }
        std::vector<std::vector<size_t>> at(nodes.size());
        for (size_t i = 0; i < g.size(); ++i)
            if (!used[i]) at[static_cast<size_t>(ends[i][0])].push_back(i), at[static_cast<size_t>(ends[i][1])].push_back(i);

        // What leads to an end that nothing goes on from is in no ring.
        std::vector<size_t> degree(nodes.size()), dead;
        std::vector<size_t> stray;
        for (size_t n = 0; n < nodes.size(); ++n)
            if ((degree[n] = at[n].size()) == 1) dead.push_back(n);
        while (!dead.empty()) {
            const size_t n = dead.back();
            dead.pop_back();
            for (const size_t i : at[n]) {
                if (used[i]) continue;
                used[i] = 1;
                stray.push_back(i);
                for (const int k : ends[i])
                    if (--degree[static_cast<size_t>(k)] == 1) dead.push_back(static_cast<size_t>(k));
            }
        }
        // Along what is left; coming back to a place that the way has been at closes a ring.
        struct Step {
            size_t piece;
            bool forward;
            size_t from;
        };
        for (size_t first = 0; first < g.size(); ++first) {
            if (used[first]) continue;
            std::vector<Step> way;
            std::map<size_t, size_t> been;
            size_t n = static_cast<size_t>(ends[first][0]);
            been[n] = 0;
            for (;;) {
                const auto next = std::find_if(at[n].begin(), at[n].end(), [&](size_t i) { return !used[i]; });
                if (next == at[n].end()) break;
                const size_t i = *next;
                used[i] = 1;
                const bool forward = static_cast<size_t>(ends[i][0]) == n;
                way.push_back({i, forward, n});
                n = static_cast<size_t>(ends[i][forward ? 1 : 0]);
                const auto seen = been.find(n);
                if (seen == been.end()) {
                    been[n] = way.size();
                    continue;
                }
                const size_t begin = seen->second;
                Ring r;
                for (size_t k = begin; k < way.size(); ++k) r.push_back(way[k].forward ? g[way[k].piece] : g[way[k].piece].reversed());
                l.rings.push_back(closedUp(std::move(r)));
                for (size_t k = begin + 1; k < way.size(); ++k) been.erase(way[k].from);
                way.resize(begin);
            }
            for (const Step& s : way) stray.push_back(s.piece);
        }
        loose(name, g, ends, stray);
        if (l.rings.empty()) return;
        Sheet sheet{name, {}};
        sheet.outline.rings = std::move(l.rings);
        try {
            sheet.outline.tidy();
            out_.sheets.push_back(std::move(sheet));
        } catch (const std::runtime_error& x) {
            out_.warnings.push_back("layer '" + name + "' is left out: " + x.what());
        }
    }

    // The ends of a ring's pieces brought together, arcs keeping their turn.
    static Ring closedUp(Ring r) {
        for (size_t i = 0; i < r.size(); ++i) {
            Seg& g = r[i];
            const V2 to = r[(i + 1) % r.size()].a;
            const double off = len(g.b - to);
            if (off == 0) continue;
            if (g.kind == Seg::Arc && off > 1e-9) g = bulged(g.a, to, std::tan(g.sweep / 4));
            else if (g.kind == Seg::Spline && off > 1e-9) {
                // Drawn along with its end, little by little.
                std::vector<V2> p = walked(g);
                for (size_t k = 0; k < p.size(); ++k) p[k] = p[k] + (to - g.b) * (static_cast<double>(k) / static_cast<double>(p.size() - 1));
                p.back() = to;
                g = Seg::spline(p);
            } else g.b = to;
        }
        return r;
    }

    // Pieces that close with nothing, as long as they go on from one another.
    void loose(const std::string& name, const std::vector<Seg>& g, const std::vector<std::array<int, 2>>& ends, const std::vector<size_t>& stray) {
        std::multimap<int, size_t> at;
        std::set<size_t> left(stray.begin(), stray.end());
        for (const size_t i : left) at.emplace(ends[i][0], i), at.emplace(ends[i][1], i);
        const auto next = [&](int n) {
            size_t found = g.size();
            const auto range = at.equal_range(n);
            for (auto it = range.first; it != range.second && found == g.size(); ++it)
                if (left.count(it->second)) found = it->second;
            return found;
        };
        while (!left.empty()) {
            // From an end, where there is one.
            size_t i = *left.begin();
            for (const size_t k : left) {
                const auto alone = [&](int n) {
                    int c = 0;
                    const auto range = at.equal_range(n);
                    for (auto it = range.first; it != range.second; ++it) c += left.count(it->second) ? 1 : 0;
                    return c == 1;
                };
                if (alone(ends[k][0]) || alone(ends[k][1])) {
                    i = k;
                    if (!alone(ends[k][0])) flip_ = true;
                    break;
                }
            }
            int n = ends[i][flip_ ? 1 : 0];
            flip_ = false;
            DxfRead::Open o{name, {}};
            for (; i < g.size(); i = next(n)) {
                left.erase(i);
                const bool forward = ends[i][0] == n;
                std::vector<V2> p = walked(g[i]);
                if (!forward) std::reverse(p.begin(), p.end());
                o.points.insert(o.points.end(), p.begin() + (o.points.empty() ? 0 : 1), p.end());
                n = ends[i][forward ? 1 : 0];
            }
            out_.open.push_back(std::move(o));
        }
    }

    double gap_, unit_ = 1;
    bool said_ = false, flip_ = false;
    size_t made_ = 0;
    std::vector<Entity> entities_;
    std::map<std::string, Block> blocks_;
    std::map<std::string, Layer> layers_;
    std::map<std::string, size_t> left_;
    DxfRead out_;
};

}  // namespace

DxfRead readDxf(const std::string& text, double gap) {
    if (!(gap > 0)) fail("readDxf: the gap must be above nothing");
    return Reader(text, gap).run();
}

}  // namespace bro::cad
