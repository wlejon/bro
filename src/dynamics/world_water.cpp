// What water does to the bodies in it: it presses on what of a body's skin is under it, and drags on it, by
// each part of the skin alone. So what floats, how deep and which way up, how it rolls, how hard it is to
// push and which way it slips easily all come of its shape. And the waves on that water.
#include "world_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace bro::dynamics {

using namespace thin_detail;
using world_detail::BodyRec;

namespace {

constexpr double kPress = 0.8, kSuck = 0.4;   // of half rho v^2: on what faces the water, and behind
constexpr double kLift = 0.8;                 // of half rho v^2, by the slope of a face to the water that runs along it
constexpr double kSkin = 0.004;               // of half rho v^2, along it
constexpr double kMakes = 1.5;                // of the speed of a wave as long as it: what it loses to those it makes as it heaves
constexpr double kGoes = 0.5;                 // of how thick it is: the water that goes with it
constexpr double kStill = 0.01;                // m/s^2: less than this from rest, it may sleep
constexpr double kFine = 3;                   // parts, at least, to the length of a skin
constexpr std::size_t kMostFaces = 4000;

// The same on every machine, which the library's are not.
double sineOf(double a) {
    constexpr double pi = 3.141592653589793;
    a -= 2 * pi * std::round(a / (2 * pi));
    if (a > pi / 2) a = pi - a;
    else if (a < -pi / 2) a = -pi - a;
    double s = 0;
    for (int i = 9; i > 0; i--) s = 1 - s * a * a / ((2.0 * i) * (2.0 * i + 1));
    return a * s;
}
double cosineOf(double a) { return sineOf(a + 1.5707963267948966); }
double fadeOf(double a) {   // e^-a, a >= 0
    if (a > 40) return 0;
    double e = 1;
    a /= 64;
    for (int i = 8; i > 0; i--) e = 1 - e * a / i;
    for (int i = 0; i < 6; i++) e *= e;
    return e;
}

struct Faces {
    std::vector<D3> p;
    std::vector<std::int32_t> t;
    void face(D3 a, D3 b, D3 c) {
        const auto n = static_cast<std::int32_t>(p.size());
        p.insert(p.end(), {a, b, c});
        t.insert(t.end(), {n, n + 1, n + 2});
    }
};

double volumeOf(const std::vector<D3>& p, const std::vector<std::int32_t>& t, std::size_t from, D3 about) {
    double six = 0;
    for (std::size_t i = from; i < t.size(); i += 3) {
        const D3 a = p[static_cast<std::size_t>(t[i])] - about, b = p[static_cast<std::size_t>(t[i + 1])] - about, c = p[static_cast<std::size_t>(t[i + 2])] - about;
        six += dot(a, cross(b, c));
    }
    return six / 6;
}

// A capsule from a to b, or a ball: in flat faces, made as much larger as they cut off.
void round(Faces& to, D3 a, D3 b, double r) {
    constexpr int around = 12, rows = 4;   // rows to each half ball
    const D3 d = b - a;
    const double l = length(d);
    const D3 up = l > 1e-9 ? d * (1 / l) : D3{0, 1, 0};
    D3 x = cross(up, std::abs(up.x) < 0.9 ? D3{1, 0, 0} : D3{0, 0, 1});
    x = x * (1 / length(x));
    const D3 z = cross(x, up);
    const double pi = 3.141592653589793;
    const auto made = [&](double by) {
        Faces f;
        const auto at = [&](int row, int k) {   // from b's end to a's; the two halves' middles are rows and rows + 1
            const bool low = row > rows;
            const double lie = pi / 2 * (low ? row - 1 : row) / rows, turn = 2 * pi * k / around, out = r * by * sineOf(lie);
            return (low ? a : b) + up * (r * by * cosineOf(lie)) + x * (out * cosineOf(turn)) + z * (out * sineOf(turn));
        };
        for (int row = 0; row < 2 * rows + 1; row++) {
            if (row == rows && !(l > 1e-9)) continue;
            for (int k = 0; k < around; k++) {
                const D3 p = at(row, k), q = at(row, k + 1), s = at(row + 1, k), u = at(row + 1, k + 1);
                if (row > 0) f.face(p, q, s);
                if (row < 2 * rows) f.face(q, u, s);
            }
        }
        return f;
    };
    const double wanted = pi * r * r * (4 * r / 3 + l);
    double by = 1;
    Faces f = made(by);
    for (int i = 0; i < 6; i++) {
        by *= 1 + (wanted / std::abs(volumeOf(f.p, f.t, 0, a)) - 1) / 3;
        f = made(by);
    }
    const bool inside = volumeOf(f.p, f.t, 0, a) < 0;
    for (std::size_t i = 0; i < f.p.size(); i += 3) inside ? to.face(f.p[i], f.p[i + 2], f.p[i + 1]) : to.face(f.p[i], f.p[i + 1], f.p[i + 2]);
}

void hull(Faces& to, const b3HullData* h) {
    const b3HullHalfEdge* e = b3GetHullEdges(h);
    const b3Vec3* p = b3GetHullPoints(h);
    const b3HullFace* f = b3GetHullFaces(h);
    for (int i = 0; i < h->faceCount; i++) {
        const int first = f[i].edge;
        for (int at = e[first].next, then = e[at].next; then != first; at = then, then = e[then].next)
            to.face(of(p[e[first].origin]), of(p[e[at].origin]), of(p[e[then].origin]));
    }
}

// Its long edges halved, so that each face is of about one place.
void finer(Faces& f) {
    D3 lo{1e30, 1e30, 1e30}, hi = lo * -1;
    for (D3 p : f.p) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
    }
    const double most = length(hi - lo) / kFine;
    for (std::size_t i = 0; i < f.t.size() && f.t.size() / 3 < kMostFaces;) {
        std::int32_t* t = &f.t[i];
        int k = 0;
        double l[3];
        for (int e = 0; e < 3; e++) l[e] = length(f.p[static_cast<std::size_t>(t[(e + 1) % 3])] - f.p[static_cast<std::size_t>(t[e])]);
        for (int e = 1; e < 3; e++) if (l[e] > l[k]) k = e;
        if (l[k] <= most) { i += 3; continue; }
        const std::int32_t a = t[k], b = t[(k + 1) % 3], c = t[(k + 2) % 3], m = static_cast<std::int32_t>(f.p.size());
        f.p.push_back((f.p[static_cast<std::size_t>(a)] + f.p[static_cast<std::size_t>(b)]) * 0.5);
        t[0] = a; t[1] = m; t[2] = c;
        f.t.insert(f.t.end(), {m, b, c});
    }
}

