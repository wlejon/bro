// Fracture/structure methods for `bro.dynamics`, split from native_dynamics.cpp.

#include "bronze_host/native_dynamics_internal.h"
#include "embed/embed_object_builder.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace ev = bronze::embed;

namespace bro::bronze_host::dynamics_detail {

namespace {

// A structure's description from script ({ frames, members, ties, chunk, ... }); `pre` names
// the call in what it throws.
bro::dynamics::StructureDesc parseStructureDesc(ev::Value o, const std::string& pre) {
    if (ev::isNull(o) || !ev::isObject(o)) {
        ev::throwTypeError(pre + " takes { members, ties }");
    }
    ev::Persistent op(o);
    ev::Value membersV = ev::getProperty(op.get(), "members");
    if (ev::isNull(membersV) || !ev::isObject(membersV)) {
        ev::throwTypeError(pre + " takes { members, ties }");
    }
    ev::Persistent membersP(membersV);
    // Members as rows: a Float32Array of 12 floats each (frame, center xyz, half xyz, mass,
    // sigma, crush, give, anchored), read straight from its memory; else an array of objects.
    const float* rows = nullptr;
    uint32_t n = 0;
    if (ev::isTypedArray(membersV)) {
        auto info = ev::typedArrayInfo(membersV);
        if (!info.data || info.elementKind != ev::elements::Float32 || info.elementCount % 12 != 0) {
            ev::throwTypeError(pre + ": members as rows are a Float32Array of 12 floats each");
        }
        rows = reinterpret_cast<const float*>(info.data);
        n = static_cast<uint32_t>(info.elementCount / 12);
    } else {
        ev::Value memLenV = ev::getProperty(membersP.get(), "length");
        n = ev::isNumber(memLenV) ? static_cast<uint32_t>(std::max(0.0, ev::toDouble(memLenV))) : 0;
    }

    bro::dynamics::StructureDesc d;

    ev::Value framesV = ev::getProperty(op.get(), "frames");
    uint32_t frLen = 0;
    if (!ev::isNull(framesV) && ev::isObject(framesV)) {
        ev::Value flv = ev::getProperty(framesV, "length");
        if (ev::isNumber(flv)) frLen = static_cast<uint32_t>(std::max(0.0, ev::toDouble(flv)));
    }
    if (frLen == 0) {
        bro::dynamics::Pose fp{};
        fp.p[0] = 0; fp.p[1] = 0; fp.p[2] = 0;
        fp.q[0] = 0; fp.q[1] = 0; fp.q[2] = 0; fp.q[3] = 1;
        d.frames.push_back(fp);
    } else {
        ev::Persistent framesP(framesV);
        d.frames.resize(frLen);
        for (uint32_t i = 0; i < frLen; ++i) {
            ev::Value fV = ev::getElement(framesP.get(), i);
            ev::Persistent fP(fV);
            ev::Value posProp = ev::getProperty(fP.get(), "position");
            ev::Value pSrc = ev::toBool(posProp) ? posProp : fP.get();
            d.frames[i].p[0] = 0; d.frames[i].p[1] = 0; d.frames[i].p[2] = 0;
            readVec3(pSrc, d.frames[i].p);
            ev::Value rotProp = ev::getProperty(fP.get(), "rotation");
            if (ev::toBool(rotProp)) {
                readQuat(rotProp, d.frames[i].q);
            } else if (!ev::toBool(posProp)) {
                d.frames[i].q[0] = static_cast<float>(ev::toDouble(ev::getElement(fP.get(), 3)));
                d.frames[i].q[1] = static_cast<float>(ev::toDouble(ev::getElement(fP.get(), 4)));
                d.frames[i].q[2] = static_cast<float>(ev::toDouble(ev::getElement(fP.get(), 5)));
                d.frames[i].q[3] = static_cast<float>(ev::toDouble(ev::getElement(fP.get(), 6)));
            } else {
                d.frames[i].q[0] = 0; d.frames[i].q[1] = 0; d.frames[i].q[2] = 0; d.frames[i].q[3] = 1;
            }
        }
    }

    auto numMember = [](ev::Value m, const char* key, double fallback) -> float {
        ev::Value v = ev::getProperty(m, key);
        return static_cast<float>(ev::isUndefined(v) ? fallback : ev::toDouble(v));
    };

    d.members.resize(n);
    for (uint32_t i = 0; i < n && rows; ++i) {
        const float* r = rows + i * 12;
        bro::dynamics::MemberDesc& m = d.members[i];
        const int32_t frame = static_cast<int32_t>(r[0]);
        if (!(r[4] > 0.0f && r[5] > 0.0f && r[6] > 0.0f)) {
            ev::throwRangeError(pre + ": member " + std::to_string(i) + ": half must be three lengths over 0");
        }
        if (frame < 0 || static_cast<uint32_t>(frame) >= d.frames.size()) {
            ev::throwRangeError(pre + ": member " + std::to_string(i) + ": no frame " + std::to_string(frame));
        }
        for (int k = 0; k < 12; ++k) {
            if (!std::isfinite(r[k])) {
                ev::throwTypeError(pre + ": member " + std::to_string(i) + ": every number must be finite");
            }
        }
        if (!(r[7] > 0.0f)) {
            ev::throwRangeError(pre + ": member " + std::to_string(i) + ": mass must be over 0");
        }
        m.frame = static_cast<std::uint32_t>(frame);
        m.c[0] = r[1]; m.c[1] = r[2]; m.c[2] = r[3];
        m.h[0] = r[4]; m.h[1] = r[5]; m.h[2] = r[6];
        m.mass = r[7]; m.sigma = r[8]; m.crush = r[9]; m.give = r[10];
        m.anchored = r[11] != 0.0f;
    }
    for (uint32_t i = 0; i < n && !rows; ++i) {
        ev::Value mV = ev::getElement(membersP.get(), i);
        if (ev::isNull(mV) || !ev::isObject(mV)) {
            ev::throwRangeError(pre + ": member " + std::to_string(i) + ": half must be three lengths over 0");
        }
        ev::Persistent mP(mV);
        float h[3] = {0, 0, 0};
        if (!readVec3(ev::getProperty(mP.get(), "half"), h) ||
            !(h[0] > 0.0f && h[1] > 0.0f && h[2] > 0.0f)) {
            ev::throwRangeError(pre + ": member " + std::to_string(i) + ": half must be three lengths over 0");
        }
        ev::Value frV = ev::getProperty(mP.get(), "frame");
        const int32_t frame = ev::isUndefined(frV) ? 0 : static_cast<int32_t>(ev::toDouble(frV));
        if (frame < 0 || static_cast<uint32_t>(frame) >= d.frames.size()) {
            ev::throwRangeError(pre + ": member " + std::to_string(i) +
                                ": no frame " + std::to_string(frame));
        }

        bro::dynamics::MemberDesc& m = d.members[i];
        m.frame = static_cast<std::uint32_t>(frame);
        m.c[0] = 0; m.c[1] = 0; m.c[2] = 0;
        readVec3(ev::getProperty(mP.get(), "center"), m.c);
        m.h[0] = h[0]; m.h[1] = h[1]; m.h[2] = h[2];
        m.mass = numMember(mP.get(), "mass", 2400.0 * 8.0 * h[0] * h[1] * h[2]);
        m.sigma = numMember(mP.get(), "sigma", 3e6);
        m.crush = numMember(mP.get(), "crush", 3e7);
        m.give = numMember(mP.get(), "give", 0.02);
        m.anchored = ev::toBool(ev::getProperty(mP.get(), "anchored"));

        const float vals[12] = {
            static_cast<float>(m.frame), m.c[0], m.c[1], m.c[2],
            m.h[0], m.h[1], m.h[2], m.mass, m.sigma, m.crush, m.give,
            m.anchored ? 1.0f : 0.0f
        };
        for (float v : vals) {
            if (!std::isfinite(v)) {
                ev::throwTypeError(pre + ": member " + std::to_string(i) + ": every number must be finite");
            }
        }
        if (!(m.mass > 0.0f)) {
            ev::throwRangeError(pre + ": member " + std::to_string(i) + ": mass must be over 0");
        }
    }

    ev::Value tiesV = ev::getProperty(op.get(), "ties");
    if (ev::isTypedArray(tiesV)) {
        // Ties as pairs: an Int32Array of member indices, two to a tie.
        const std::vector<int32_t> flat = readI32List(tiesV, "ties");
        if (flat.size() % 2 != 0) ev::throwTypeError(pre + ": ties as pairs are an Int32Array, two to a tie");
        d.ties.resize(flat.size() / 2);
        for (std::size_t i = 0; i < d.ties.size(); ++i) {
            const int32_t a = flat[2 * i], b = flat[2 * i + 1];
            if (a < 0 || static_cast<uint32_t>(a) >= n || b < 0 || static_cast<uint32_t>(b) >= n) {
                ev::throwRangeError(pre + ": tie " + std::to_string(i) + " names a member that is not there");
            }
            d.ties[i].a = rawId(a);
            d.ties[i].b = rawId(b);
        }
    } else if (!ev::isNull(tiesV) && ev::isObject(tiesV)) {
        ev::Persistent tiesP(tiesV);
        ev::Value tlV = ev::getProperty(tiesP.get(), "length");
        const uint32_t tl = ev::isNumber(tlV) ? static_cast<uint32_t>(std::max(0.0, ev::toDouble(tlV))) : 0;
        d.ties.resize(tl);
        for (uint32_t i = 0; i < tl; ++i) {
            ev::Value pairV = ev::getElement(tiesP.get(), i);
            ev::Persistent pairP(pairV);
            const int32_t a = static_cast<int32_t>(ev::toDouble(ev::getElement(pairP.get(), 0)));
            const int32_t b = static_cast<int32_t>(ev::toDouble(ev::getElement(pairP.get(), 1)));
            if (a < 0 || static_cast<uint32_t>(a) >= n || b < 0 || static_cast<uint32_t>(b) >= n) {
                ev::throwRangeError(pre + ": tie " + std::to_string(i) + " names a member that is not there");
            }
            d.ties[i].a = rawId(a);
            d.ties[i].b = rawId(b);
        }
    }

    d.chunk = numMember(op.get(), "chunk", 1.2);
    d.safety = numMember(op.get(), "safety", 2.0);
    d.friction = numMember(op.get(), "friction", 0.7);
    d.restitution = numMember(op.get(), "restitution", 0.0);
    d.maxPieces = static_cast<int>(numMember(op.get(), "maxPieces", 0.0));
    if (!(d.chunk > 0.0f)) {
        ev::throwRangeError(pre + ": chunk must be over 0");
    }
    d.layers = parseLayers(op.get());
    d.mask = parseMask(op.get());
    return d;
}

ev::Value cellsArray(const std::vector<bro::dynamics::CellInfo>& cells) {
    std::vector<float> v(cells.size() * 12);
    for (std::size_t i = 0; i < cells.size(); ++i) {
        float* r = v.data() + i * 12;
        r[0] = static_cast<float>(cells[i].member);
        for (int k = 0; k < 3; ++k) r[1 + k] = cells[i].pose.p[k];
        for (int k = 0; k < 4; ++k) r[4 + k] = cells[i].pose.q[k];
        for (int k = 0; k < 3; ++k) r[8 + k] = cells[i].h[k];
        r[11] = cells[i].mass;
    }
    return makeF32Array(v);
}

}  // namespace

std::unique_ptr<HostDynamicsStructure> HostDynamicsWorld::addStructure(ev::Value o) {
    bro::dynamics::World* w = worldOf(worldId);
    std::uint32_t id = bro::dynamics::kWorld;
    if (HostStructurePlan* plan = static_cast<HostStructurePlan*>(g_dynamicsPlanClass.unwrap(o))) {
        const auto p = plan->get();
        if (w) id = w->addStructure(*p);
    } else {
        const bro::dynamics::StructureDesc d = parseStructureDesc(o, "bro.dynamics: addStructure");
        if (w) id = w->addStructure(d);
    }
    return std::make_unique<HostDynamicsStructure>(worldId, static_cast<int32_t>(id));
}

std::unique_ptr<HostStructurePlan> planStructureFn(ev::Value desc, std::optional<ev::Value> options) {
    bro::dynamics::StructureDesc d = parseStructureDesc(desc, "bro.dynamics: planStructure");
    float gravity[3] = {0.0f, -9.81f, 0.0f};
    if (options && ev::isObject(*options)) {
        ev::Persistent oP(*options);
        ev::Value gv = ev::getProperty(oP.get(), "gravity");
        if (!ev::isUndefined(gv)) readVec3(gv, gravity);
    }
    auto out = std::make_unique<HostStructurePlan>();
    const std::array<float, 3> g{gravity[0], gravity[1], gravity[2]};
    // Cut on a thread of its own: the caller goes on, and adopts it once `ready`.
    out->plan = std::async(std::launch::async, [d = std::move(d), g] { return bro::dynamics::planStructure(d, g.data()); })
                    .share();
    return out;
}

std::shared_ptr<const bro::dynamics::StructurePlan> HostStructurePlan::get() { return plan.get(); }

bool HostStructurePlan::readyGet() {
    return plan.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

ev::Value HostStructurePlan::cellsGet() {
    if (!cachedCells) cachedCells = new ev::Persistent(cellsArray(bro::dynamics::planCells(*get())));
    return cachedCells->get();
}

void installStructurePlanClass() {
    using P = HostStructurePlan;
    ev::bindClass<P>(false)
        .nonConstructible()
        .prop<&P::readyGet>("ready")
        .prop<&P::cellsGet>("cells")
        .install();
}

void HostDynamicsStructure::destroy() {
    if (structureId < 0) return;
    if (bro::dynamics::World* w = worldOf(worldId)) w->removeStructure(rawId(structureId));
    structureId = -1;
}

ev::Value HostDynamicsStructure::cellsGet() {
    if (cachedCells) return cachedCells->get();
    bro::dynamics::Structure* s = structureOf(worldId, structureId);
    cachedCells = new ev::Persistent(cellsArray(s ? s->cells() : std::vector<bro::dynamics::CellInfo>{}));
    return cachedCells->get();
}

ev::Value HostDynamicsStructure::state() {
    std::vector<int32_t> v;
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) s->state(v);
    return makeI32Array(v);
}

ev::Value HostDynamicsStructure::moved() {
    std::vector<float> v;
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) {
        const auto& m = s->moved();
        v.resize(m.size() * 8);
        for (std::size_t i = 0; i < m.size(); ++i) {
            float* r = v.data() + i * 8;
            r[0] = static_cast<float>(m[i].cell);
            for (int k = 0; k < 3; ++k) r[1 + k] = m[i].pose.p[k];
            for (int k = 0; k < 4; ++k) r[4 + k] = m[i].pose.q[k];
        }
    }
    return makeF32Array(v);
}

