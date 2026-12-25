// bro.cad: sketches solved, outlines, files, drawings and slicing.

#include "bronze_host/host_access.h"
#include "bronze_host/host_values.h"
#include "bronze_host/native_cad.h"
#include "cad/drawing.h"
#include "cad/sketch.h"
#include "cad/slice.h"
#include "office/archive.h"
#include "util/asset_path.h"

#include <algorithm>
#include <cmath>

namespace bro::bronze_host {

using cad::V2;

namespace {

Value idsOf(const std::vector<int>& v) {
    return hostArrayOf(v.size(), [&](size_t i) -> Value { return ev::fromDouble(v[i]); });
}

Value flat(const std::vector<V2>& p) {
    std::vector<double> v;
    for (const V2& q : p) v.push_back(q.x), v.push_back(q.y);
    return cadNumbers(v);
}

// solve(numbers, held, constraints): the constraints laid end to end, each its rule,
// how many places it names, those, and its value.
Value solveFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 0), h = cadNumbersAt(a, 1, v.size()), k = cadNumbersAt(a, 2);
    std::vector<char> held;
    for (size_t i = 0; i < v.size(); ++i) held.push_back(h[i] != 0);
    std::vector<cad::Constraint> all;
    for (size_t i = 0; i + 2 < k.size();) {
        cad::Constraint c;
        c.rule = static_cast<cad::Rule>(satCast<uint8_t>(k[i]));
        const auto n = satCast<size_t>(k[i + 1]);
        i += 2;
        if (n > 8 || i + n >= k.size()) cad::fail("the sketch's constraints end too soon");
        for (size_t j = 0; j < n; ++j) c.at.push_back(satCast<int>(k[i + j]));
        c.value = k[i + n];
        i += n + 1;
        all.push_back(std::move(c));
    }
    const cad::Solved s = cad::solveSketch(v, held, all);
    ObjectBuilder o;
    o.set("ok", ev::fromBool(s.ok));
    o.set("error", ev::fromDouble(s.worst));
    o.set("values", cadNumbers(s.v));
    o.set("freedom", ev::fromDouble(s.freedom));
    std::vector<int> loose;
    for (size_t i = 0; i < s.loose.size(); ++i)
        if (s.loose[i]) loose.push_back(static_cast<int>(i));
    o.set("loose", idsOf(loose));
    o.set("conflict", idsOf(s.conflict));
    o.set("spare", hostArrayOf(s.spare.size(), [&](size_t i) -> Value {
        ObjectBuilder e;
        e.set("constraint", ev::fromDouble(s.spare[i].first));
        e.set("with", idsOf(s.spare[i].second));
        return e.get();
    }));
    return o.get();
}

// The numbers cadProfileOf reads, but for splines, which go as many points.
std::vector<double> numbersOf(const cad::Profile& p) {
    std::vector<double> v{static_cast<double>(p.rings.size())};
    for (const cad::Ring& r : p.rings) {
        v.push_back(static_cast<double>(r.size()));
        for (const cad::Seg& s : r) {
            if (s.kind == cad::Seg::Spline) {
                const int n = s.n ? std::clamp(static_cast<int>(s.n->points.size()) * 2, 32, 512) : 32;
                v.insert(v.end(), {2.0, n + 1.0});
                for (int i = 0; i <= n; ++i) {
                    const V2 q = s.at(static_cast<double>(i) / n);
                    v.insert(v.end(), {q.x, q.y});
                }
                continue;
            }
            v.insert(v.end(), {s.kind == cad::Seg::Line ? 0.0 : 1.0, s.a.x, s.a.y, s.b.x, s.b.y});
            if (s.kind == cad::Seg::Arc) v.insert(v.end(), {s.c.x, s.c.y, s.sweep});
        }
    }
    return v;
}

