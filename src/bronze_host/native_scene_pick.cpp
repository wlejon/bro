// native_scene_pick.cpp — SceneGraph raycasting, projection, shader profiling,
// probe inspection, and cull statistics.

#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "engine/engine.h"
#include "scene/debug_views.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "engine/scene_audio_sync.h"
#include "util/asset_path.h"
#include <bromesh/analysis/raycast.h>
#include <bromesh/analysis/bvh.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::bronze_host {
namespace {

std::vector<std::string> ownObjectKeys(Value objIn) {
    std::vector<std::string> keys;
    ev::Persistent obj(objIn);
    ev::Persistent objCtor(ev::globalValue("Object").value);
    if (!ev::isObject(objCtor.get())) return keys;
    ev::Persistent keysFn(ev::getProperty(objCtor.get(), "keys"));
    if (!ev::isFunction(keysFn.get())) return keys;
    Value arg = obj.get();
    ev::CallResult r = ev::call(keysFn.get(), objCtor.get(), std::span<const Value>(&arg, 1));
    if (r.thrown) return keys;
    ev::Persistent arr(r.value);
    Value lenVal = ev::getProperty(arr.get(), "length");
    uint32_t len = 0;
    if (!ev::isNumber(lenVal) || !lengthWithin(ev::toDouble(lenVal), kMaxHostListLength, len)) return keys;
    keys.reserve(len);
    for (uint32_t k = 0; k < len; ++k) {
        keys.push_back(ev::toUtf8(ev::getElement(arr.get(), k)));
    }
    return keys;
}

struct PickFrame {
    bromath::Vec3 bx, by, bz, bt;
    bromath::Vec3 r0, r1, r2;
    bool ok = false;

