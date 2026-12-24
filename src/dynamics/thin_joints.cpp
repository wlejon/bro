// How a body that is on joints resists what ropes and cloths do to it (thin_solve.h): not by itself,
// but with all it is jointed to. A boom's tip gives by the boom's turning on its hinge alone, a hook
// welded to a ceiling not at all. Taken as free, each would be thrown about by any load heavier than
// itself: here it would go with the load, and in the world's own step the joint would have it back.
#include "thin_solve.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace bro::dynamics {

using namespace thin_detail;

namespace {

constexpr double kFixed = 1e6;        // times a body's own: what does not move at all
constexpr std::size_t kChain = 32;    // bodies, at most, that are looked at
constexpr float kAtLimit = 0.005f;    // m or radians: so near its limit, a joint is on it
constexpr double kHolds = 0.9;        // of the most a motor can: one that does less holds its joint still

using Row = std::array<double, 6>;    // going, then turning

Row row(D3 go, D3 turn) { return {go.x, go.y, go.z, turn.x, turn.y, turn.z}; }

Row times(const Six& s, const Row& v) {
    Row o{};
    for (std::size_t i = 0; i < 6; i++) for (std::size_t j = 0; j < 6; j++) o[i] += s.a[i][j] * v[j];
    return o;
}

Six times(const Six& s, const Six& t) {
    Six o;
    for (std::size_t i = 0; i < 6; i++) for (std::size_t j = 0; j < 6; j++) for (std::size_t k = 0; k < 6; k++) o.a[i][j] += s.a[i][k] * t.a[k][j];
    return o;
}

D3 centreOf(b3BodyId id) {
    const b3Pos c = b3Body_GetWorldCenter(id);
    return {c.x, c.y, c.z};
}

struct Chain {
    const std::vector<world_detail::BodyRec>& bodies;
    const std::vector<world_detail::JointRec>& joints;
    double mass, turns;               // of the body it is about
    std::vector<std::uint32_t> seen;
    std::vector<std::pair<std::uint32_t, Six>> others;   // how each goes as the first one does

    // The ways the joint lets its bodies go to each other, as they move the centre `c`.
    static std::vector<Row> freedoms(const world_detail::JointRec& j, D3 c) {
        const b3BodyId b = b3Joint_GetBodyB(j.id);
        const b3Transform f = b3Joint_GetLocalFrameB(j.id);
        const b3Quat q = b3MulQuat(b3Body_GetRotation(b), f.q);
        const b3Pos p = b3Body_GetWorldPoint(b, f.p);
        const D3 arm = c - D3{p.x, p.y, p.z};
        const auto axis = [&](b3Vec3 e) { return of(b3RotateVector(q, e)); };
        const auto turning = [&](D3 n) { return row(cross(n, arm), n); };
        const auto moves = [](bool on, float does, float most) { return !on || !(std::abs(does) < kHolds * most); };
        // (On its limit it is taken as still both ways: were it to go back from there, it is off it a step later.)
        const auto stopped = [](bool on, float is, float low, float high) { return on && (is < low + kAtLimit || is > high - kAtLimit); };
        switch (j.kind) {
            case JointKind::Hinge:
                if (stopped(b3RevoluteJoint_IsLimitEnabled(j.id), b3RevoluteJoint_GetAngle(j.id), b3RevoluteJoint_GetLowerLimit(j.id), b3RevoluteJoint_GetUpperLimit(j.id))) return {};
                if (!moves(b3RevoluteJoint_IsMotorEnabled(j.id), b3RevoluteJoint_GetMotorTorque(j.id), b3RevoluteJoint_GetMaxMotorTorque(j.id))) return {};
                return {turning(axis({0, 0, 1}))};
            case JointKind::Ball:
                return {turning({1, 0, 0}), turning({0, 1, 0}), turning({0, 0, 1})};
            case JointKind::Slider:
                if (stopped(b3PrismaticJoint_IsLimitEnabled(j.id), b3PrismaticJoint_GetTranslation(j.id), b3PrismaticJoint_GetLowerLimit(j.id), b3PrismaticJoint_GetUpperLimit(j.id))) return {};
                if (!moves(b3PrismaticJoint_IsMotorEnabled(j.id), b3PrismaticJoint_GetMotorForce(j.id), b3PrismaticJoint_GetMaxMotorForce(j.id))) return {};
                return {row(axis({1, 0, 0}), {})};
            case JointKind::Wheel:
                return {turning(axis({0, 0, 1})), row(axis({1, 0, 0}), {})};
            default:
                return {};
        }
    }

