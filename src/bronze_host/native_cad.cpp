// bro.cad's solids: their faces, edges and measures, and the checks.

#include "bronze_host/native_cad.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_values.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

extern "C" void bro_cad_main();
extern "C" void bro_cad_sketch_main();
extern "C" void bro_cad_part_main();
extern "C" void bro_cad_drawing_main();
extern "C" void bro_cad_assembly_main();

namespace bro::bronze_host {

using cad::Body;
using cad::Edge;
using cad::Face;
using cad::V3;

namespace {

HostClass g_solidClass;

CadSolid& self(Value v) {
    auto* p = static_cast<CadSolid*>(g_solidClass.unwrap(v));
    if (!p) ev::throwTypeError("bro.cad: not a CadSolid");
    return *p;
}

Value textsOf(const std::vector<std::string>& v) {
    return hostArrayOf(v.size(), [&](size_t i) -> Value { return ev::fromUtf8(v[i]); });
}

Value faceValue(CadSolid& s, size_t i) {
    const Face& f = s.b.faces[i];
    const cad::Surface& g = *f.s;
    const cad::Mass& m = s.mass();
    ObjectBuilder o;
    o.set("id", ev::fromDouble(static_cast<double>(i)));
    o.set("type", ev::fromUtf8(g.name()));
    o.set("tags", textsOf(f.tags));
    o.set("area", ev::fromDouble(m.faceArea[i]));
    o.set("center", cadPoint(m.faceCentre[i]));
    if (g.flat()) o.set("middle", cadPoint(m.faceMiddle[i]));
    o.set("normal", cadPoint(f.out(g.flat() ? g.f.o : g.nearest(m.faceCentre[i]))));
    if (g.turns() || g.kind == cad::SurfaceKind::Helix) {
        o.set("axis", cadPoint(g.f.z));
        o.set("origin", cadPoint(g.f.o));
        o.set("radius", ev::fromDouble(g.r));
        o.set("inward", ev::fromBool(f.sense < 0));
    }
    if (g.kind == cad::SurfaceKind::Torus) o.set("tube", ev::fromDouble(g.r2));
    if (g.kind == cad::SurfaceKind::Cone) o.set("angle", ev::fromDouble(std::abs(g.a) * 180 / cad::kPi));
    if (g.kind == cad::SurfaceKind::Helix) o.set("pitch", ev::fromDouble(g.pitch));
    return o.get();
}

Value edgeValue(const Body& b, size_t i) {
    const Edge& e = b.edges[i];
    ObjectBuilder o;
    o.set("id", ev::fromDouble(static_cast<double>(i)));
    o.set("type", ev::fromUtf8(e.c.name()));
    o.set("length", ev::fromDouble(e.length()));
    o.set("convex", ev::fromBool(e.convex));
    o.set("smooth", ev::fromBool(e.smooth));
    o.set("angle", ev::fromDouble(e.angle * 180 / cad::kPi));
    const double f[2] = {static_cast<double>(e.f0), static_cast<double>(e.f1)};
    o.set("faces", hostArrayOf(2, [&](size_t k) -> Value { return ev::fromDouble(f[k]); }));
    o.set("closed", ev::fromBool(e.ring));
    o.set("start", cadPoint(e.at(0)));
    o.set("end", cadPoint(e.at(1)));
    o.set("mid", cadPoint(e.at(0.5)));
    o.set("direction", cadPoint(e.along(0.5)));
    if (e.c.turns()) {
        o.set("center", cadPoint(e.c.f.o));
        o.set("axis", cadPoint(e.c.f.z));
        o.set("radius", ev::fromDouble(e.c.r));
        if (e.c.kind == cad::CurveKind::Ellipse) o.set("radius2", ev::fromDouble(e.c.r2));
    }
    return o.get();
}

// The skin with a normal for each face at each corner.
Value meshValue(const Body& b, double chord) {
    const cad::Skin s = cad::skin(b, chord);
    std::vector<float> pos, nor;
    std::vector<uint32_t> idx;
    std::unordered_map<uint64_t, uint32_t> at;
    idx.reserve(s.tri.size() * 3);
    const auto put = [](std::vector<float>& v, V3 p) {
        v.push_back(static_cast<float>(p.x));
        v.push_back(static_cast<float>(p.y));
        v.push_back(static_cast<float>(p.z));
    };
    for (size_t t = 0; t < s.tri.size(); ++t) {
        const V3 flat = cad::norm(cad::cross(s.p[s.tri[t][1]] - s.p[s.tri[t][0]], s.p[s.tri[t][2]] - s.p[s.tri[t][0]]));
        for (const uint32_t v : s.tri[t]) {
            const uint64_t key = b.exact ? static_cast<uint64_t>(s.of[t]) << 32 | v : static_cast<uint64_t>(t) << 32 | v;
            const auto [it, fresh] = at.try_emplace(key, static_cast<uint32_t>(pos.size() / 3));
            if (fresh) {
                put(pos, s.p[v]);
                V3 n = b.exact ? b.faces[s.of[t]].out(s.p[v]) : flat;
                // At a cone's tip and the like the surface has no one normal.
                if (!cad::finite(n) || cad::dot(n, flat) < 0.2) n = flat;
                put(nor, n);
            }
            idx.push_back(it->second);
        }
    }
    ObjectBuilder o;
    o.set("positions", makeFloat32Array(pos));
    o.set("normals", makeFloat32Array(nor));
    o.set("indices", makeUint32Array(idx));
    o.set("faces", makeUint32Array(s.of));
    return o.get();
}

// The sharp edges as thin three-sided bars, to be drawn over the faces.
Value barsValue(const Body& b, double r, double chord) {
    std::vector<float> pos, nor;
    std::vector<uint32_t> idx;
    const auto put = [](std::vector<float>& v, V3 p) {
        v.push_back(static_cast<float>(p.x));
        v.push_back(static_cast<float>(p.y));
        v.push_back(static_cast<float>(p.z));
    };
    for (const Edge& e : b.edges) {
        if (e.smooth) continue;
        std::vector<V3> p{e.at(0)};
        const auto go = [&](auto&& again, double t0, V3 a, double t1, V3 z, int deep) -> void {
            const V3 m = e.at((t0 + t1) / 2);
            if (e.c.kind != cad::CurveKind::Line && (deep < 3 || (deep < 9 && cad::len(m - (a + z) * 0.5) > chord))) {
                again(again, t0, a, (t0 + t1) / 2, m, deep + 1);
                again(again, (t0 + t1) / 2, m, t1, z, deep + 1);
            } else {
                p.push_back(z);
            }
        };
        go(go, 0, p[0], 1, e.at(1), 0);
        for (size_t i = 0; i + 1 < p.size(); ++i) {
            if (cad::len(p[i + 1] - p[i]) < 1e-9) continue;
            const cad::Frame f = cad::Frame::axis(p[i], p[i + 1] - p[i]);
            const auto base = static_cast<uint32_t>(pos.size() / 3);
            for (const V3& q : {p[i], p[i + 1]})
                for (int k = 0; k < 3; ++k) {
                    const V3 d = f.dir(std::cos(k * cad::kTau / 3), std::sin(k * cad::kTau / 3));
                    put(pos, q + d * r);
                    put(nor, d);
                }
            for (uint32_t k = 0; k < 3; ++k) {
                const uint32_t n = (k + 1) % 3;
                for (const uint32_t v : {k, n, n + 3, k, n + 3, k + 3}) idx.push_back(base + v);
            }
        }
    }
    ObjectBuilder o;
    o.set("positions", makeFloat32Array(pos));
    o.set("normals", makeFloat32Array(nor));
    o.set("indices", makeUint32Array(idx));
    return o.get();
}

Value boxValue(const cad::Bounds& b) {
    ObjectBuilder o;
    o.set("min", cadPoint(b.lo));
    o.set("max", cadPoint(b.hi));
    o.set("size", cadPoint(b.hi - b.lo));
    return o.get();
}

void decorate(ObjectBuilder& b) {
    b.accessor("exact", [](Value v, std::span<const Value>) -> Value { return ev::fromBool(self(v).b.exact); }, nullptr);
    b.accessor("why", [](Value v, std::span<const Value>) -> Value { return ev::fromUtf8(self(v).b.why); }, nullptr);
    b.accessor("tolerance", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(self(v).b.tol); }, nullptr);
    b.accessor("volume", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(self(v).mass().volume); }, nullptr);
    b.accessor("area", [](Value v, std::span<const Value>) -> Value { return ev::fromDouble(self(v).mass().area); }, nullptr);
    b.accessor("center", [](Value v, std::span<const Value>) -> Value { return cadPoint(self(v).mass().centre); }, nullptr);
    b.accessor("bounds", [](Value v, std::span<const Value>) -> Value { return boxValue(self(v).box()); }, nullptr);
    b.accessor("threads", [](Value v, std::span<const Value>) -> Value {
        const auto& t = self(v).b.threads;
        return hostArrayOf(t.size(), [&](size_t i) -> Value {
            ObjectBuilder o;
            o.set("name", ev::fromUtf8(t[i].name));
            o.set("origin", cadPoint(t[i].o));
            o.set("axis", cadPoint(t[i].axis));
            o.set("major", ev::fromDouble(t[i].major));
            o.set("minor", ev::fromDouble(t[i].minor));
            o.set("pitch", ev::fromDouble(t[i].pitch));
            o.set("length", ev::fromDouble(t[i].length));
            o.set("internal", ev::fromBool(t[i].inside));
            o.set("left", ev::fromBool(t[i].left));
            return o.get();
        });
    }, nullptr);
    b.def("_faces", 0, [](Value v, std::span<const Value>) -> Value {
        CadSolid& s = self(v);
        return hostArrayOf(s.b.faces.size(), [&](size_t i) -> Value { return faceValue(s, i); });
    });
    b.def("_edges", 0, [](Value v, std::span<const Value>) -> Value {
        const Body& s = self(v).b;
        return hostArrayOf(s.edges.size(), [&](size_t i) -> Value { return edgeValue(s, i); });
    });
    b.def("_inertia", 0, [](Value v, std::span<const Value>) -> Value {
        const auto& i = self(v).mass().inertia;
        return cadNumbers({i.begin(), i.end()});
    });
    b.def("_mesh", 1, [](Value v, std::span<const Value> a) -> Value { return meshValue(self(v).b, numAt(a, 0)); });
    b.def("_bars", 2, [](Value v, std::span<const Value> a) -> Value { return barsValue(self(v).b, numAt(a, 0), numAt(a, 1)); });
}