    bromath::Vec3 pointToWorld(const bromath::Vec3& v) const {
        return bx * v.x + by * v.y + bz * v.z + bt;
    }
    bromath::Vec3 dirToLocal(const bromath::Vec3& v) const {
        return {bromath::vdot(v, r0), bromath::vdot(v, r1), bromath::vdot(v, r2)};
    }
    bromath::Vec3 pointToLocal(const bromath::Vec3& v) const {
        bromath::Vec3 d = v - bt;
        return {bromath::vdot(d, r0), bromath::vdot(d, r1), bromath::vdot(d, r2)};
    }
    bromath::Vec3 normalToWorld(const bromath::Vec3& n) const {
        return r0 * n.x + r1 * n.y + r2 * n.z;
    }
};

PickFrame pickFrameOf(const bromath::Mat4& m) {
    PickFrame f;
    const float* a = m.data;
    f.bx = {a[0], a[1], a[2]};
    f.by = {a[4], a[5], a[6]};
    f.bz = {a[8], a[9], a[10]};
    f.bt = {a[12], a[13], a[14]};

    float det = bromath::vdot(f.bx, bromath::vcross(f.by, f.bz));
    if (std::abs(det) < 1e-12f) {
        f.ok = false;
        return f;
    }
    float inv = 1.0f / det;
    f.r0 = bromath::vcross(f.by, f.bz) * inv;
    f.r1 = bromath::vcross(f.bz, f.bx) * inv;
    f.r2 = bromath::vcross(f.bx, f.by) * inv;
    f.ok = true;
    return f;
}

bool slabHit(const bromath::AABB3& b, const bromath::Vec3& ro,
             const bromath::Vec3& rd, float& tNearOut) {
    float tmin = -1e30f;
    float tmax = 1e30f;
    const float bmin[3] = {b.min.x, b.min.y, b.min.z};
    const float bmax[3] = {b.max.x, b.max.y, b.max.z};
    const float roA[3] = {ro.x, ro.y, ro.z};
    const float rdA[3] = {rd.x, rd.y, rd.z};

    for (int i = 0; i < 3; ++i) {
        if (std::abs(rdA[i]) < 1e-12f) {
            if (roA[i] < bmin[i] || roA[i] > bmax[i]) return false;
        } else {
            float inv = 1.0f / rdA[i];
            float t1 = (bmin[i] - roA[i]) * inv;
            float t2 = (bmax[i] - roA[i]) * inv;
            if (t1 > t2) std::swap(t1, t2);
            tmin = std::max(tmin, t1);
            tmax = std::min(tmax, t2);
            if (tmin > tmax) return false;
        }
    }
    if (tmax < 0.0f) return false;
    tNearOut = tmin > 0.0f ? tmin : 0.0f;
    return true;
}


Value sgCullStats(Value self, std::span<const Value>) {
    auto* g = unwrapSceneGraph(self);
    if (!g || !g->root()) return ev::null();
    const auto& s = g->cullStats();
    int rendered = s.meshDrawn + s.instancedDrawn + s.splatDrawn + s.particlesDrawn + s.billboardsDrawn + s.decalsDrawn;
    int culled = s.meshCulled + s.instancedCulled + s.splatCulled + s.particlesCulled + s.billboardsCulled + s.decalsCulled;
    ev::ObjectBuilder j;
    j.set("totalNodes", rendered + culled);
    j.set("renderedNodes", rendered);
    j.set("culledNodes", culled);
    j.set("meshDrawn", s.meshDrawn);
    j.set("meshCulled", s.meshCulled);
    j.set("instancedDrawn", s.instancedDrawn);
    j.set("instancedCulled", s.instancedCulled);
    j.set("splatDrawn", s.splatDrawn);
    j.set("splatCulled", s.splatCulled);
    j.set("particlesDrawn", s.particlesDrawn);
    j.set("particlesCulled", s.particlesCulled);
    j.set("billboardsDrawn", s.billboardsDrawn);
    j.set("billboardsCulled", s.billboardsCulled);
    j.set("decalsDrawn", s.decalsDrawn);
    j.set("decalsCulled", s.decalsCulled);
    j.set("pipelineSkips", s.pipelineSkips);
    j.set("gpuMs", g->renderer().latestGpuMs());
    j.set("shadowDrawn", s.shadowDrawn);
    j.set("shadowCulled", s.shadowCulled);
    j.set("rtTriArena", s.rtTriArena);
    j.set("rtTriLive", s.rtTriLive);
    j.set("rtInstances", s.rtInstances);
    j.set("rtLeftOut", s.rtLeftOut);
    j.set("shadowPagesNeeded", s.shadowPagesNeeded);
    j.set("shadowPagesResident", s.shadowPagesResident);
    j.set("shadowPagesDrawn", s.shadowPagesDrawn);
    j.set("shadowPagesWanted", s.shadowPagesWanted);
    j.set("shadowPagesEvicted", s.shadowPagesEvicted);
    j.set("shadowPagesBuilding", s.shadowPagesBuilding);
    j.set("shadowViews", s.shadowViews);
    j.set("shadowLightsLeftOut", s.shadowLightsLeftOut);
    j.set("shadowFootprintBias", s.shadowFootprintBias);
    {
        ev::ArrayBuilder moving;
        for (uint32_t id : s.shadowMoving) {
            const auto* n = g->findById(id);
            moving.push(ev::fromUtf8(n ? n->name() : std::string{}));
        }
        j.set("shadowMoving", moving.get());
        ev::ArrayBuilder redrawn;
        for (uint32_t id : s.shadowRedrawn) {
            const auto* n = g->findById(id);
            redrawn.push(ev::fromUtf8(n ? n->name() : std::string{}));
        }
        j.set("shadowRedrawn", redrawn.get());
    }
    j.set("worldBudgetMs", s.worldBudgetMs);
    j.set("worldSpentMs", s.worldSpentMs);
    j.set("worldJobs", s.worldJobs);
    j.set("worldQueued", s.worldQueued);
    j.set("worldWorstError", s.worldWorstError);
    {
        ev::ObjectBuilder kindMs;
        for (const auto& [name, ms] : s.worldKindMs) {
            kindMs.set(name, ev::fromDouble(ms));
        }
        j.set("worldKindMs", kindMs.get());
    }
    j.set("exposureEv", s.exposureEv);
    j.set("meteredEv", s.meteredEv);
    j.set("exposureScale", s.exposureScale);
    return j.get();
}

Value sgReloadShaders(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    std::vector<std::pair<std::string, std::string>> sources;
    if (!a.empty() && !ev::isUndefined(a[0])) {
        if (ev::isNull(a[0]) || !ev::isObject(a[0])) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.reloadShaders: sources is an object of { name: source }");
        }
        const ev::Persistent srcObj(a[0]);
        for (const std::string& k : ownObjectKeys(srcObj.get())) {
            Value v = ev::getProperty(srcObj.get(), k);
            if (ev::isString(v)) sources.emplace_back(k, ev::toUtf8(v));
        }
    }
    if (auto* g = unwrapSceneGraph(selfP.get())) {
        g->reloadShaders(sources);
    }
    return selfP.get();
}