ev::Value HostDynamicsStructure::crushed() {
    std::vector<int32_t> v;
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) {
        for (std::uint32_t c : s->crushed()) v.push_back(static_cast<int32_t>(c));
    }
    return makeI32Array(v);
}

ev::Value HostDynamicsStructure::bared() {
    std::vector<int32_t> v;
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) {
        for (const bro::dynamics::CellFaces& f : s->bared()) {
            v.push_back(static_cast<int32_t>(f.cell));
            v.push_back(static_cast<int32_t>(f.faces));
        }
    }
    return makeI32Array(v);
}

ev::Value HostDynamicsStructure::raycast(ev::Value origin, ev::Value direction,
                                         std::optional<double> maxDistance) {
    ev::Persistent orgP(origin), dirP(direction);
    float ray[6] = {0, 0, 0, 0, 0, 0};
    readVec3(orgP.get(), ray);
    readVec3(dirP.get(), ray + 3);
    bro::dynamics::Structure* s = structureOf(worldId, structureId);
    if (!s) return ev::null();
    const bro::dynamics::RayHit h = s->raycast(ray, ray + 3, static_cast<float>(maxDistance.value_or(1000.0)));
    if (!h.hit) return ev::null();
    ev::ArrayBuilder pt, norm;
    for (int i = 0; i < 3; ++i) {
        pt.push(static_cast<double>(h.point[i]));
        norm.push(static_cast<double>(h.normal[i]));
    }
    ev::ObjectBuilder o;
    o.set("cell", static_cast<double>(static_cast<float>(h.body)));
    o.set("point", pt.build());
    o.set("normal", norm.build());
    o.set("distance", static_cast<double>(h.distance));
    float built[3], bent[3];
    if (s->cell(h.body, built, bent)) {
        ev::ArrayBuilder b, u;
        for (int i = 0; i < 3; ++i) {
            b.push(static_cast<double>(built[i]));
            u.push(static_cast<double>(bent[i]));
        }
        o.set("center", b.build());
        o.set("bent", u.build());
    }
    return o.build();
}