// ---- checks ------------------------------------------------------------------------

Value wallsFn(Value, std::span<const Value> a) {
    const auto w = cad::walls(cadSolidAt(a, 0).b, numAt(a, 1), satCast<int>(numAt(a, 2)));
    return hostArrayOf(w.size(), [&](size_t i) -> Value {
        ObjectBuilder o;
        o.set("thickness", ev::fromDouble(w[i].thick));
        o.set("at", cadPoint(w[i].at));
        o.set("to", cadPoint(w[i].to));
        const double f[2] = {static_cast<double>(w[i].face), static_cast<double>(w[i].other)};
        o.set("faces", hostArrayOf(2, [&](size_t k) -> Value { return ev::fromDouble(f[k]); }));
        return o.get();
    });
}

Value clashFn(Value, std::span<const Value> a) {
    const cad::Clash c = cad::interference(cadSolidAt(a, 0).b, cadSolidAt(a, 1).b);
    ObjectBuilder o;
    o.set("volume", ev::fromDouble(c.volume));
    o.set("center", c.volume > 0 ? cadPoint(c.centre) : ev::null());
    o.set("bounds", c.volume > 0 ? boxValue(c.box) : ev::null());
    return o.get();
}

Value apartFn(Value, std::span<const Value> a) {
    CadSolid &x = cadSolidAt(a, 0), &y = cadSolidAt(a, 1);
    const double chord = hasArg(a, 2) ? numAt(a, 2) : 1e-4 * std::max(x.b.scale(), y.b.scale());
    const cad::Tree &s = x.tree(chord), &t = y.tree(chord);
    cad::Apart d = s.apart(t);
    // One within the other touches nowhere, and is still in the same place.
    if (d.d > 0 && (t.inside(s.skin().p[s.skin().tri[0][0]]) || s.inside(t.skin().p[t.skin().tri[0][0]]))) d.d = 0;
    ObjectBuilder o;
    o.set("distance", ev::fromDouble(d.d));
    o.set("a", cadPoint(d.a));
    o.set("b", cadPoint(d.b));
    const double f[2] = {d.ta == ~0u ? -1.0 : static_cast<double>(s.skin().of[d.ta]), d.tb == ~0u ? -1.0 : static_cast<double>(t.skin().of[d.tb])};
    o.set("faces", hostArrayOf(2, [&](size_t k) -> Value { return ev::fromDouble(f[k]); }));
    o.set("tolerance", ev::fromDouble(2 * chord));
    return o.get();
}