// Places that are one, once.
WaterSkin skinOf(Faces f) {
    finer(f);
    WaterSkin s;
    std::map<std::array<float, 3>, std::int32_t> known;
    for (std::int32_t i : f.t) {
        const D3 p = f.p[static_cast<std::size_t>(i)];
        const auto [it, fresh] = known.try_emplace({static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)}, static_cast<std::int32_t>(s.p.size()));
        if (fresh) s.p.push_back(p);
        s.t.push_back(it->second);
    }
    for (D3 a : s.p) s.reach = std::max(s.reach, length(a));
    return s;
}

struct Six {
    double a[6][7] = {};
    void add(const double (&w)[6], double by) {
        for (int i = 0; i < 6; i++) for (int j = 0; j < 6; j++) a[i][j] += w[i] * w[j] * by;
    }
    // (Whole and positive, as what weighs and what drags are.)
    void solve(double (&x)[6]) {
        for (int i = 0; i < 6; i++)
            for (int j = i + 1; j < 6; j++) {
                const double u = a[j][i] / a[i][i];
                for (int k = i; k < 7; k++) a[j][k] -= u * a[i][k];
            }
        for (int i = 5; i >= 0; i--) {
            x[i] = a[i][6];
            for (int j = i + 1; j < 6; j++) x[i] -= a[i][j] * x[j];
            x[i] /= a[i][i];
        }
    }
};