Value sgProbe(Value self, std::span<const Value> a) {
    if (a.size() < 2 || !ev::isNumber(a[0]) || !ev::isNumber(a[1])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.probe: (x, y) pixel coordinates are required");
    }
    int32_t x = satCast<int32_t>(ev::toDouble(a[0]));
    int32_t y = satCast<int32_t>(ev::toDouble(a[1]));
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::createObject();

    const auto results = g->probe(x, y);
    ev::ObjectBuilder out;
    ev::ObjectBuilder nodesObj;
    std::unordered_set<std::string> topKeys;

    auto makeProbeVal = [](const scene::SceneProbeValue& pv) -> Value {
        if (pv.components <= 1) return ev::fromDouble(pv.values[0]);
        ev::ArrayBuilder ab;
        for (int c = 0; c < pv.components; ++c) ab.push(ev::fromDouble(pv.values[c]));
        return ab.get();
    };

    for (const auto& r : results) {
        ev::ObjectBuilder nodeObj;
        for (const auto& pv : r.values) {
            ev::Persistent valP(makeProbeVal(pv));
            nodeObj.set(pv.name, valP.get());
            out.set(pv.name, valP.get());
            topKeys.insert(pv.name);
        }
        const ev::Persistent nodeObjP(nodeObj.get());
        nodesObj.set(r.nodeName, nodeObjP.get());
        if (!topKeys.contains(r.nodeName)) {
            out.set(r.nodeName, nodeObjP.get());
            topKeys.insert(r.nodeName);
        }
    }
    out.set("nodes", nodesObj.get());
    return out.get();
}

// scene.profileShaders({frames}): each custom mesh's fragment stage timed by
// source function over `frames` frames, dearest node first.
Value sgProfileShaders(Value self, std::span<const Value> a) {
    int frames = 1;
    if (!a.empty() && ev::isObject(a[0])) {
        const Value f = ev::getProperty(a[0], "frames");
        if (ev::isNumber(f)) frames = std::clamp(satCast<int32_t>(ev::toDouble(f)), 1, 1000);
    }
    auto* g = unwrapSceneGraph(self);
    if (!g) return ev::makeArray(0);
    auto results = g->profileShaders(frames);
    ev::ArrayBuilder nodes;
    for (auto& r : results) {
        if (r.functions.empty()) continue;
        const double stage = r.functions.front().cycles;
        std::vector<scene::SceneProfileFunction> fns = r.functions;
        std::sort(fns.begin(), fns.end(), [](const auto& x, const auto& y) {
            return x.cycles - x.childCycles > y.cycles - y.childCycles;
        });
        ev::ArrayBuilder fa;
        for (const auto& f : fns) {
            const double selfCycles = std::max(0.0, f.cycles - f.childCycles);
            ev::ObjectBuilder fo;
            fo.set("name", f.name);
            fo.set("self", selfCycles);
            fo.set("total", f.cycles);
            fo.set("visits", f.visits);
            fo.set("selfShare", stage > 0.0 ? selfCycles / stage : 0.0);
            fo.set("totalShare", stage > 0.0 ? f.cycles / stage : 0.0);
            const ev::Persistent fp(fo.get());
            fa.push(fp.get());
        }
        ev::ObjectBuilder no;
        no.set("name", r.nodeName);
        no.set("id", static_cast<double>(r.nodeId));
        no.set("draws", static_cast<double>(r.draws));
        no.set("stage", r.functions.front().name);
        no.set("cycles", stage);
        no.set("invocations", r.functions.front().visits);
        const ev::Persistent fap(fa.get());
        no.set("functions", fap.get());
        const ev::Persistent np(no.get());
        nodes.push(np.get());
    }
    return nodes.get();
}