Value pulledFn(Value, std::span<const Value> a) {
    const auto d = cadNumbersAt(a, 1, 3);
    const auto p = cad::pulled(cadSolidAt(a, 0).b, {d[0], d[1], d[2]});
    return hostArrayOf(p.size(), [&](size_t i) -> Value {
        ObjectBuilder o;
        o.set("face", ev::fromDouble(static_cast<double>(i)));
        o.set("min", ev::fromDouble(p[i].least * 180 / cad::kPi));
        o.set("max", ev::fromDouble(p[i].most * 180 / cad::kPi));
        o.set("undercut", ev::fromDouble(p[i].undercut));
        return o.get();
    });
}

Value overhangsFn(Value, std::span<const Value> a) {
    const auto u = cadNumbersAt(a, 1, 3);
    const auto h = cad::overhangs(cadSolidAt(a, 0).b, {u[0], u[1], u[2]}, numAt(a, 2) * cad::kPi / 180);
    return hostArrayOf(h.size(), [&](size_t i) -> Value {
        ObjectBuilder o;
        o.set("face", ev::fromDouble(h[i].face));
        o.set("area", ev::fromDouble(h[i].area));
        o.set("angle", ev::fromDouble(h[i].angle * 180 / cad::kPi));
        o.set("at", cadPoint(h[i].at));
        o.set("bridge", ev::fromDouble(h[i].bridge));
        o.set("cantilever", ev::fromDouble(h[i].cantilever));
        return o.get();
    });
}