struct Given {
    bool any = false, settles = false;   // settles: at the surface, and not yet as the water would have it
    D3 force, torque;
};

// What the water gives a body over a step of `dt`: as much as leaves it, at its end, with the speed at which
// the water gives it that (or what is light would be thrown by its own drag). Of the step's push Box3D's
// `parts` of it move the body by less than all: pressed as it is so much of a step on, `ahead`, it bobs neither
// more nor less for that.
Given giveOf(const Sea& sea, const WaterSkin& skin, b3BodyId id, D3 gravity, double g, double dt, int parts) {
    const double ahead = dt * (parts - 1) / (2.0 * parts);
    Given out;
    const b3Pos c = b3Body_GetWorldCenter(id);
    const D3 at{c.x, c.y, c.z}, v = of(b3Body_GetLinearVelocity(id)), spin = of(b3Body_GetAngularVelocity(id));
    const b3WorldTransform to = b3Body_GetTransform(id);
    if (at.y - skin.reach - length(at - D3{to.p.x, to.p.y, to.p.z}) > sea.highest()) return out;

    struct At { D3 r, flow; double deep = 0, p = 0; };
    thread_local std::vector<At> its;
    its.resize(skin.p.size());
    bool wet = false, dry = false;
    const double rho = sea.water.density;
    for (std::size_t i = 0; i < its.size(); i++) {
        const b3Vec3 turned = b3RotateVector(to.q, toB3(skin.p[i]));
        const D3 x{to.p.x + turned.x, to.p.y + turned.y, to.p.z + turned.z};
        its[i].r = x - at;
        const D3 then = x + (v + cross(spin, its[i].r)) * ahead;
        const Sea::Place s = sea.at(then);
        its[i].deep = s.height - then.y;
        its[i].p = std::max(0.0, rho * g * s.presses);
        its[i].flow = s.flow;
        (its[i].deep > 0 ? wet : dry) = true;
    }
    if (!wet) return out;

    Six m, goes;
    D3 force, torque;
    double area = 0, up = 0;
    const double wide = std::max(1e-3, 0.5 * skin.reach), makes = kMakes * std::sqrt(g * wide) * rho;
    for (std::size_t i = 0; i < skin.t.size(); i += 3) {
        const At* q[3];
        int under = 0;
        for (std::size_t e = 0; e < 3; e++) q[e] = &its[static_cast<std::size_t>(skin.t[i + e])], under += q[e]->deep > 0;
        if (!under) continue;
        // What of it is under water: a triangle, or four corners.
        struct Corner { D3 r; double p; } k[4];
        int n = 0;
        for (int e = 0; e < 3; e++) {
            const At &a = *q[e], &b = *q[(e + 1) % 3];
            if (a.deep > 0) k[n++] = {a.r, a.p};
            if ((a.deep > 0) != (b.deep > 0)) k[n++] = {a.r + (b.r - a.r) * (a.deep / (a.deep - b.deep)), 0};
        }
        D3 whole, middle;
        double size = 0;
        for (int e = 1; e + 1 < n; e++) {
            const D3 twice = cross(k[e].r - k[0].r, k[e + 1].r - k[0].r);
            const double sum = k[0].p + k[e].p + k[e + 1].p, half = 0.5 * length(twice);
            for (int j : {0, e, e + 1}) {
                const D3 f = twice * (-(sum + k[j].p) / 24);
                force += f;
                torque += cross(k[j].r, f);
                up += f.y;
            }
            whole += twice;
            middle += (k[0].r + k[e].r + k[e + 1].r) * (half / 3);
            size += half;
        }
        if (size < 1e-12) continue;
        const D3 un = whole * (1 / std::max(1e-30, length(whole))), r = middle * (1 / size);
        const D3 u = (q[0]->flow + q[1]->flow + q[2]->flow) * (1.0 / 3) - v - cross(spin, r);
        const double by = dot(u, un), fast = length(u), h = 0.5 * rho * size;
        const D3 along = u - un * by;
        const double square = h * (by < 0 ? kPress : kSuck) * std::abs(by), skims = h * kSkin * length(along);
        const double deep = (q[0]->deep + q[1]->deep + q[2]->deep) / 3, heaves = makes * size * fadeOf(std::max(0.0, deep) / wide) * un.y * un.y;
        // A face aslant to what runs along it is pushed across that, not back: a keel, a rudder, a bow that rises.
        const double slope = h * kLift * fast;
        D3 lift = un * (slope * by);
        if (fast > 1e-9) lift = lift - u * (dot(lift, u) / (fast * fast));
        const D3 f = un * (square * by) + along * skims + lift + D3{0, heaves * u.y, 0};
        force += f;
        torque += cross(r, f);
        const D3 turn = cross(r, un), tilt = cross(r, D3{0, 1, 0});
        const double w[6] = {un.x, un.y, un.z, turn.x, turn.y, turn.z};
        m.add(w, dt * (square + slope));
        m.add({0, 1, 0, tilt.x, tilt.y, tilt.z}, dt * (heaves + 0.25 * dt * rho * g * size * std::max(0.0, -un.y)));
        goes.add(w, size);
        area += size;
        // (Its skin's own: small, and the same every way.)
        for (int e = 0; e < 3; e++) m.a[e][e] += dt * skims;
    }
    if (!(area > 0)) return out;
    const double thick = 3 * std::max(0.0, up) / (rho * g * area);
    const double mass = b3Body_GetMass(id);
    const b3Matrix3 i = b3Body_GetWorldInverseRotationalInertia(id);
    const S3 inverse{i.cx.x, i.cy.x, i.cz.x, i.cy.y, i.cz.y, i.cz.z};
    // (What may not turn about an axis is as good as endlessly heavy about it.)
    const double most = 1e9 * mass * (1 + skin.reach * skin.reach);
    const auto over = [&](double v) { return v > 0 ? 1 / v : most; };
    const S3 inertia = inverse.xx > 0 && inverse.yy > 0 && inverse.zz > 0 ? inverse.inverse() : S3{over(inverse.xx), 0, 0, over(inverse.yy), 0, over(inverse.zz)};
    for (int a = 0; a < 6; a++) for (int b = 0; b < 6; b++) m.a[a][b] += goes.a[a][b] * rho * kGoes * thick;
    for (int e = 0; e < 3; e++) m.a[e][e] += mass;
    const double in[3][3] = {{inertia.xx, inertia.xy, inertia.xz}, {inertia.xy, inertia.yy, inertia.yz}, {inertia.xz, inertia.yz, inertia.zz}};
    for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) m.a[3 + a][3 + b] += in[a][b];
    const D3 all = force + gravity * mass;
    const double rhs[6] = {all.x * dt, all.y * dt, all.z * dt, torque.x * dt, torque.y * dt, torque.z * dt};
    for (int a = 0; a < 6; a++) m.a[a][6] = rhs[a];
    double x[6];
    m.solve(x);
    out.force = D3{x[0], x[1], x[2]} * (mass / dt) - gravity * mass;
    out.torque = inertia * D3{x[3], x[4], x[5]} * (1 / dt);
    // (Slow is not still: what bobs is slow at each end of it.)
    const D3 left = out.force * (1 / mass) + gravity, rolls = inverse * out.torque;
    out.settles = dry && length(left) + skin.reach * length(rolls) > kStill;
    out.any = std::isfinite(dot(out.force, out.force) + dot(out.torque, out.torque));
    return out;
}

}  // namespace

