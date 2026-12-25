// bro.cad: what makes a solid, from outlines or from other solids.

#include "bronze_host/host_values.h"
#include "bronze_host/native_cad.h"
#include "cad/blend.h"

#include <cmath>

namespace bro::bronze_host {

using cad::Body;
using cad::V3;

namespace {

V3 v3(const std::vector<double>& v, size_t i) { return {v[i], v[i + 1], v[i + 2]}; }

cad::Profile profileAt(std::span<const Value> a, size_t i) { return cadProfileOf(cadNumbersAt(a, i, 1), cadTextsAt(a, i + 1)); }

// extrude(outline, names, frame, from, to)
Value extrudeFn(Value, std::span<const Value> a) { return makeCadSolid(cad::extrude(profileAt(a, 0), cadFrameAt(a, 2), numAt(a, 3), numAt(a, 4))); }

// revolve(outline, names, frame, [x, y, dx, dy], from, to)
Value revolveFn(Value, std::span<const Value> a) {
    const auto x = cadNumbersAt(a, 3, 4);
    return makeCadSolid(cad::revolve(profileAt(a, 0), cadFrameAt(a, 2), {x[0], x[1]}, {x[2], x[3]}, numAt(a, 4), numAt(a, 5)));
}

// sweep(outline, names, frame, legs): each leg 0, from, to; or 1, from, a point on
// the axis, the axis, the angle.
Value sweepFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 3);
    std::vector<cad::Leg> path;
    for (size_t i = 0; i < v.size();) {
        const bool arc = v[i++] != 0;
        if (i + (arc ? 10 : 6) > v.size()) cad::fail("the path's numbers end too soon");
        path.push_back(arc ? cad::Leg::turn(v3(v, i), v3(v, i + 3), v3(v, i + 6), v[i + 9]) : cad::Leg::line(v3(v, i), v3(v, i + 3)));
        i += arc ? 10 : 6;
    }
    return makeCadSolid(cad::sweep(profileAt(a, 0), cadFrameAt(a, 2), path));
}

Value sweepSplineFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 3, 6);
    std::vector<V3> p;
    for (size_t i = 0; i + 2 < v.size(); i += 3) p.push_back(v3(v, i));
    return makeCadSolid(cad::sweepSpline(profileAt(a, 0), cadFrameAt(a, 2), p));
}

// loft(outlines, names, frames, ruled): arrays with one for each section.
Value loftFn(Value, std::span<const Value> a) {
    std::vector<cad::Section> s;
    const Value all = argAt(a, 0);
    const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(all, "length")));
    for (uint32_t i = 0; i < n; ++i) {
        const Value one[3] = {ev::getElement(all, i), ev::getElement(argAt(a, 1), i), ev::getElement(argAt(a, 2), i)};
        const std::span<const Value> args(one, 3);
        cad::Profile p = profileAt(args, 0);
        if (p.rings.size() != 1) cad::fail("loft: a section is one ring; loft the hollow by itself and subtract it");
        s.push_back({p.rings[0], cadFrameAt(args, 2)});
    }
    return makeCadSolid(cad::loft(std::move(s), boolAt(a, 3)));
}

// fold(thickness, flats, bends), each a list of [outline, names, frame, name], a bend's
// with [inner radius, angle, length] after them.
Value foldFn(Value, std::span<const Value> a) {
    const auto each = [&](size_t i, auto one) {
        const Value all = argAt(a, i);
        const auto n = satCast<uint32_t>(ev::toDouble(ev::getProperty(all, "length")));
        for (uint32_t k = 0; k < n; ++k) {
            const Value q = ev::getElement(all, k);
            const Value v[5] = {ev::getElement(q, 0), ev::getElement(q, 1), ev::getElement(q, 2), ev::getElement(q, 3), ev::getElement(q, 4)};
            one(std::span<const Value>(v, 5));
        }
    };
    std::vector<cad::FoldFlat> flats;
    std::vector<cad::FoldBend> bends;
    each(1, [&](std::span<const Value> v) { flats.push_back({profileAt(v, 0), cadFrameAt(v, 2), cadTextAt(v, 3)}); });
    each(2, [&](std::span<const Value> v) {
        const auto b = cadNumbersAt(v, 4, 3);
        bends.push_back({profileAt(v, 0), cadFrameAt(v, 2), cadTextAt(v, 3), b[0], b[1], b[2]});
    });
    return makeCadSolid(cad::fold(numAt(a, 0), std::move(flats), std::move(bends)));
}

Value boxFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 0, 6);
    return makeCadSolid(cad::box(v3(v, 0), v3(v, 3)));
}
Value ballFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 0, 4);
    if (!(v[3] > cad::kTol)) cad::fail("a sphere needs a radius");
    return makeCadSolid(cad::ball(v3(v, 0), v[3]));
}