Value outlineFn(Value, std::span<const Value> a) {
    cad::Frame f;
    const cad::Profile p = cad::outlineOf(cadSolidAt(a, 0).b, satCast<int>(numAt(a, 1)), f);
    ObjectBuilder o;
    o.set("outline", cadNumbers(numbersOf(p)));
    o.set("frame", cadNumbers({f.o.x, f.o.y, f.o.z, f.x.x, f.x.y, f.x.z, f.z.x, f.z.y, f.z.z}));
    return o.get();
}

// cut(solid, [a point of the plane, its normal]): what is behind, and its new faces.
Value cutFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 1, 6);
    cad::Cutting c = cad::cutBy(cadSolidAt(a, 0).b, {v[0], v[1], v[2]}, {v[3], v[4], v[5]});
    if (c.rest.tri.empty()) return ev::null();
    ObjectBuilder o;
    o.set("faces", idsOf(c.faces));
    o.set("solid", makeCadSolid(std::move(c.rest)));
    return o.get();
}

Value svgPathFn(Value, std::span<const Value> a) { return ev::fromUtf8(cad::svgPath(cadProfileOf(cadNumbersAt(a, 0, 1), {}), numAt(a, 1))); }

// dxf(outlines, layers, chord)
Value dxfFn(Value, std::span<const Value> a) {
    std::vector<cad::Sheet> s;
    const auto names = cadTextsAt(a, 1);
    const Value all = argAt(a, 0);
    for (size_t i = 0; i < names.size(); ++i) {
        const Value one = ev::getElement(all, static_cast<uint32_t>(i));
        s.push_back({names[i], cadProfileOf(cadNumbersAt(std::span<const Value>(&one, 1), 0, 1), {})});
    }
    return ev::fromUtf8(cad::writeDxf(s, numAt(a, 2)));
}

struct Skins {
    std::vector<cad::Skin> skins;
    std::vector<cad::Named> named;
};
// (solids, names, chord, colours or -1)
void skinsAt(std::span<const Value> a, Skins& s) {
    const auto bodies = cadSolidsAt(a, 0);
    const auto names = cadTextsAt(a, 1);
    const std::vector<double> colors = hasArg(a, 3) ? cadNumbersAt(a, 3) : std::vector<double>{};
    for (const cad::Body* b : bodies) s.skins.push_back(cad::skin(*b, numAt(a, 2)));
    for (size_t i = 0; i < bodies.size(); ++i) {
        cad::Named n{i < names.size() ? names[i] : "", &s.skins[i], 0, false};
        if (i < colors.size() && colors[i] >= 0) n.color = satCast<uint32_t>(colors[i]), n.colored = true;
        s.named.push_back(std::move(n));
    }
}

Value stlFn(Value, std::span<const Value> a) {
    Skins s;
    skinsAt(a, s);
    cad::Skin all;
    for (const cad::Skin& k : s.skins) {
        const auto base = static_cast<uint32_t>(all.p.size());
        all.p.insert(all.p.end(), k.p.begin(), k.p.end());
        for (const auto& t : k.tri) all.tri.push_back({t[0] + base, t[1] + base, t[2] + base});
    }
    return makeUint8Array(cad::writeStl(all));
}
Value objFn(Value, std::span<const Value> a) {
    Skins s;
    skinsAt(a, s);
    return ev::fromUtf8(cad::writeObj(s.named));
}
Value modelFn(Value, std::span<const Value> a) {
    Skins s;
    skinsAt(a, s);
    return ev::fromUtf8(cad::write3mfModel(s.named));
}

// Colours of solids as 0xRRGGBB, -1 for one that has none.
std::vector<int> colorsAt(std::span<const Value> a, size_t i) {
    std::vector<int> r;
    if (hasArg(a, i))
        for (const double c : cadNumbersAt(a, i)) r.push_back(c >= 0 ? satCast<int>(c) & 0xffffff : -1);
    return r;
}