double Sea::highest() const {
    double h = water.height;
    for (const Wave& w : waves) h += w.half;
    return h;
}

Sea::Place Sea::at(D3 x) const {
    Place p;
    p.height = water.height;
    p.flow = of(water.flow);
    for (const Wave& w : waves) p.height += w.half * cosineOf(w.k * (w.x * x.x + w.z * x.z) - w.turn);
    const double deep = std::max(0.0, p.height - x.y);
    p.presses = p.height - x.y;
    for (const Wave& w : waves) {
        // It goes down as far as it is long: the water under it rides round, less and less.
        const double a = w.k * (w.x * x.x + w.z * x.z) - w.turn, fade = fadeOf(w.k * deep), c = cosineOf(a), speed = w.half * w.omega * fade;
        p.presses += w.half * c * (fade - 1);
        p.flow += D3{w.x * speed * c, speed * sineOf(a), w.z * speed * c};
    }
    return p;
}

void Sea::set(const World::Water& to, double g) {
    water = to;
    waves.clear();
    constexpr double pi = 3.141592653589793;
    for (const World::Wave& w : to.waves) {
        Wave a;
        a.k = 2 * pi / w.length;
        a.omega = std::sqrt(g * a.k);
        a.half = 0.5 * w.height;
        const double l = std::sqrt(w.toward[0] * w.toward[0] + w.toward[1] * w.toward[1]);
        a.x = w.toward[0] / l;
        a.z = w.toward[1] / l;
        a.phase = w.phase;
        waves.push_back(a);
    }
    turnTo(time);
}

