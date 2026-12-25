// Faces put on other surfaces while all else stays joined as it was: offsets,
// hollows and drafts.

#include "cad/blend.h"

namespace bro::cad {

Body resurface(const Body& b, const std::vector<SurfacePtr>& on, const std::string& what) {
    if (!b.exact) fail(what + ": the part is not exact (" + b.why + ")");
    Body r = b;
    for (size_t i = 0; i < on.size(); ++i) r.faces[i].s = on[i];
    // A spline laid at a distance from another is a little off.
    for (const SurfacePtr& s : on)
        if (s->n) r.tol = std::max(r.tol, 4 * s->n->off);
    const double most = std::max(r.tol, 1e-9 * b.scale());
    const auto around = b.facesOfVertex();
    for (size_t v = 0; v < b.x.size(); ++v) {
        std::vector<const Surface*> s;
        bool changed = false;
        for (const uint32_t f : around[v]) {
            changed = changed || on[f] != b.faces[f].s;
            if (std::none_of(s.begin(), s.end(), [&](const Surface* o) { return o == on[f].get() || same(*o, *on[f]) != 0; })) s.push_back(on[f].get());
        }
        if (!changed) continue;
        V3 x = b.x[v];
        double off = kInf;
        if (s.size() > 1 && std::any_of(s.begin(), s.end(), [](const Surface* o) { return o->kind == SurfaceKind::Nurbs; })) off = settle(s, x, kTouchCut);
        if (!(off <= most)) x = b.x[v], off = settle(s, x);
        if (!(off <= most)) fail(what + ": at a corner the faces no longer meet; the part would need a face more or less there");
        r.x[v] = x;
        r.p[v] = x;
    }
    // Nothing may have turned over: neither an edge nor a triangle.
    for (const Edge& e : b.edges)
        for (size_t i = 0; i + 1 < e.verts.size(); ++i) {
            const uint32_t u = e.verts[i], v = e.verts[i + 1];
            if (dot(r.x[v] - r.x[u], b.x[v] - b.x[u]) <= 0) fail(what + ": a face or an edge would vanish; take a smaller amount");
        }
    for (size_t t = 0; t < r.tri.size(); ++t) {
        const auto& v = r.tri[t];
        const V3 c = cross(r.x[v[1]] - r.x[v[0]], r.x[v[2]] - r.x[v[0]]);
        if (len(c) > 1e-10 && dot(c, r.faces[r.of[t]].out((r.x[v[0]] + r.x[v[1]] + r.x[v[2]]) * (1.0 / 3))) < 0) fail(what + ": a face would fold over; take a smaller amount");
    }
    requireSolid(r, what);
    finish(r);
    return r;
}

Body offsetFaces(const Body& b, const std::vector<double>& by, const std::string& what) {
    std::vector<SurfacePtr> on;
    for (size_t i = 0; i < b.faces.size(); ++i) {
        const Face& f = b.faces[i];
        on.push_back(by[i] == 0 ? f.s : std::make_shared<const Surface>(f.s->offset(f.sense * by[i])));
    }
    return resurface(b, on, what);
}

Body shell(const Body& b, const std::vector<double>& thick, const std::vector<int>& open, bool outward) {
    std::vector<char> gone(b.faces.size(), 0);
    double most = 0;
    for (const double t : thick) {
        if (!(t > kTol)) fail("shell: a wall needs a thickness");
        most = std::max(most, t);
    }
    for (const int f : open) {
        if (f < 0 || static_cast<size_t>(f) >= gone.size()) fail("shell: there is no face " + std::to_string(f));
        gone[static_cast<size_t>(f)] = 1;
    }
    std::vector<double> in(b.faces.size()), out(b.faces.size());
    for (size_t i = 0; i < in.size(); ++i) {
        in[i] = gone[i] ? most : outward ? 0 : -thick[i];
        out[i] = gone[i] || !outward ? 0 : thick[i];
    }
    Body hollow = offsetFaces(b, in, "shell");
    hollow.threads.clear();
    for (Face& f : hollow.faces) {
        for (std::string& t : f.tags) t += ":inside";
        f.tags.push_back(":inside");
    }
    return combine(outward ? offsetFaces(b, out, "shell") : b, hollow, Op::Subtract);
}

Body draft(const Body& b, const std::vector<int>& faces, V3 o, V3 pull, double angle) {
    if (!(std::abs(angle) < 1.2)) fail("draft: the angle is too large");
    pull = norm(pull);
    if (len(pull) < 0.5) fail("draft: the pull has no direction");
    std::vector<SurfacePtr> on;
    for (const Face& f : b.faces) on.push_back(f.s);
    for (const int i : faces) {
        if (i < 0 || static_cast<size_t>(i) >= on.size()) fail("draft: there is no face " + std::to_string(i));
        const Face& f = b.faces[static_cast<size_t>(i)];
        const Surface& s = *f.s;
        if (s.flat()) {
            const V3 n = s.f.z * f.sense, h = cross(n, pull);
            if (len(h) < 1e-6) fail("draft: a face square to the pull has no draft");
            const V3 up = norm(pull - n * dot(n, pull)), p = s.f.o + up * (dot(o - s.f.o, pull) / dot(up, pull));
            on[static_cast<size_t>(i)] = std::make_shared<const Surface>(Surface::plane(p, turned(n, norm(h), angle) * f.sense));
        } else if (s.kind == SurfaceKind::Cylinder && std::abs(dot(s.f.z, pull)) > 1 - 1e-9) {
            const V3 at = s.f.o + s.f.z * (dot(o - s.f.o, pull) / dot(s.f.z, pull));
            on[static_cast<size_t>(i)] = std::make_shared<const Surface>(Surface::cone(at, pull, s.r, -f.sense * angle));
        } else {
            fail(std::string("draft: a ") + s.name() + " face is not tilted here; flat faces are, and cylinders along the pull. Draft before you fillet");
        }
    }
    return resurface(b, on, "draft");
}

}  // namespace bro::cad
