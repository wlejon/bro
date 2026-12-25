// Solids as STEP: advanced faces on the exact surfaces, bounded by the exact curves.

#include "cad/files.h"

#include <map>
#include <numeric>

namespace bro::cad {

namespace {

std::string real(double v) {
    std::string s = numberOf(v);
    const size_t e = s.find('e');
    std::string head = s.substr(0, e);
    if (head.find('.') == std::string::npos) head += '.';
    return e == std::string::npos ? head : head + "E" + s.substr(e + 1);
}

std::string quoted(const std::string& s) {
    std::string r = "'";
    for (const char c : s) {
        if (c == '\'') r += "''";
        else if (c == '\\') r += "\\\\";
        else r += static_cast<unsigned char>(c) >= ' ' && static_cast<unsigned char>(c) < 127 ? c : '_';
    }
    return r + "'";
}

class Writer {
public:
    std::string out;
    int add(const std::string& body) {
        out += "#" + std::to_string(++id_) + "=" + body + ";\n";
        return id_;
    }
    static std::string ref(int i) { return "#" + std::to_string(i); }
    static std::string refs(const std::vector<int>& v) {
        std::string s = "(";
        for (size_t i = 0; i < v.size(); ++i) s += (i ? "," : "") + ref(v[i]);
        return s + ")";
    }
    static std::string triple(V3 p) { return "('',(" + real(p.x) + "," + real(p.y) + "," + real(p.z) + "))"; }
    int point(V3 p) { return add("CARTESIAN_POINT" + triple(p)); }
    int dir(V3 d) { return add("DIRECTION" + triple(d)); }
    int place(V3 o, V3 z, V3 x) {
        const int a = point(o), b = dir(z), c = dir(x);
        return add("AXIS2_PLACEMENT_3D(''," + ref(a) + "," + ref(b) + "," + ref(c) + ")");
    }
    // Knots with how often each is repeated.
    static std::pair<std::string, std::string> knots(const std::vector<double>& k) {
        std::string m = "(", v = "(";
        for (size_t i = 0; i < k.size();) {
            size_t j = i;
            while (j < k.size() && k[j] == k[i]) ++j;
            m += (i ? "," : "") + std::to_string(j - i);
            v += (i ? "," : "") + real(k[i]);
            i = j;
        }
        return {m + ")", v + ")"};
    }
    static bool plainWeights(const std::vector<double>& w) {
        return std::all_of(w.begin(), w.end(), [&](double x) { return std::abs(x - w[0]) < 1e-14; });
    }
    int spline(const NurbsCurve& c) {
        std::vector<int> p;
        for (const V3& q : c.points) p.push_back(point(q));
        const auto [m, k] = knots(c.knots);
        const std::string deg = std::to_string(c.degree);
        if (plainWeights(c.weights)) return add("B_SPLINE_CURVE_WITH_KNOTS(''," + deg + "," + refs(p) + ",.UNSPECIFIED.,.F.,.F.," + m + "," + k + ",.UNSPECIFIED.)");
        std::string w = "(";
        for (size_t i = 0; i < c.weights.size(); ++i) w += (i ? "," : "") + real(c.weights[i]);
        return add("(BOUNDED_CURVE() B_SPLINE_CURVE(" + deg + "," + refs(p) + ",.UNSPECIFIED.,.F.,.F.) B_SPLINE_CURVE_WITH_KNOTS(" + m + "," + k +
                   ",.UNSPECIFIED.) CURVE() GEOMETRIC_REPRESENTATION_ITEM() RATIONAL_B_SPLINE_CURVE(" + w + ")) REPRESENTATION_ITEM(''))");
    }
    int spline(const NurbsSurface& s) {
        std::string p = "(", w = "(";
        for (size_t i = 0; i < s.nu; ++i) {
            p += i ? ",(" : "(";
            w += i ? ",(" : "(";
            for (size_t j = 0; j < s.nv; ++j) {
                p += (j ? "," : "") + ref(point(s.points[i * s.nv + j]));
                w += (j ? "," : "") + real(s.weights[i * s.nv + j]);
            }
            p += ")";
            w += ")";
        }
        const auto [mu, ku] = knots(s.ku);
        const auto [mv, kv] = knots(s.kv);
        const std::string deg = std::to_string(s.du) + "," + std::to_string(s.dv), k = mu + "," + mv + "," + ku + "," + kv;
        if (plainWeights(s.weights)) return add("B_SPLINE_SURFACE_WITH_KNOTS(''," + deg + "," + p + "),.UNSPECIFIED.,.F.,.F.,.F.," + k + ",.UNSPECIFIED.)");
        return add("(BOUNDED_SURFACE() B_SPLINE_SURFACE(" + deg + "," + p + "),.UNSPECIFIED.,.F.,.F.,.F.) B_SPLINE_SURFACE_WITH_KNOTS(" + k +
                   ",.UNSPECIFIED.) GEOMETRIC_REPRESENTATION_ITEM() RATIONAL_B_SPLINE_SURFACE(" + w + ")) REPRESENTATION_ITEM('') SURFACE())");
    }

private:
    int id_ = 0;
};

// The piece of a helix that a face is on, as a spline.
NurbsSurface helixPiece(const Surface& s, const std::vector<V3>& pts) {
    double u0 = kInf, u1 = -kInf, v0 = kInf, v1 = -kInf;
    for (const V3& p : pts) {
        const V2 q = s.uv(p);
        u0 = std::min(u0, q.x), u1 = std::max(u1, q.x), v0 = std::min(v0, q.y), v1 = std::max(v1, q.y);
    }
    const size_t n = std::max<size_t>(4, static_cast<size_t>(std::ceil((u1 - u0) / kStep)) + 1);
    std::vector<double> us;
    std::vector<V3> grid;
    for (size_t i = 0; i < n; ++i) {
        us.push_back(u0 + (u1 - u0) * static_cast<double>(i) / static_cast<double>(n - 1));
        grid.push_back(s.at(us.back(), v0));
        grid.push_back(s.at(us.back(), v1));
    }
    return NurbsSurface::through(grid, n, 2, us, {v0, v1});
}

int surfaceOf(Writer& w, const Surface& s, const std::vector<V3>& pts) {
    const auto at = [&] { return Writer::ref(w.place(s.f.o, s.f.z, s.f.x)); };
    switch (s.kind) {
        case SurfaceKind::Plane: return w.add("PLANE(''," + at() + ")");
        case SurfaceKind::Cylinder: return w.add("CYLINDRICAL_SURFACE(''," + at() + "," + real(s.r) + ")");
        case SurfaceKind::Sphere: return w.add("SPHERICAL_SURFACE(''," + at() + "," + real(s.r) + ")");
        case SurfaceKind::Torus:
            if (s.r2 > s.r) return w.add("DEGENERATE_TOROIDAL_SURFACE(''," + at() + "," + real(s.r) + "," + real(s.r2) + ",.T.)");
            return w.add("TOROIDAL_SURFACE(''," + at() + "," + real(s.r) + "," + real(s.r2) + ")");
        case SurfaceKind::Cone: {
            // Said from where the face is, wider along its axis.
            double low = kInf;
            const V3 z = s.a < 0 ? -s.f.z : s.f.z;
            for (const V3& p : pts) low = std::min(low, dot(p - s.tip(), z));
            low = std::max(low, 0.0);
            return w.add("CONICAL_SURFACE(''," + Writer::ref(w.place(s.tip() + z * low, z, s.f.x)) + "," + real(low * std::tan(std::abs(s.a))) + "," + real(std::abs(s.a)) + ")");
        }
        case SurfaceKind::Helix: return w.spline(helixPiece(s, pts));
        case SurfaceKind::Nurbs: break;
    }
    return w.spline(*s.n);
}

int curveOf(Writer& w, const Edge& e) {
    const Curve& c = e.c;
    switch (c.kind) {
        case CurveKind::Line: {
            const int p = w.point(c.f.o), d = w.dir(c.f.x), v = w.add("VECTOR(''," + Writer::ref(d) + ",1.)");
            return w.add("LINE(''," + Writer::ref(p) + "," + Writer::ref(v) + ")");
        }
        case CurveKind::Circle: return w.add("CIRCLE(''," + Writer::ref(w.place(c.f.o, c.f.z, c.f.x)) + "," + real(c.r) + ")");
        case CurveKind::Ellipse: return w.add("ELLIPSE(''," + Writer::ref(w.place(c.f.o, c.f.z, c.f.x)) + "," + real(c.r) + "," + real(c.r2) + ")");
        case CurveKind::Nurbs: return w.spline(*c.n);
        default: break;
    }
    // Through the exact points of the meeting, close together.
    std::vector<V3> pts;
    const int more = 4;
    for (size_t i = 0; i + 1 < e.ts.size(); ++i)
        for (int k = 0; k < more; ++k) pts.push_back(c.at(e.ts[i] + (e.ts[i + 1] - e.ts[i]) * k / more));
    pts.push_back(c.at(e.ts.back()));
    return w.spline(NurbsCurve::through(pts));
}

// The faces that hang together, each with whether it goes round a hollow.
std::vector<std::pair<std::vector<int>, bool>> shellsOf(const Body& b) {
    std::vector<int> up(b.faces.size());
    std::iota(up.begin(), up.end(), 0);
    const auto root = [&](int i) {
        while (up[static_cast<size_t>(i)] != i) i = up[static_cast<size_t>(i)] = up[static_cast<size_t>(up[static_cast<size_t>(i)])];
        return i;
    };
    for (const Edge& e : b.edges) up[static_cast<size_t>(root(e.f0))] = root(e.f1);
    std::map<int, double> volume;
    for (size_t t = 0; t < b.tri.size(); ++t) volume[root(static_cast<int>(b.of[t]))] += dot(b.p[b.tri[t][0]], cross(b.p[b.tri[t][1]], b.p[b.tri[t][2]]));
    std::vector<std::pair<std::vector<int>, bool>> r;
    for (const auto& [k, v] : volume) {
        std::vector<int> f;
        for (size_t i = 0; i < b.faces.size(); ++i)
            if (root(static_cast<int>(i)) == k) f.push_back(static_cast<int>(i));
        r.emplace_back(std::move(f), v < 0);
    }
    std::stable_sort(r.begin(), r.end(), [](const auto& x, const auto& y) { return x.second < y.second; });
    return r;
}

int solidOf(Writer& w, const Body& b, const std::string& name) {
    std::map<uint32_t, int> corner;
    const auto vertex = [&](uint32_t v) {
        const auto [it, fresh] = corner.try_emplace(v, 0);
        if (fresh) it->second = w.add("VERTEX_POINT(''," + Writer::ref(w.point(b.x[v])) + ")");
        return it->second;
    };
    std::vector<int> edge;
    for (const Edge& e : b.edges) {
        const int c = curveOf(w, e), p = vertex(e.verts.front()), q = vertex(e.verts.back());
        edge.push_back(w.add("EDGE_CURVE(''," + Writer::ref(p) + "," + Writer::ref(q) + "," + Writer::ref(c) + ",.T.)"));
    }
    std::vector<std::vector<uint32_t>> verts(b.faces.size());
    for (size_t t = 0; t < b.tri.size(); ++t)
        for (const uint32_t v : b.tri[t]) verts[b.of[t]].push_back(v);
    const auto shell = [&](const std::vector<int>& faces, bool flip) {
        std::vector<int> made;
        for (const int f : faces) {
            const Face& g = b.faces[static_cast<size_t>(f)];
            std::vector<V3> pts;
            int tip = -1;
            for (const uint32_t v : verts[static_cast<size_t>(f)]) {
                pts.push_back(b.x[v]);
                if (g.s->kind == SurfaceKind::Cone && len(b.x[v] - g.s->tip()) < 1e-6) tip = static_cast<int>(v);
            }
            std::vector<int> bounds;
            for (const auto& loop : b.loops(f)) {
                std::vector<int> o;
                for (const auto& [e, forward] : loop) o.push_back(w.add("ORIENTED_EDGE('',*,*," + Writer::ref(edge[static_cast<size_t>(e)]) + (forward ? ",.T.)" : ",.F.)")));
                bounds.push_back(w.add("FACE_BOUND(''," + Writer::ref(w.add("EDGE_LOOP(''," + Writer::refs(o) + ")")) + (flip ? ",.F.)" : ",.T.)")));
            }
            if (bounds.empty()) tip = static_cast<int>(b.tri[static_cast<size_t>(std::find(b.of.begin(), b.of.end(), static_cast<uint32_t>(f)) - b.of.begin())][0]);
            if (tip >= 0) bounds.push_back(w.add("FACE_BOUND(''," + Writer::ref(w.add("VERTEX_LOOP(''," + Writer::ref(vertex(static_cast<uint32_t>(tip))) + ")")) + ",.T.)"));
            std::string tag;
            for (const std::string& t : g.tags) tag += (tag.empty() ? "" : ";") + t;
            made.push_back(w.add("ADVANCED_FACE(" + quoted(tag) + "," + Writer::refs(bounds) + "," + Writer::ref(surfaceOf(w, *g.s, pts)) + ((g.sense > 0) != flip ? ",.T.)" : ",.F.)")));
        }
        return w.add("CLOSED_SHELL(''," + Writer::refs(made) + ")");
    };
    const auto shells = shellsOf(b);
    if (shells.empty() || shells[0].second) fail("writeStep: a part has no outside");
    const int outer = shell(shells[0].first, false);
    std::vector<int> hollow;
    for (size_t i = 1; i < shells.size(); ++i) hollow.push_back(w.add("ORIENTED_CLOSED_SHELL('',*," + Writer::ref(shell(shells[i].first, true)) + ",.F.)"));
    if (hollow.empty()) return w.add("MANIFOLD_SOLID_BREP(" + quoted(name) + "," + Writer::ref(outer) + ")");
    return w.add("BREP_WITH_VOIDS(" + quoted(name) + "," + Writer::ref(outer) + "," + Writer::refs(hollow) + ")");
}

}  // namespace

std::string writeStep(const std::vector<StepPart>& parts, bool ap242) {
    std::vector<StepNode> nodes;
    std::vector<const Body*> bodies;
    std::vector<int> colors;
    for (const StepPart& p : parts) {
        nodes.push_back({p.name, -1, {}, {bodies.size()}});
        bodies.push_back(p.body);
        colors.push_back(p.color);
    }
    return writeStepTree(nodes, bodies, ap242, colors);
}

std::string writeStepTree(const std::vector<StepNode>& nodes, const std::vector<const Body*>& bodies, bool ap242) { return writeStepTree(nodes, bodies, ap242, {}); }

std::string writeStepTree(const std::vector<StepNode>& nodes, const std::vector<const Body*>& bodies, bool ap242, const std::vector<int>& colors) {
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (nodes[i].parent >= static_cast<int>(i)) fail("writeStep: a node stands before its parent");
        if (!nodes[i].place.valid() || nodes[i].place.mirrored() || std::abs(nodes[i].place.scale() - 1) > 1e-9) fail("writeStep: '" + nodes[i].name + "' is mirrored or scaled where it is put; do that to the solid");
        for (const size_t k : nodes[i].bodies)
            if (k >= bodies.size()) fail("writeStep: there is no solid " + std::to_string(k));
    }
    Writer w;
    const int app = w.add(ap242 ? "APPLICATION_CONTEXT('managed model based 3d engineering')" : "APPLICATION_CONTEXT('core data for automotive mechanical design processes')");
    w.add(std::string("APPLICATION_PROTOCOL_DEFINITION('international standard',") +
          (ap242 ? "'ap242_managed_model_based_3d_engineering',2014," : "'automotive_design',2000,") + Writer::ref(app) + ")");
    const int pc = w.add("PRODUCT_CONTEXT(''," + Writer::ref(app) + ",'mechanical')"), dc = w.add("PRODUCT_DEFINITION_CONTEXT('part definition'," + Writer::ref(app) + ",'design')");
    const int mm = w.add("(LENGTH_UNIT() NAMED_UNIT(*) SI_UNIT(.MILLI.,.METRE.))"), rad = w.add("(NAMED_UNIT(*) PLANE_ANGLE_UNIT() SI_UNIT($,.RADIAN.))"),
              sr = w.add("(NAMED_UNIT(*) SI_UNIT($,.STERADIAN.) SOLID_ANGLE_UNIT())");
    // A rolled fillet's spline is on its neighbours only as nearly as it was laid.
    double off = 1e-5;
    for (const Body* b : bodies) off = std::max(off, b->tol);
    const int near = w.add("UNCERTAINTY_MEASURE_WITH_UNIT(LENGTH_MEASURE(" + real(off) + ")," + Writer::ref(mm) + ",'distance_accuracy_value','')");
    const int space = w.add("(GEOMETRIC_REPRESENTATION_CONTEXT(3) GLOBAL_UNCERTAINTY_ASSIGNED_CONTEXT((" + Writer::ref(near) + ")) GLOBAL_UNIT_ASSIGNED_CONTEXT((" + Writer::ref(mm) + "," +
                            Writer::ref(rad) + "," + Writer::ref(sr) + ")) REPRESENTATION_CONTEXT('',''))");
    struct Product {
        int def = 0, rep = 0, origin = 0;
    };
    std::vector<int> styled;
    const auto colored = [&](int solid, int color) {
        const auto part = [&](int shift) { return real(((color >> shift) & 255) / 255.0); };
        int s = w.add("COLOUR_RGB(''," + part(16) + "," + part(8) + "," + part(0) + ")");
        s = w.add("FILL_AREA_STYLE_COLOUR(''," + Writer::ref(s) + ")");
        s = w.add("FILL_AREA_STYLE(''," + Writer::refs({s}) + ")");
        s = w.add("SURFACE_STYLE_FILL_AREA(" + Writer::ref(s) + ")");
        s = w.add("SURFACE_SIDE_STYLE(''," + Writer::refs({s}) + ")");
        s = w.add("SURFACE_STYLE_USAGE(.BOTH.," + Writer::ref(s) + ")");
        s = w.add("PRESENTATION_STYLE_ASSIGNMENT(" + Writer::refs({s}) + ")");
        return w.add("STYLED_ITEM('color'," + Writer::refs({s}) + "," + Writer::ref(solid) + ")");
    };
    std::map<std::vector<size_t>, Product> known;  // parts, by their solids
    const auto emit = [&](auto&& self, size_t i) -> Product {
        const StepNode& p = nodes[i];
        std::vector<std::pair<size_t, Product>> children;
        for (size_t k = i + 1; k < nodes.size(); ++k)
            if (nodes[k].parent == static_cast<int>(i)) children.emplace_back(k, self(self, k));
        if (children.empty() && !p.bodies.empty())
            if (const auto it = known.find(p.bodies); it != known.end()) return it->second;
        const std::string plain = p.name.empty() ? "part" : p.name, name = quoted(plain);
        for (const size_t k : p.bodies)
            if (!bodies[k]->exact) fail("writeStep: '" + plain + "' is not exact (" + bodies[k]->why + "); write it as STL or 3MF");
        const int product = w.add("PRODUCT(" + name + "," + name + ",''," + "(" + Writer::ref(pc) + "))");
        w.add("PRODUCT_RELATED_PRODUCT_CATEGORY('part',$,(" + Writer::ref(product) + "))");
        const int form = w.add("PRODUCT_DEFINITION_FORMATION('',''," + Writer::ref(product) + ")");
        Product r;
        r.def = w.add("PRODUCT_DEFINITION('design',''," + Writer::ref(form) + "," + Writer::ref(dc) + ")");
        const int shape = w.add("PRODUCT_DEFINITION_SHAPE('',''," + Writer::ref(r.def) + ")");
        r.origin = w.place({}, {0, 0, 1}, {1, 0, 0});
        std::vector<int> items{r.origin}, places;
        for (const size_t k : p.bodies)
            for (const Body& one : lumps(*bodies[k])) {
                items.push_back(solidOf(w, one, plain));
                if (k < colors.size() && colors[k] >= 0) styled.push_back(colored(items.back(), colors[k]));
            }
        for (const auto& [k, child] : children) {
            const Motion& m = nodes[k].place;
            places.push_back(w.place(m.t, m.z, m.x));
            items.push_back(places.back());
        }
        r.rep = w.add((p.bodies.empty() ? "SHAPE_REPRESENTATION(" : "ADVANCED_BREP_SHAPE_REPRESENTATION(") + name + "," + Writer::refs(items) + "," + Writer::ref(space) + ")");
        w.add("SHAPE_DEFINITION_REPRESENTATION(" + Writer::ref(shape) + "," + Writer::ref(r.rep) + ")");
        for (size_t c = 0; c < children.size(); ++c) {
            const Product& child = children[c].second;
            const std::string said = quoted(nodes[children[c].first].name);
            const int use = w.add("NEXT_ASSEMBLY_USAGE_OCCURRENCE('" + std::to_string(children[c].first) + "'," + said + ",''," + Writer::ref(r.def) + "," + Writer::ref(child.def) + ",$)");
            const int used = w.add("PRODUCT_DEFINITION_SHAPE('',''," + Writer::ref(use) + ")");
            const int by = w.add("ITEM_DEFINED_TRANSFORMATION('',''," + Writer::ref(child.origin) + "," + Writer::ref(places[c]) + ")");
            const int put = w.add("(REPRESENTATION_RELATIONSHIP('',''," + Writer::ref(child.rep) + "," + Writer::ref(r.rep) + ") REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION(" + Writer::ref(by) +
                                  ") SHAPE_REPRESENTATION_RELATIONSHIP())");
            w.add("CONTEXT_DEPENDENT_SHAPE_REPRESENTATION(" + Writer::ref(put) + "," + Writer::ref(used) + ")");
        }
        if (children.empty() && !p.bodies.empty()) known.emplace(p.bodies, r);
        return r;
    };
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].parent < 0) emit(emit, i);
    if (!styled.empty()) w.add("MECHANICAL_DESIGN_GEOMETRIC_PRESENTATION_REPRESENTATION(''," + Writer::refs(styled) + "," + Writer::ref(space) + ")");
    return std::string("ISO-10303-21;\nHEADER;\nFILE_DESCRIPTION(('bro.cad solids'),'2;1');\nFILE_NAME('','',(''),(''),'bro.cad','bro','');\nFILE_SCHEMA(('") +
           (ap242 ? "AP242_MANAGED_MODEL_BASED_3D_ENGINEERING_MIM_LF { 1 0 10303 442 1 1 4 }" : "AUTOMOTIVE_DESIGN { 1 0 10303 214 1 1 1 1 }") + "'));\nENDSEC;\nDATA;\n" + w.out +
           "ENDSEC;\nEND-ISO-10303-21;\n";
}

}  // namespace bro::cad