// reached(solid, direction, [radius, length, holder radius, corner radius], cell)
Value reachedFn(Value, std::span<const Value> a) {
    const auto d = cadNumbersAt(a, 1, 3), c = cadNumbersAt(a, 2, 4);
    return cadNumbers(cad::reached(cadSolidAt(a, 0).b, {d[0], d[1], d[2]}, {c[0], c[1], c[2], c[3]}, numAt(a, 3)));
}

Value insideFn(Value, std::span<const Value> a) {
    CadSolid& s = cadSolidAt(a, 0);
    const auto p = cadNumbersAt(a, 1, 3);
    return ev::fromBool(s.tree(1e-4 * s.b.scale()).inside({p[0], p[1], p[2]}));
}

Value sameFn(Value, std::span<const Value> a) { return ev::fromBool(cad::sameShape(cadSolidAt(a, 0).b, cadSolidAt(a, 1).b, 1e-7)); }

// What keeps the mesh from bounding a solid, or "".
Value closedFn(Value, std::span<const Value> a) {
    try {
        cad::requireSolid(cadSolidAt(a, 0).b, "the part");
    } catch (const std::runtime_error& e) {
        return ev::fromUtf8(e.what());
    }
    return ev::fromUtf8("");
}

}  // namespace

Value makeCadSolid(Body b) { return g_solidClass.createInstance(std::make_unique<CadSolid>(std::move(b))); }
Value makeCadSolid(Body b, const CadSolid& like, const cad::Motion& m) {
    return g_solidClass.createInstance(std::make_unique<CadSolid>(std::move(b), like, m));
}

CadSolid& cadSolidAt(std::span<const Value> a, size_t i) {
    auto* p = hasArg(a, i) && ev::isObject(a[i]) ? static_cast<CadSolid*>(g_solidClass.unwrap(a[i])) : nullptr;
    if (!p) ev::throwTypeError("bro.cad: a solid is needed");
    return *p;
}

std::vector<const Body*> cadSolidsAt(std::span<const Value> a, size_t i) {
    const Value v = argAt(a, i);
    if (!ev::isArray(v)) return {&cadSolidAt(a, i).b};
    std::vector<const Body*> out;
    const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(v, "length")));
    for (uint32_t k = 0; k < n; ++k) {
        const Value e = ev::getElement(v, k);
        out.push_back(&cadSolidAt(std::span<const Value>(&e, 1), 0).b);
    }
    return out;
}

std::string cadTextAt(std::span<const Value> a, size_t i) {
    if (!hasArg(a, i) || !ev::isString(a[i])) ev::throwTypeError("bro.cad: argument " + std::to_string(i + 1) + " must be a string");
    return ev::toUtf8(a[i]);
}

std::vector<std::string> cadTextsAt(std::span<const Value> a, size_t i) {
    std::vector<std::string> out;
    const Value v = argAt(a, i);
    if (!ev::isArray(v)) return out;
    const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(v, "length")));
    for (uint32_t k = 0; k < n; ++k) {
        const Value e = ev::getElement(v, k);
        out.push_back(ev::isString(e) ? ev::toUtf8(e) : std::string());
    }
    return out;
}