// step(solids, names, ap242, colours or -1)
Value stepFn(Value, std::span<const Value> a) {
    std::vector<cad::StepPart> p;
    const auto names = cadTextsAt(a, 1);
    const auto colors = colorsAt(a, 3);
    for (const cad::Body* b : cadSolidsAt(a, 0)) {
        const size_t i = p.size();
        p.push_back({i < names.size() ? names[i] : "", b, i < colors.size() ? colors[i] : -1});
    }
    return ev::fromUtf8(cad::writeStep(p, boolAt(a, 2)));
}

std::string bytesText(Value v) {
    if (ev::isString(v)) return ev::toUtf8(v);
    if (const auto t = ev::typedArrayInfo(v)) return {reinterpret_cast<const char*>(t.data), t.byteLength};
    if (const auto b = ev::arrayBufferInfo(v)) return {reinterpret_cast<const char*>(b.data), b.byteLength};
    ev::throwTypeError("bro.cad: bytes (a Uint8Array or an ArrayBuffer) or a string are needed");
}

Value readStepFn(Value, std::span<const Value> a) {
    cad::StepRead r = cad::readStep(bytesText(argAt(a, 0)));
    ObjectBuilder o;
    o.set("parts", hostArrayOf(r.parts.size(), [&](size_t i) -> Value {
        ObjectBuilder p;
        p.set("name", ev::fromUtf8(r.parts[i].name));
        p.set("color", ev::fromDouble(r.parts[i].color));
        p.set("solid", makeCadSolid(std::move(r.parts[i].body)));
        return p.get();
    }));
    // Where they are: each node its parent, its place in it, and which parts are its own.
    o.set("nodes", hostArrayOf(r.nodes.size(), [&](size_t i) -> Value {
        const cad::StepNode& n = r.nodes[i];
        const cad::Motion& m = n.place;
        ObjectBuilder p;
        p.set("name", ev::fromUtf8(n.name));
        p.set("parent", ev::fromDouble(n.parent));
        p.set("place", cadNumbers({m.x.x, m.x.y, m.x.z, m.y.x, m.y.y, m.y.z, m.z.x, m.z.y, m.z.z, m.t.x, m.t.y, m.t.z}));
        p.set("bodies", hostArrayOf(n.bodies.size(), [&](size_t k) -> Value { return ev::fromDouble(static_cast<double>(n.bodies[k])); }));
        return p.get();
    }));
    o.set("warnings", hostArrayOf(r.warnings.size(), [&](size_t i) -> Value { return ev::fromUtf8(r.warnings[i]); }));
    return o.get();
}

// readDxf(contents, gap)
Value readDxfFn(Value, std::span<const Value> a) {
    const cad::DxfRead r = cad::readDxf(bytesText(argAt(a, 0)), numAt(a, 1));
    ObjectBuilder o;
    o.set("sheets", hostArrayOf(r.sheets.size(), [&](size_t i) -> Value {
        ObjectBuilder p;
        p.set("layer", ev::fromUtf8(r.sheets[i].layer));
        p.set("outline", cadNumbers(numbersOf(r.sheets[i].outline)));
        return p.get();
    }));
    o.set("open", hostArrayOf(r.open.size(), [&](size_t i) -> Value {
        ObjectBuilder p;
        p.set("layer", ev::fromUtf8(r.open[i].layer));
        p.set("points", flat(r.open[i].points));
        return p.get();
    }));
    o.set("warnings", hostArrayOf(r.warnings.size(), [&](size_t i) -> Value { return ev::fromUtf8(r.warnings[i]); }));
    return o.get();
}