Value sgRaycast(Value self, std::span<const Value> a) {
    if (a.empty() || ev::isUndefined(a[0])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycast: origin is required");
    }
    if (a.size() < 2 || ev::isUndefined(a[1])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycast: direction is required");
    }
    const ev::Persistent selfP(self);
    const ev::Persistent origP(a[0]);
    const ev::Persistent dirP(a[1]);
    bool hasMax = a.size() >= 3 && !ev::isUndefined(a[2]);
    double maxDist = hasMax ? ev::toDouble(a[2]) : 0.0;

    const bromath::Vec3 o = requireVec3(origP.get(), "raycast", "origin");
    bromath::Vec3 d = bromath::vnorm(requireVec3(dirP.get(), "raycast", "direction"));
    if (bromath::vlen2(d) < 1e-12f) return ev::throwTypeError("raycast: direction has no length");

    auto* g = unwrapSceneGraph(selfP.get());
    if (!g || !g->root()) return ev::null();
    g->rebaseOrigins();

    float closestDist = 1e30f;
    scene::SceneNode* closestNode = nullptr;
    bromath::Vec3 closestWorldPoint{0, 0, 0};
    bromath::Vec3 closestWorldNormal{0, 1, 0};
    int32_t closestInstance = -1;

    auto tryMesh = [&](const PickFrame& f, const bromesh::MeshData& md,
                       const bromath::AABB3& lb, auto&& bvhOf) -> bool {
        if (!f.ok) return false;
        bromath::Vec3 lo = f.pointToLocal(o);
        bromath::Vec3 ld = f.dirToLocal(d);
        float ldLen = bromath::vlen(ld);
        if (ldLen < 1e-20f) return false;
        bromath::Vec3 ldN = ld * (1.0f / ldLen);
        float localMax = closestDist * ldLen;

        float tNear = 0.0f;
        if (!slabHit(lb, lo, ldN, tNear) || tNear > localMax) return false;

        const float op[3] = {lo.x, lo.y, lo.z};
        const float dp[3] = {ldN.x, ldN.y, ldN.z};
        bromesh::RayHit hit = bvhOf().raycast(md, op, dp, localMax);
        if (!hit.hit) return false;

        bromath::Vec3 worldHit = f.pointToWorld({hit.position[0], hit.position[1], hit.position[2]});
        float worldDist = bromath::vlen(worldHit - o);
        if (worldDist >= closestDist) return false;

        closestDist = worldDist;
        closestWorldPoint = worldHit;
        closestWorldNormal = bromath::vnorm(f.normalToWorld({hit.normal[0], hit.normal[1], hit.normal[2]}));
        return true;
    };

    g->root()->traverse([&](scene::SceneNode* node) {
        if (!node || !node->visible()) return;
        if (node->type() == scene::SceneNode::Type::Mesh) {
            auto* mn = static_cast<scene::MeshNode*>(node);
            const bromesh::MeshData& md = mn->mesh();
            if (md.positions.empty() || md.indices.empty()) return;
            auto bvhOf = [&]() -> const bromesh::MeshBVH& { return mn->bvh(); };
            if (tryMesh(pickFrameOf(node->worldMatrix()), md, mn->localBounds(), bvhOf)) {
                closestNode = mn;
                closestInstance = -1;
            }
        } else if (node->type() == scene::SceneNode::Type::InstancedMesh) {
            auto* im = static_cast<scene::InstancedMeshNode*>(node);
            const bool useLod0 = im->mesh().empty() && im->hasLods();
            const bromesh::MeshData& md = useLod0 ? im->lods()[0].mesh : im->mesh();
            const bromath::AABB3& lb = useLod0 ? im->lods()[0].bounds : im->localBounds();
            if (md.positions.empty() || md.indices.empty() || im->instanceCount() == 0) return;
            auto bvhOf = [&]() -> const bromesh::MeshBVH& { return useLod0 ? im->lod0Bvh() : im->bvh(); };
            for (size_t i = 0; i < im->instanceCount(); ++i) {
                float rows[12];
                if (!im->instanceRows(i, rows)) continue;
                bromath::Mat4 instLocal = bromath::midentity();
                instLocal.at(0, 0) = rows[0]; instLocal.at(0, 1) = rows[1]; instLocal.at(0, 2) = rows[2]; instLocal.at(0, 3) = rows[3];
                instLocal.at(1, 0) = rows[4]; instLocal.at(1, 1) = rows[5]; instLocal.at(1, 2) = rows[6]; instLocal.at(1, 3) = rows[7];
                instLocal.at(2, 0) = rows[8]; instLocal.at(2, 1) = rows[9]; instLocal.at(2, 2) = rows[10]; instLocal.at(2, 3) = rows[11];
                bromath::Mat4 instWorld = bromath::mmul(node->worldMatrix(), instLocal);
                if (tryMesh(pickFrameOf(instWorld), md, lb, bvhOf)) {
                    closestNode = im;
                    closestInstance = static_cast<int32_t>(i);
                }
            }
        } else if (node->type() == scene::SceneNode::Type::VoxelWorld) {
            auto* vw = static_cast<scene::VoxelWorldNode*>(node);
            scene::VoxelWorldNode::VoxelRayHit vh;
            if (vw->raycast(o, d, closestDist, vh) && vh.distance < closestDist) {
                closestDist = vh.distance;
                closestWorldPoint = {vh.point[0], vh.point[1], vh.point[2]};
                closestWorldNormal = {vh.normal[0], vh.normal[1], vh.normal[2]};
                closestNode = vw;
                closestInstance = -1;
            }
        } else if (node->type() == scene::SceneNode::Type::GaussianSplat) {
            auto* sn = static_cast<scene::GaussianSplatNode*>(node);
            if (sn->raytraceProxy() && !sn->proxyMesh().empty()) {
                auto bvhOf = [&]() -> const bromesh::MeshBVH& { return sn->proxyBvh(); };
                if (tryMesh(pickFrameOf(node->worldMatrix()), sn->proxyMesh(), sn->proxyBounds(), bvhOf)) {
                    closestNode = sn;
                    closestInstance = -1;
                }
            }
        }
    });

    if (!closestNode || (hasMax && static_cast<double>(closestDist) > maxDist)) return ev::null();

    const ev::Persistent nodeVal(wrapSceneNodeValue(closestNode, g));
    ev::ObjectBuilder res;
    res.set("hit", true);
    res.set("node", nodeVal.get());
    res.set("point", makeSceneNumArray({closestWorldPoint.x, closestWorldPoint.y, closestWorldPoint.z}));
    res.set("normal", makeSceneNumArray({closestWorldNormal.x, closestWorldNormal.y, closestWorldNormal.z}));
    res.set("distance", static_cast<double>(closestDist));
    if (closestInstance >= 0) res.set("instance", closestInstance);
    return res.get();
}