double HostDynamicsStructure::press(ev::Value point, ev::Value force, std::optional<double> dt) {
    ev::Persistent pP(point), fP(force);
    float p[3] = {0, 0, 0}, f[3] = {0, 0, 0};
    readVec3(pP.get(), p);
    readVec3(fP.get(), f);
    bro::dynamics::Structure* s = structureOf(worldId, structureId);
    if (!s) return -1;
    return static_cast<double>(s->press(p, f, static_cast<float>(dt.value_or(1.0 / 60.0))));
}

double HostDynamicsStructure::strike(ev::Value point, ev::Value velocity, double mass, std::optional<double> size,
                                     std::optional<double> widest) {
    ev::Persistent pP(point), vP(velocity);
    float p[3] = {0, 0, 0}, v[3] = {0, 0, 0};
    readVec3(pP.get(), p);
    readVec3(vP.get(), v);
    bro::dynamics::Structure* s = structureOf(worldId, structureId);
    if (!s) return 0;
    return static_cast<double>(s->strike(p, v, static_cast<float>(mass), static_cast<float>(size.value_or(1.0)),
                                         static_cast<float>(widest.value_or(0.0))));
}

ev::Value HostDynamicsStructure::pieces() {
    std::vector<float> v;
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) {
        std::vector<bro::dynamics::PieceInfo> ps;
        s->pieces(ps);
        v.reserve(ps.size() * 4);
        for (const auto& p : ps) {
            v.push_back(static_cast<float>(p.body));
            v.push_back(static_cast<float>(p.cells));
            v.push_back(p.mass);
            v.push_back(p.away);
        }
    }
    return makeF32Array(v);
}