// stepTree(solids, names, numbers, ap242, colours or -1): for each name its parent or
// -1, its place (twelve numbers), how many solids are its own, and which.
Value stepTreeFn(Value, std::span<const Value> a) {
    const auto bodies = cadSolidsAt(a, 0);
    const auto names = cadTextsAt(a, 1);
    const auto v = cadNumbersAt(a, 2);
    std::vector<cad::StepNode> nodes;
    size_t at = 0;
    for (const std::string& name : names) {
        if (at + 14 > v.size()) cad::fail("the assembly's numbers end too soon");
        cad::StepNode n;
        n.name = name;
        n.parent = satCast<int>(v[at]);
        const double* m = &v[at + 1];
        n.place.x = {m[0], m[1], m[2]}, n.place.y = {m[3], m[4], m[5]}, n.place.z = {m[6], m[7], m[8]}, n.place.t = {m[9], m[10], m[11]};
        const auto count = satCast<size_t>(v[at + 13]);
        at += 14;
        if (count > v.size() - at) cad::fail("the assembly's numbers end too soon");
        for (size_t k = 0; k < count; ++k) n.bodies.push_back(satCast<size_t>(v[at + k]));
        at += count;
        nodes.push_back(std::move(n));
    }
    return ev::fromUtf8(cad::writeStepTree(nodes, bodies, boolAt(a, 3), colorsAt(a, 4)));
}

Value readFileFn(Value, std::span<const Value> a) {
    std::string err;
    const auto src = office::fileSource(readableAssetPath(cadTextAt(a, 0)), err);
    if (!src) cad::fail("there is no file '" + cadTextAt(a, 0) + "'");
    if (src->size() > (1ull << 30)) cad::fail("the file is larger than 1 GB");
    std::vector<uint8_t> b(static_cast<size_t>(src->size()));
    if (!b.empty() && !src->read(0, b.data(), b.size())) cad::fail("the file could not be read");
    return makeUint8Array(b);
}

Value writeFileFn(Value, std::span<const Value> a) {
    const std::string path = util::resolveAssetWritePath(cadTextAt(a, 0));
    requirePathAccess(path, true);
    const std::string b = bytesText(argAt(a, 1));
    std::string err;
    const auto sink = office::fileSink(path, err);
    if (!sink || !sink->write(reinterpret_cast<const uint8_t*>(b.data()), b.size()) || !sink->close())
        cad::fail("'" + cadTextAt(a, 0) + "' could not be written" + (err.empty() ? "" : ": " + err));
    return ev::undefined();
}

// project(solid, frame, hidden, smooth)
Value projectFn(Value, std::span<const Value> a) {
    const auto s = cad::project(cadSolidAt(a, 0).b, cadFrameAt(a, 1), boolAt(a, 2), boolAt(a, 3));
    return hostArrayOf(s.size(), [&](size_t i) -> Value {
        ObjectBuilder o;
        o.set("kind", ev::fromUtf8(s[i].kind == cad::Stroke::Sharp ? "edge" : s[i].kind == cad::Stroke::Smooth ? "smooth" : "outline"));
        o.set("hidden", ev::fromBool(s[i].hidden));
        o.set("edge", ev::fromDouble(s[i].edge));
        o.set("points", flat(s[i].pts));
        if (s[i].round) {
            o.set("center", hostArrayOf(2, [&](size_t k) -> Value { return ev::fromDouble(k ? s[i].c.y : s[i].c.x); }));
            o.set("radius", ev::fromDouble(s[i].r));
        }
        return o.get();
    });
}