void Sea::turnTo(double t) {
    time = t;
    for (Wave& w : waves) w.turn = w.omega * time - w.phase;
}

void World::setWater(const Water& to) {
    double all = to.height + to.density + to.flow[0] + to.flow[1] + to.flow[2];
    for (const Wave& w : to.waves) {
        all += w.length + w.height + w.toward[0] + w.toward[1] + w.phase;
        if (!(w.length > 0) || !(w.height >= 0) || !(std::abs(w.toward[0]) + std::abs(w.toward[1]) > 0)) return;
    }
    if (!std::isfinite(all) || !(to.density >= 0)) return;
    Impl& s = *impl_;
    s.sea.set(to, std::abs(static_cast<double>(s.baseGravity[1])));
    // (What slept in it, or where it now is, has to find out.)
    for (const BodyRec& r : s.bodies)
        if (r.alive && !r.fixed && b3Body_IsValid(r.id) && b3Body_GetType(r.id) == b3_dynamicBody) b3Body_SetAwake(r.id, true);
}

double World::waterHeight(double x, double z) const {
    const Sea& s = impl_->sea;
    return s.any() ? s.at({x, s.water.height, z}).height : -INFINITY;
}

bool World::setSkin(std::uint32_t body, const float* xyz, std::size_t points, const std::int32_t* indices, std::size_t count) {
    if (!hasBody(body)) return false;
    Impl& s = *impl_;
    if (!count) { s.skins.erase(body); return true; }
    if (count % 3 || !points) return false;
    for (std::size_t i = 0; i < 3 * points; i++) if (!std::isfinite(xyz[i])) return false;
    for (std::size_t i = 0; i < count; i++) if (indices[i] < 0 || static_cast<std::size_t>(indices[i]) >= points) return false;
    // Its rim, if it is open: the edges that one face alone has.
    std::map<std::array<float, 3>, std::int32_t> known;
    Faces f;
    std::vector<std::int32_t> one(points);
    for (std::size_t i = 0; i < points; i++) {
        one[i] = known.try_emplace({xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2]}, static_cast<std::int32_t>(i)).first->second;
        f.p.push_back({xyz[3 * i], xyz[3 * i + 1], xyz[3 * i + 2]});
    }
    std::map<std::pair<std::int32_t, std::int32_t>, int> edges;
    for (std::size_t i = 0; i < count; i += 3) {
        const std::int32_t t[3] = {one[static_cast<std::size_t>(indices[i])], one[static_cast<std::size_t>(indices[i + 1])], one[static_cast<std::size_t>(indices[i + 2])]};
        if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) continue;
        f.t.insert(f.t.end(), {t[0], t[1], t[2]});
        for (int e = 0; e < 3; e++) edges[std::minmax(t[e], t[(e + 1) % 3])]++;
    }
    D3 rim;
    int open = 0;
    for (const auto& [e, n] : edges)
        if (n == 1) rim += f.p[static_cast<std::size_t>(e.first)] + f.p[static_cast<std::size_t>(e.second)], open += 2;
    if (open) rim = rim * (1.0 / open);
    const double volume = volumeOf(f.p, f.t, 0, rim);
    if (!(std::abs(volume) > 1e-12)) return false;
    if (volume < 0) for (std::size_t i = 0; i < f.t.size(); i += 3) std::swap(f.t[i + 1], f.t[i + 2]);
    WaterSkin made = skinOf(std::move(f));
    made.given = true;
    made.body = impl_->bodies[body].id;
    s.skins[body] = std::move(made);
    b3Body_SetAwake(s.bodies[body].id, true);
    return true;
}