// threadCut(frame, [crest radius, root radius, pitch, length, crest flat, root flat,
// left, open at the start, open at the end])
Value threadCutFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 1, 9);
    cad::Cut c;
    c.crest = v[0], c.root = v[1], c.pitch = v[2], c.length = v[3], c.crestFlat = v[4], c.rootFlat = v[5];
    c.left = v[6] != 0, c.openStart = v[7] != 0, c.openEnd = v[8] != 0;
    return makeCadSolid(cad::threadCut(cadFrameAt(a, 0), c));
}

// withThread(solid, name, [origin, axis, major, minor, pitch, length, inside, left])
Value withThreadFn(Value, std::span<const Value> a) {
    Body b = cadSolidAt(a, 0).b;
    const auto v = cadNumbersAt(a, 2, 12);
    cad::Thread t;
    t.name = cadTextAt(a, 1);
    t.o = v3(v, 0);
    t.axis = cad::norm(v3(v, 3));
    t.major = v[6], t.minor = v[7], t.pitch = v[8], t.length = v[9], t.inside = v[10] != 0, t.left = v[11] != 0;
    b.threads.push_back(std::move(t));
    return makeCadSolid(std::move(b));
}

Value combineFn(Value, std::span<const Value> a) {
    const int op = satCast<int>(numAt(a, 2));
    return makeCadSolid(cad::combine(cadSolidAt(a, 0).b, cadSolidAt(a, 1).b, op == 0 ? cad::Op::Add : op == 1 ? cad::Op::Subtract : cad::Op::Intersect));
}
Value uniteFn(Value, std::span<const Value> a) {
    std::vector<Body> all;
    for (const Body* b : cadSolidsAt(a, 0)) all.push_back(*b);
    return makeCadSolid(cad::unite(all));
}
// moved(solid, [x, y, z, t]), where x, y and z go and how far the origin does.
Value movedFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 1, 12);
    cad::Motion m;
    m.x = v3(v, 0), m.y = v3(v, 3), m.z = v3(v, 6), m.t = v3(v, 9);
    const CadSolid& s = cadSolidAt(a, 0);
    return makeCadSolid(cad::moved(s.b, m), s, m);
}
Value lumpsFn(Value, std::span<const Value> a) {
    auto l = cad::lumps(cadSolidAt(a, 0).b);
    return hostArrayOf(l.size(), [&](size_t i) -> Value { return makeCadSolid(std::move(l[i])); });
}
Value taggedFn(Value, std::span<const Value> a) {
    const CadSolid& s = cadSolidAt(a, 0);
    Body b = s.b;
    b.tag(cadTextAt(a, 1));
    return makeCadSolid(std::move(b), s, {});
}

// blend(solid, edges, round, r or width, other width, along what goes on)
Value blendFn(Value, std::span<const Value> a) {
    cad::Blend h;
    h.round = boolAt(a, 2);
    h.r = h.d0 = numAt(a, 3);
    h.d1 = numAt(a, 4);
    h.onward = boolAt(a, 5);
    return makeCadSolid(cad::blend(cadSolidAt(a, 0).b, cadIdsAt(a, 1), h));
}
// shell(solid, thickness for each face, open faces, outward)
Value shellFn(Value, std::span<const Value> a) {
    const Body& b = cadSolidAt(a, 0).b;
    return makeCadSolid(cad::shell(b, cadNumbersAt(a, 1, b.faces.size()), cadIdsAt(a, 2), boolAt(a, 3)));
}
Value offsetFn(Value, std::span<const Value> a) {
    const Body& b = cadSolidAt(a, 0).b;
    return makeCadSolid(cad::offsetFaces(b, cadNumbersAt(a, 1, b.faces.size()), "offsetFaces"));
}
// draft(solid, faces, [a point of the plane, the pull], degrees)
Value draftFn(Value, std::span<const Value> a) {
    const auto v = cadNumbersAt(a, 2, 6);
    return makeCadSolid(cad::draft(cadSolidAt(a, 0).b, cadIdsAt(a, 1), v3(v, 0), v3(v, 3), numAt(a, 3) * cad::kPi / 180));
}

}  // namespace

void installCadMake(ObjectBuilder& b) {
    b.def("extrude", 5, extrudeFn);
    b.def("revolve", 6, revolveFn);
    b.def("sweep", 4, sweepFn);
    b.def("sweepSpline", 4, sweepSplineFn);
    b.def("loft", 4, loftFn);
    b.def("fold", 3, foldFn);
    b.def("box", 1, boxFn);
    b.def("ball", 1, ballFn);
    b.def("threadCut", 2, threadCutFn);
    b.def("withThread", 3, withThreadFn);
    b.def("combine", 3, combineFn);
    b.def("unite", 1, uniteFn);
    b.def("moved", 2, movedFn);
    b.def("lumps", 1, lumpsFn);
    b.def("tagged", 2, taggedFn);
    b.def("blend", 6, blendFn);
    b.def("shell", 4, shellFn);
    b.def("offset", 2, offsetFn);
    b.def("draft", 4, draftFn);
}

}  // namespace bro::bronze_host