// slice(solid, options): numbers and booleans by the names of docs/cad-api.js.
Value sliceFn(Value, std::span<const Value> a) {
    cad::SliceOptions o;
    const Value v = argAt(a, 1);
    const auto num = [&](const char* name, double& to) {
        const Value x = ev::isObject(v) ? ev::getProperty(v, name) : ev::undefined();
        if (ev::isNumber(x) && std::isfinite(ev::toDouble(x))) to = ev::toDouble(x);
    };
    const auto whole = [&](const char* name, int& to) {
        double d = to;
        num(name, d);
        to = satCast<int>(d);
    };
    num("layer", o.layer), num("width", o.width), num("nozzle", o.nozzle), num("filament", o.filament), num("infill", o.infill);
    whole("walls", o.walls), whole("top", o.top), whole("bottom", o.bottom), whole("skirt", o.skirt), whole("fan", o.fan);
    double angle = o.supportAngle * 180 / cad::kPi;
    num("supportAngle", angle);
    o.supportAngle = std::clamp(angle, 0.0, 85.0) * cad::kPi / 180;
    num("supportGap", o.supportGap), num("hot", o.hot), num("bed", o.bed), num("speed", o.speed), num("wallSpeed", o.wallSpeed), num("firstSpeed", o.firstSpeed);
    num("brim", o.brim), num("bridgeSpeed", o.bridgeSpeed), num("travel", o.travel), num("retract", o.retract), num("retractSpeed", o.retractSpeed);
    num("bedX", o.bedX), num("bedY", o.bedY), num("height", o.height);
    o.x = o.bedX / 2, o.y = o.bedY / 2;
    num("x", o.x), num("y", o.y);
    if (ev::isObject(v)) {
        o.supports = ev::toBool(ev::getProperty(v, "supports"));
        if (const Value p = ev::getProperty(v, "pattern"); ev::isString(p)) {
            static const char* const names[] = {"lines", "grid", "triangles", "honeycomb", "gyroid", "concentric"};
            const std::string want = ev::toUtf8(p);
            const auto* at = std::find(std::begin(names), std::end(names), want);
            if (at == std::end(names)) cad::fail("slice: '" + want + "' is not a pattern: lines, grid, triangles, honeycomb, gyroid, concentric");
            o.pattern = static_cast<cad::Pattern>(at - std::begin(names));
        }
    }
    const cad::Sliced s = cad::slice(cadSolidAt(a, 0).b, o);
    ObjectBuilder r;
    r.set("gcode", ev::fromUtf8(s.gcode));
    r.set("layers", ev::fromDouble(s.stats.layers));
    r.set("seconds", ev::fromDouble(s.stats.seconds));
    r.set("filament", ev::fromDouble(s.stats.filament));
    r.set("volume", ev::fromDouble(s.stats.volume));
    r.set("warnings", hostArrayOf(s.stats.warnings.size(), [&](size_t i) -> Value { return ev::fromUtf8(s.stats.warnings[i]); }));
    // All beads in arrays: where each begins, its layer and kind.
    std::vector<double> xy;
    std::vector<uint32_t> starts{0}, layer, kind;
    for (const cad::Path& p : s.paths) {
        for (const V2& q : p.pts) xy.push_back(q.x), xy.push_back(q.y);
        if (p.closed) xy.push_back(p.pts[0].x), xy.push_back(p.pts[0].y);
        starts.push_back(static_cast<uint32_t>(xy.size() / 2));
        layer.push_back(static_cast<uint32_t>(p.layer));
        kind.push_back(static_cast<uint32_t>(p.bead));
    }
    r.set("xy", cadNumbers(xy));
    r.set("starts", makeUint32Array(starts));
    r.set("layerOf", makeUint32Array(layer));
    r.set("kindOf", makeUint32Array(kind));
    return r.get();
}

}  // namespace

void installCadFiles(ObjectBuilder& b) {
    b.def("solve", 3, solveFn);
    b.def("outline", 2, outlineFn);
    b.def("cut", 2, cutFn);
    b.def("svgPath", 2, svgPathFn);
    b.def("dxf", 3, dxfFn);
    b.def("stl", 3, stlFn);
    b.def("obj", 3, objFn);
    b.def("model3mf", 4, modelFn);
    b.def("step", 3, stepFn);
    b.def("stepTree", 4, stepTreeFn);
    b.def("readStep", 1, readStepFn);
    b.def("readDxf", 2, readDxfFn);
    b.def("readFile", 1, readFileFn);
    b.def("writeFile", 2, writeFileFn);
    b.def("project", 4, projectFn);
    b.def("slice", 2, sliceFn);
}

}  // namespace bro::bronze_host