const WaterSkin* World::Impl::skinFor(std::uint32_t slot) {
    const BodyRec& r = bodies[slot];
    const int count = b3Body_GetShapeCount(r.id);
    if (const auto it = skins.find(slot); it != skins.end() && B3_ID_EQUALS(it->second.body, r.id) && (it->second.given || it->second.shapes == count)) return &it->second;
    std::vector<b3ShapeId> its(static_cast<std::size_t>(count));
    b3Body_GetShapes(r.id, its.data(), count);
    Faces f;
    for (b3ShapeId id : its) {
        if (b3Shape_IsSensor(id)) continue;
        switch (b3Shape_GetType(id)) {
            case b3_sphereShape: { const b3Sphere b = b3Shape_GetSphere(id); round(f, of(b.center), of(b.center), b.radius); break; }
            case b3_capsuleShape: { const b3Capsule b = b3Shape_GetCapsule(id); round(f, of(b.center1), of(b.center2), b.radius); break; }
            case b3_hullShape: hull(f, b3Shape_GetHull(id)); break;
            default: break;
        }
    }
    WaterSkin s = skinOf(std::move(f));
    s.body = r.id;
    s.shapes = count;
    return &(skins[slot] = std::move(s));
}

void World::Impl::applyWater(const World& self, float dt, int parts) {
    sea.turnTo(simTime);
    if (!sea.any() || !(dt > 0)) return;
    const bool still = sea.still();
    struct One { b3BodyId id; const WaterSkin* skin; D3 gravity; Given given; };
    std::vector<One> in;
    std::vector<std::uint32_t> slots;
    const double top = sea.highest();
    for (std::uint32_t slot = 0; slot < bodies.size(); slot++) {
        const BodyRec& r = bodies[slot];
        if (!r.alive || r.fixed || !b3Body_IsValid(r.id) || b3Body_GetType(r.id) != b3_dynamicBody) continue;
        if (still && !b3Body_IsAwake(r.id)) continue;
        if (!skins.contains(slot) && b3Body_ComputeAABB(r.id).lowerBound.y > top) continue;
        skinFor(slot);
        slots.push_back(slot);
    }
    for (std::uint32_t slot : slots) {
        One o{bodies[slot].id, &skins.at(slot), {}, {}};
        float g[3] = {baseGravity[0], baseGravity[1], baseGravity[2]};
        if (customForcesActive) {
            const b3Pos c = b3Body_GetWorldCenter(o.id);
            const double at[3] = {c.x, c.y, c.z};
            self.sampleGravity(at, g);
        }
        o.gravity = D3{g[0], g[1], g[2]} * b3Body_GetGravityScale(o.id);
        in.push_back(o);
    }
    const double g = std::abs(static_cast<double>(baseGravity[1]));
    const auto one = [&](std::size_t i) { in[i].given = giveOf(sea, *in[i].skin, in[i].id, in[i].gravity, g, dt, std::max(1, parts)); };
    if (in.size() < 8) for (std::size_t i = 0; i < in.size(); i++) one(i);
    else fanout().run(in.size(), one);
    for (const One& o : in) {
        if (!o.given.any) continue;
        if ((!still || (o.given.settles && b3Body_GetContactCapacity(o.id) == 0)) && b3Body_IsSleepEnabled(o.id)) {
            b3Body_EnableSleep(o.id, false);   // (which wakes it)
            afloat.push_back(o.id);
        }
        b3Body_ApplyForceToCenter(o.id, toB3(o.given.force), false);
        b3Body_ApplyTorque(o.id, toB3(o.given.torque), false);
    }
}

}  // namespace bro::dynamics