Value sgUnprojectLocal(Value self, std::span<const Value> a) {
    if (a.size() < 2 || ev::isUndefined(a[0]) || ev::isUndefined(a[1])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.unprojectLocal: x and y are required");
    }
    const ev::Persistent selfP(self);
    double x = ev::toDouble(a[0]);
    double y = ev::toDouble(a[1]);
    auto* g = unwrapSceneGraph(selfP.get());
    bromath::Vec3 origin, dir;
    if (!std::isfinite(x) || !std::isfinite(y))
        return ev::throwTypeError("unprojectLocal: x and y are finite numbers");
    if (!g || !g->unprojectLocal(static_cast<float>(x), static_cast<float>(y), origin, dir)) {
        return ev::null();
    }
    ev::ObjectBuilder res;
    res.set("origin", makeSceneNumArray({origin.x, origin.y, origin.z}));
    res.set("dir", makeSceneNumArray({dir.x, dir.y, dir.z}));
    return res.get();
}

Value sgProjectLocal(Value self, std::span<const Value> a) {
    const ev::Persistent selfP(self);
    double x = 0.0, y = 0.0, z = 0.0;
    std::vector<double> pts;
    if (!a.empty() && ev::isObject(a[0]) && readSceneDoubles(a[0], pts)) {
        if (pts.size() < 3) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.projectLocal: x, y and z are required");
        }
        x = pts[0]; y = pts[1]; z = pts[2];
    } else {
        if (a.size() < 3 || ev::isUndefined(a[0]) || ev::isUndefined(a[1]) || ev::isUndefined(a[2])) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.projectLocal: x, y and z are required");
        }
        const ev::Persistent p1(a[1]), p2(a[2]);
        x = ev::toDouble(a[0]);
        y = ev::toDouble(p1.get());
        z = ev::toDouble(p2.get());
    }
    auto* g = unwrapSceneGraph(selfP.get());
    float px = 0.0f, py = 0.0f, depth = 0.0f;
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        return ev::throwTypeError("projectLocal: x, y and z are finite numbers");
    if (!g || !g->projectLocal(bromath::Vec3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)),
                         px, py, depth)) {
        return ev::null();
    }
    ev::ObjectBuilder res;
    res.set("x", static_cast<double>(px));
    res.set("y", static_cast<double>(py));
    res.set("depth", static_cast<double>(depth));
    res.set("behind", !(depth > 1e-6f));
    return res.get();
}

}  // namespace

void installScenePickMethods(ev::ClassBinding<HostSceneGraphCell>& sg) {
    sg.rawMethod("cullStats", 0, sgCullStats);
    sg.rawMethod("reloadShaders", 1, sgReloadShaders);
    sg.rawMethod("probe", 2, sgProbe);
    sg.rawMethod("profileShaders", 1, sgProfileShaders);
    sg.rawMethod("raycast", 3, sgRaycast);
    sg.rawMethod("raycastBatch", 3, sgRaycastBatch);
    sg.rawMethod("raycastTensor", 3, sgRaycastTensor);
    sg.rawMethod("unprojectLocal", 2, sgUnprojectLocal);
    sg.rawMethod("projectLocal", 3, sgProjectLocal);
}

}  // namespace bro::bronze_host