std::vector<double> cadNumbersAt(std::span<const Value> a, size_t i, size_t least) {
    const Value v = argAt(a, i);
    std::vector<double> out;
    const auto info = ev::typedArrayInfo(v);
    if (info && info.elementKind == ev::elements::Float64) {
        out.resize(info.elementCount);
        if (!out.empty()) std::memcpy(out.data(), info.data, out.size() * 8);
    } else {
        if (!ev::isArray(v) && !ev::isTypedArray(v)) ev::throwTypeError("bro.cad: argument " + std::to_string(i + 1) + " must be an array of numbers");
        const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(v, "length")));
        out.reserve(n);
        for (uint32_t k = 0; k < n; ++k) {
            const Value e = ev::getElement(v, k);
            out.push_back(ev::isNumber(e) ? ev::toDouble(e) : cad::kInf);
        }
    }
    for (const double x : out)
        if (!std::isfinite(x)) ev::throwTypeError("bro.cad: a number is missing or not finite");
    if (out.size() < least) ev::throwTypeError("bro.cad: " + std::to_string(least) + " numbers are needed, not " + std::to_string(out.size()));
    return out;
}

std::vector<int> cadIdsAt(std::span<const Value> a, size_t i) {
    std::vector<int> r;
    for (const double d : cadNumbersAt(a, i)) r.push_back(satCast<int>(d));
    return r;
}

cad::Frame cadFrameAt(std::span<const Value> a, size_t i) {
    const auto v = cadNumbersAt(a, i, 9);
    return cad::Frame::make({v[0], v[1], v[2]}, {v[3], v[4], v[5]}, {v[6], v[7], v[8]});
}

cad::Profile cadProfileOf(const std::vector<double>& v, const std::vector<std::string>& names) {
    size_t at = 0, piece = 0;
    const auto next = [&] {
        if (at >= v.size()) cad::fail("the outline's numbers end too soon");
        return v[at++];
    };
    const auto point = [&] {
        const double x = next();
        return cad::V2{x, next()};
    };
    cad::Profile p;
    const auto rings = satCast<size_t>(next());
    for (size_t r = 0; r < rings; ++r) {
        cad::Ring ring;
        const auto n = satCast<size_t>(next());
        for (size_t k = 0; k < n; ++k) {
            const std::string name = piece < names.size() ? names[piece] : "";
            ++piece;
            const int kind = satCast<int>(next());
            if (kind == 2) {
                std::vector<cad::V2> pts;
                const auto count = satCast<size_t>(next());
                for (size_t j = 0; j < count; ++j) pts.push_back(point());
                if (pts.size() < 2) cad::fail("a spline needs two points or more");
                ring.push_back(cad::Seg::spline(pts, name));
                continue;
            }
            const cad::V2 a = point(), b = point();
            if (kind == 0) {
                ring.push_back(cad::Seg::line(a, b, name));
                continue;
            }
            cad::Seg s = cad::Seg::line(a, b, name);
            s.kind = cad::Seg::Arc;
            s.c = point();
            s.sweep = next();
            if (std::abs(cad::len(s.a - s.c) - cad::len(s.b - s.c)) > 1e-5) cad::fail("an arc's ends are not as far from its middle");
            ring.push_back(std::move(s));
        }
        p.rings.push_back(std::move(ring));
    }
    return p;
}

Value cadPoint(V3 p) {
    const double v[3] = {p.x, p.y, p.z};
    return hostArrayOf(3, [&](size_t i) -> Value { return ev::fromDouble(v[i]); });
}

Value cadNumbers(const std::vector<double>& v) {
    const Value arr = ev::createTypedArray(ev::elements::Float64, static_cast<uint32_t>(v.size()));
    if (!v.empty()) ev::fillTypedArray(arr, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(v.data()), v.size() * 8));
    return arr;
}

void installCadModule() {
    g_solidClass.install("CadSolid", 0, [](Value, std::span<const Value>) -> Value {
        return ev::throwTypeError("CadSolid: use bro.cad.extrude, bro.cad.box and the like, or bro.cad.part");
    }, decorate, /*global=*/false);
    ObjectBuilder b;
    b.set("Solid", g_solidClass.constructor());
    b.def("walls", 3, wallsFn);
    b.def("clash", 2, clashFn);
    b.def("apart", 3, apartFn);
    b.def("pulled", 2, pulledFn);
    b.def("overhangs", 3, overhangsFn);
    b.def("reached", 4, reachedFn);
    b.def("inside", 2, insideFn);
    b.def("same", 2, sameFn);
    b.def("closed", 1, closedFn);
    installCadMake(b);
    installCadFiles(b);
    ev::setProperty(ev::globalValue("globalThis").value, "__bro_cad", b.get());
    ev::runEntry(bro_cad_main);
    ev::runEntry(bro_cad_sketch_main);
    ev::runEntry(bro_cad_part_main);
    ev::runEntry(bro_cad_drawing_main);
    ev::runEntry(bro_cad_assembly_main);
}

}  // namespace bro::bronze_host