ev::Value HostDynamicsStructure::pieceCells(int32_t body) {
    std::vector<int32_t> v;
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) {
        for (std::uint32_t c : s->pieceCells(rawId(body))) v.push_back(static_cast<int32_t>(c));
    }
    return makeI32Array(v);
}

ev::Value HostDynamicsStructure::dents(std::optional<double> from) {
    std::vector<float> v;
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) {
        std::vector<bro::dynamics::DentInfo> ds;
        s->dents(ds);
        const std::size_t first = static_cast<std::size_t>(std::max(0.0, from.value_or(0.0)));
        for (std::size_t i = first; i < ds.size(); ++i) {
            const auto& d = ds[i];
            v.insert(v.end(), {d.point[0], d.point[1], d.point[2], d.reach, d.dir[0], d.dir[1], d.dir[2], d.depth});
        }
    }
    return makeF32Array(v);
}

bool HostDynamicsStructure::open(int32_t member, ev::Value center, ev::Value half) {
    ev::Persistent cP(center), hP(half);
    float c[3] = {0, 0, 0}, h[3] = {0, 0, 0};
    readVec3(cP.get(), c);
    readVec3(hP.get(), h);
    bro::dynamics::Structure* s = structureOf(worldId, structureId);
    return s && member >= 0 && s->open(static_cast<std::uint32_t>(member), c, h);
}