    // `s` less what goes free along `ways`, and `goes` the way it then does.
    static void loosen(Six& s, Six& goes, const std::vector<Row>& ways) {
        Six kept;
        for (std::size_t e = 0; e < 6; e++) kept.a[e][e] = 1;
        for (std::size_t k = 0; k < ways.size(); k++) {
            // (One at a time: what the first leaves is what the next is taken from.)
            const Row by = times(s, ways[k]);
            double all = 0, most = 0;
            for (std::size_t i = 0; i < 6; i++) all += by[i] * ways[k][i], most = std::max(most, std::abs(by[i] * ways[k][i]));
            if (!(all > 1e-12 * most) || !(all > 0)) continue;
            for (std::size_t i = 0; i < 6; i++) for (std::size_t j = 0; j < 6; j++) s.a[i][j] -= by[i] * by[j] / all;
            Six p;
            for (std::size_t i = 0; i < 6; i++) for (std::size_t j = 0; j < 6; j++) p.a[i][j] = (i == j ? 1.0 : 0.0) - ways[k][i] * by[j] / all;
            kept = times(kept, p);
        }
        goes = times(kept, goes);
    }

    // How the body resists about its own centre, with all it is jointed to but by `from`.
    Six about(std::uint32_t slot, std::uint32_t from) {
        Six s;
        const world_detail::BodyRec& r = bodies[slot];
        const float m = b3Body_GetMass(r.id);
        if (b3Body_GetType(r.id) != b3_dynamicBody || !(m > 0)) {
            for (std::size_t i = 0; i < 3; i++) s.a[i][i] = kFixed * mass, s.a[3 + i][3 + i] = kFixed * turns;
            return s;
        }
        seen.push_back(slot);
        const b3Matrix3 i = b3Body_GetWorldInverseRotationalInertia(r.id);
        const S3 whole = S3{i.cx.x, i.cy.x, i.cz.x, i.cy.y, i.cz.y, i.cz.z}.inverse();
        for (std::size_t e = 0; e < 3; e++) s.a[e][e] = static_cast<double>(m);
        if (std::isfinite(whole.xx) && std::isfinite(whole.yy) && std::isfinite(whole.zz)) {
            const double v[3][3] = {{whole.xx, whole.xy, whole.xz}, {whole.xy, whole.yy, whole.yz}, {whole.xz, whole.yz, whole.zz}};
            for (std::size_t a = 0; a < 3; a++) for (std::size_t b = 0; b < 3; b++) s.a[3 + a][3 + b] = v[a][b];
        } else {
            for (std::size_t e = 3; e < 6; e++) s.a[e][e] = kFixed * turns;
        }
        const D3 centre = centreOf(r.id);
        for (const std::uint32_t at : r.joints) {
            const world_detail::JointRec& j = joints[at];
            if (at == from || !holds(j)) continue;
            const std::uint32_t other = j.a == slot ? j.b : j.a;
            if (seen.size() >= kChain || std::find(seen.begin(), seen.end(), other) != seen.end()) continue;
            const b3BodyId its = B3_ID_EQUALS(b3Joint_GetBodyA(j.id), r.id) ? b3Joint_GetBodyB(j.id) : b3Joint_GetBodyA(j.id);
            const bool known = other < bodies.size() && bodies[other].alive;
            Six more;
            const std::size_t before = others.size();
            if (known) more = about(other, at);
            else for (std::size_t e = 0; e < 3; e++) more.a[e][e] = kFixed * mass, more.a[3 + e][3 + e] = kFixed * turns;
            const D3 c = known ? centreOf(its) : centre;
            Six goes;
            // As this body feels it, whose turning carries that centre round.
            const D3 arm = c - centre;
            const D3 e[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
            Row go[6];
            for (std::size_t k = 0; k < 3; k++) go[k] = row(e[k], {}), go[3 + k] = row(cross(e[k], arm), e[k]);
            for (std::size_t a = 0; a < 6; a++) for (std::size_t k = 0; k < 6; k++) goes.a[k][a] = go[a][k];
            loosen(more, goes, freedoms(j, c));
            // (Those come with it that it brought, by what it does itself.)
            for (std::size_t k = before; k < others.size(); k++) others[k].second = times(others[k].second, goes);
            if (known && b3Body_GetType(its) == b3_dynamicBody) others.emplace_back(other, goes);
            for (std::size_t a = 0; a < 6; a++) {
                const Row by = times(more, go[a]);
                for (std::size_t b = 0; b < 6; b++) for (std::size_t k = 0; k < 6; k++) s.a[b][a] += go[b][k] * by[k];
            }
        }
        return s;
    }

    static bool holds(const world_detail::JointRec& j) {
        return j.alive && b3Joint_IsValid(j.id) && j.kind != JointKind::Distance && j.kind != JointKind::Filter;
    }
};

}  // namespace

Six Six::inverse() const {
    double m[6][12] = {};
    for (std::size_t i = 0; i < 6; i++) {
        for (std::size_t j = 0; j < 6; j++) m[i][j] = a[i][j];
        m[i][6 + i] = 1;
    }
    for (std::size_t i = 0; i < 6; i++) {   // (it is symmetric and more than 0 every way: no pivot need be looked for)
        const double by = 1 / m[i][i];
        for (std::size_t c = i; c < 12; c++) m[i][c] *= by;
        for (std::size_t j = 0; j < 6; j++) {
            if (j == i) continue;
            const double u = m[j][i];
            for (std::size_t c = i; c < 12; c++) m[j][c] -= u * m[i][c];
        }
    }
    Six o;
    for (std::size_t i = 0; i < 6; i++) for (std::size_t j = 0; j < 6; j++) o.a[i][j] = (m[i][6 + j] + m[j][6 + i]) / 2;
    return o;
}

void ThinSolve::onJoints(Body& b, const world_detail::BodyRec& r) const {
    if (std::none_of(r.joints.begin(), r.joints.end(), [&](std::uint32_t j) { return Chain::holds(w.joints[j]); })) return;
    const double turns = std::max({b.inertia.xx, b.inertia.yy, b.inertia.zz, b.mass * b.size * b.size});
    Chain chain{w.bodies, w.joints, b.mass, turns, {}, {}};
    b.whole = chain.about(b.slot, 0xffffffffu);
    b.others = std::move(chain.others);
    b.gives = b.whole.inverse();
    b.jointed = true;
}

// A body gone so far and turned about its centre, and its speeds.
void ThinSolve::place(std::uint32_t slot, D3 center, D3 go, D3 turn, D3 vel, D3 spin) const {
    world_detail::BodyRec& r = w.bodies[slot];
    const b3WorldTransform was = b3Body_GetTransform(r.id);
    const D3 arm = D3{was.p.x, was.p.y, was.p.z} - center, to = center + go + arm + turnedBy(turn, arm);
    b3Matrix3 axes = b3MakeMatrixFromQuat(was.q);
    for (b3Vec3* c : {&axes.cx, &axes.cy, &axes.cz}) *c = toB3(of(*c) + turnedBy(turn, of(*c)));
    b3Body_SetAwake(r.id, true);
    b3Body_SetLinearVelocity(r.id, toB3(vel));
    b3Body_SetAngularVelocity(r.id, toB3(spin));
    b3Body_SetTransform(r.id, b3Pos{to.x, to.y, to.z}, b3NormalizeQuat(b3MakeQuatFromMatrix(&axes)));
    const b3WorldTransform end = b3Body_GetTransform(r.id);
    r.currPose.p[0] = end.p.x; r.currPose.p[1] = end.p.y; r.currPose.p[2] = end.p.z;
    r.currPose.q[0] = end.q.v.x; r.currPose.q[1] = end.q.v.y; r.currPose.q[2] = end.q.v.z; r.currPose.q[3] = end.q.s;
    world_detail::put(r.linVel, b3Body_GetLinearVelocity(r.id));
    world_detail::put(r.angVel, b3Body_GetAngularVelocity(r.id));
}

// What was done to each body in its step, done to those it is jointed to as well: else the joint would have to
// pull them after it, and it back.
void ThinSolve::takeAlong(std::vector<std::uint32_t>& shifted) const {
    for (const Body& b : bodies)
        for (const auto& [slot, goes] : b.others) {
            D3 go, turn, vel, spin;
            goes.of(b.off, b.turn, go, turn);
            goes.of(b.dvel, b.dspin, vel, spin);
            if (dot(vel, vel) + dot(spin, spin) == 0) continue;
            const b3BodyId id = w.bodies[slot].id;
            place(slot, centreOf(id), go, turn, of(b3Body_GetLinearVelocity(id)) + vel, of(b3Body_GetAngularVelocity(id)) + spin);
            shifted.push_back(slot);
        }
}

}  // namespace bro::dynamics