ev::Value HostDynamicsStructure::openings(std::optional<double> from) {
    std::vector<float> v;
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) {
        std::vector<bro::dynamics::OpeningInfo> os;
        s->openings(os);
        const std::size_t first = static_cast<std::size_t>(std::max(0.0, from.value_or(0.0)));
        for (std::size_t i = first; i < os.size(); ++i) {
            const auto& o = os[i];
            v.insert(v.end(), {static_cast<float>(o.member), o.center[0], o.center[1], o.center[2], o.half[0],
                               o.half[1], o.half[2]});
        }
    }
    return makeF32Array(v);
}

void HostDynamicsStructure::drop(int32_t body) {
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) s->drop(rawId(body));
}

ev::Value HostDynamicsStructure::countsGet() {
    bro::dynamics::StructureCounts c{};
    if (bro::dynamics::Structure* s = structureOf(worldId, structureId)) c = s->counts();
    ev::ObjectBuilder o;
    o.set("cells", static_cast<double>(c.cells));
    o.set("standing", static_cast<double>(c.standing));
    o.set("pieces", static_cast<double>(c.pieces));
    o.set("held", static_cast<double>(c.held));
    o.set("joints", static_cast<double>(c.joints));
    o.set("bent", static_cast<double>(c.bent));
    o.set("deepest", static_cast<double>(c.deepest));
    o.set("dented", static_cast<double>(c.dented));
    o.set("sunk", static_cast<double>(c.sunk));
    o.set("yielding", static_cast<double>(c.yielding));
    o.set("dents", static_cast<double>(c.dents));
    o.set("dentEdits", static_cast<double>(c.dentEdits));
    o.set("solveMs", static_cast<double>(c.solveMs));
    return o.build();
}

void installDynamicsStructureClass() {
    using S = HostDynamicsStructure;
    ev::bindClass<S>(false)
        .nonConstructible()
        .method<&S::destroy>("destroy")
        .prop<&S::cellsGet>("cells")
        .method<&S::state>("state")
        .method<&S::moved>("moved")
        .method<&S::crushed>("crushed")
        .method<&S::bared>("bared")
        .method<&S::raycast>("raycast")
        .method<&S::press>("press")
        .method<&S::strike>("strike")
        .method<&S::pieces>("pieces")
        .method<&S::pieceCells>("pieceCells")
        .method<&S::dents>("dents")
        .method<&S::open>("open")
        .method<&S::openings>("openings")
        .method<&S::drop>("drop")
        .prop<&S::countsGet>("counts")
        .install();
}

}  // namespace bro::bronze_host::dynamics_detail
