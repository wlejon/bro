#include "world_internal.h"
#include "world_snapshot.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <vector>

namespace bro::dynamics {

using namespace world_detail;
using namespace snap_detail;

namespace {

struct CachedInstanceBody {
    b3BodyId bodyId = b3_nullBodyId;
    std::uint64_t lastUsed = 0;
};

std::size_t rowStrideForShape(InstanceShape shape) {
    if (shape == InstanceShape::Box) return 10;
    if (shape == InstanceShape::Sphere) return 4;
    return 7;  // YawBox or Capsule
}

bool instanceRowsFinite(InstanceShape shape, const double* rows, std::size_t count) {
    if (count == 0) return true;
    if (!rows) return false;
    const std::size_t stride = rowStrideForShape(shape);
    if (count > std::numeric_limits<std::size_t>::max() / stride) return false;
    const std::size_t total = count * stride;
    for (std::size_t i = 0; i < total; ++i) {
        if (!std::isfinite(rows[i])) return false;
    }
    return true;
}

void parseInstanceRows(InstanceShape shape, const double* rows, std::size_t count,
                       std::vector<InstancePrim>& out) {
    out.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
        InstancePrim& pr = out[i];
        if (shape == InstanceShape::Box) {
            const double* r = rows + i * 10;
            pr.p[0] = r[0]; pr.p[1] = r[1]; pr.p[2] = r[2];
            pr.q[0] = static_cast<float>(r[3]); pr.q[1] = static_cast<float>(r[4]);
            pr.q[2] = static_cast<float>(r[5]); pr.q[3] = static_cast<float>(r[6]);
            normalizeQuatF(pr.q);
            pr.h[0] = std::max(1e-4f, static_cast<float>(std::fabs(r[7])));
            pr.h[1] = std::max(1e-4f, static_cast<float>(std::fabs(r[8])));
            pr.h[2] = std::max(1e-4f, static_cast<float>(std::fabs(r[9])));
        } else if (shape == InstanceShape::YawBox) {
            const double* r = rows + i * 7;
            pr.p[0] = r[0]; pr.p[1] = r[1]; pr.p[2] = r[2];
            const double halfYaw = 0.5 * r[3];
            pr.q[0] = 0.0f; pr.q[1] = static_cast<float>(std::sin(halfYaw));
            pr.q[2] = 0.0f; pr.q[3] = static_cast<float>(std::cos(halfYaw));
            pr.h[0] = std::max(1e-4f, static_cast<float>(std::fabs(r[4])));
            pr.h[1] = std::max(1e-4f, static_cast<float>(std::fabs(r[5])));
            pr.h[2] = std::max(1e-4f, static_cast<float>(std::fabs(r[6])));
        } else if (shape == InstanceShape::Sphere) {
            const double* r = rows + i * 4;
            pr.p[0] = r[0]; pr.p[1] = r[1]; pr.p[2] = r[2];
            pr.r = std::max(1e-4f, static_cast<float>(std::fabs(r[3])));
            for (int k = 0; k < 3; ++k) { pr.min[k] = pr.p[k] - pr.r; pr.max[k] = pr.p[k] + pr.r; }
            continue;
        } else {
            const double* r = rows + i * 7;
            pr.p[0] = r[0]; pr.p[1] = r[1]; pr.p[2] = r[2];
            pr.p2[0] = r[3]; pr.p2[1] = r[4]; pr.p2[2] = r[5];
            pr.r = std::max(1e-4f, static_cast<float>(std::fabs(r[6])));
            for (int k = 0; k < 3; ++k) {
                pr.min[k] = std::min(pr.p[k], pr.p2[k]) - pr.r;
                pr.max[k] = std::max(pr.p[k], pr.p2[k]) + pr.r;
            }
            continue;
        }
        const double ax[3] = {1, 0, 0}, ay[3] = {0, 1, 0}, az[3] = {0, 0, 1};
        double wx[3], wy[3], wz[3];
        quatRotateVecD(pr.q, ax, wx);
        quatRotateVecD(pr.q, ay, wy);
        quatRotateVecD(pr.q, az, wz);
        for (int k = 0; k < 3; ++k) {
            const double ext = std::fabs(wx[k]) * pr.h[0] + std::fabs(wy[k]) * pr.h[1] + std::fabs(wz[k]) * pr.h[2];
            pr.min[k] = pr.p[k] - ext;
            pr.max[k] = pr.p[k] + ext;
        }
    }
}

void buildGeomNode(InstanceTableGeom& g, std::int32_t nodeIdx, std::int32_t first, std::int32_t count) {
    double mn[3] = {1e30, 1e30, 1e30}, mx[3] = {-1e30, -1e30, -1e30};
    double cMin[3] = {1e30, 1e30, 1e30}, cMax[3] = {-1e30, -1e30, -1e30};
    for (std::int32_t i = 0; i < count; ++i) {
        const InstancePrim& pr = g.prims[g.primOrder[static_cast<std::size_t>(first + i)]];
        for (int k = 0; k < 3; ++k) {
            mn[k] = std::min(mn[k], pr.min[k]);
            mx[k] = std::max(mx[k], pr.max[k]);
            const double c = 0.5 * (pr.min[k] + pr.max[k]);
            cMin[k] = std::min(cMin[k], c); cMax[k] = std::max(cMax[k], c);
        }
    }
    for (int k = 0; k < 3; ++k) {
        g.nodes[static_cast<std::size_t>(nodeIdx)].min[k] = mn[k];
        g.nodes[static_cast<std::size_t>(nodeIdx)].max[k] = mx[k];
    }
    if (count <= 4) {
        g.nodes[static_cast<std::size_t>(nodeIdx)].leftOrFirst = first;
        g.nodes[static_cast<std::size_t>(nodeIdx)].count = count;
        return;
    }
    int axis = 0;
    double bestSpan = cMax[0] - cMin[0];
    if (cMax[1] - cMin[1] > bestSpan) { bestSpan = cMax[1] - cMin[1]; axis = 1; }
    if (cMax[2] - cMin[2] > bestSpan) { bestSpan = cMax[2] - cMin[2]; axis = 2; }
    const std::int32_t mid = count / 2;
    std::nth_element(
        g.primOrder.begin() + first,
        g.primOrder.begin() + first + mid,
        g.primOrder.begin() + first + count,
        [&](std::uint32_t a, std::uint32_t b) {
            return (g.prims[a].min[axis] + g.prims[a].max[axis]) < (g.prims[b].min[axis] + g.prims[b].max[axis]);
        });
    const std::int32_t left = static_cast<std::int32_t>(g.nodes.size());
    g.nodes[static_cast<std::size_t>(nodeIdx)].leftOrFirst = left;
    g.nodes[static_cast<std::size_t>(nodeIdx)].count = 0;
    g.nodes.emplace_back();
    g.nodes.emplace_back();
    buildGeomNode(g, left, first, mid);
    buildGeomNode(g, left + 1, first + mid, count - mid);
}

std::shared_ptr<const InstanceTableGeom> buildInstanceGeom(InstanceShape shape, const double* rows, std::size_t count) {
    auto g = std::make_shared<InstanceTableGeom>();
    g->shape = shape;
    parseInstanceRows(shape, rows, count, g->prims);
    g->primOrder.resize(count);
    for (std::size_t i = 0; i < count; ++i) g->primOrder[i] = static_cast<std::uint32_t>(i);
    if (count > 0) {
        g->nodes.reserve(count * 2);
        g->nodes.emplace_back();
        buildGeomNode(*g, 0, 0, static_cast<std::int32_t>(count));
    }
    return g;
}

void queryGeomAabb(const InstanceTableGeom& g, const std::vector<std::uint8_t>& active,
                   const double mn[3], const double mx[3], std::vector<std::uint32_t>& out) {
    if (g.nodes.empty()) return;
    std::int32_t stack[64];
    int sp = 0;
    stack[sp++] = 0;
    while (sp > 0) {
        const BvhNode& node = g.nodes[static_cast<std::size_t>(stack[--sp])];
        if (!aabbOverlapD(mn, mx, node.min, node.max)) continue;
        if (node.count > 0) {
            for (std::int32_t i = 0; i < node.count; ++i) {
                const std::uint32_t idx = g.primOrder[static_cast<std::size_t>(node.leftOrFirst + i)];
                if (active[idx] && aabbOverlapD(mn, mx, g.prims[idx].min, g.prims[idx].max)) out.push_back(idx);
            }
        } else if (sp + 2 <= 64) {
            stack[sp++] = node.leftOrFirst;
            stack[sp++] = node.leftOrFirst + 1;
        }
    }
}

}  // namespace

struct InstanceTableState {
    std::uint32_t bodySlot = kWorld;
    BodyDesc bodyDesc;
    int maxCached = 512;
    std::shared_ptr<const InstanceTableGeom> geom;
    std::shared_ptr<std::vector<std::uint8_t>> active;
    mutable bool activeShared = false;
    std::unordered_map<std::uint32_t, CachedInstanceBody> cached;

    ~InstanceTableState() { clearCache(); }

    void clearCache() {
        for (auto& [idx, rec] : cached) {
            if (b3Body_IsValid(rec.bodyId)) b3DestroyBody(rec.bodyId);
        }
        cached.clear();
    }

    // As FieldState::evictIfFull: never a body used at `tick`.
    void evictIfFull(std::uint64_t tick) {
        const std::size_t limit = static_cast<std::size_t>(std::max(16, maxCached));
        if (cached.size() <= limit) return;
        while (cached.size() > limit) {
            auto oldest = cached.begin();
            for (auto it = cached.begin(); it != cached.end(); ++it) {
                if (it->second.lastUsed < oldest->second.lastUsed) oldest = it;
            }
            if (oldest->second.lastUsed >= tick) return;
            if (b3Body_IsValid(oldest->second.bodyId)) b3DestroyBody(oldest->second.bodyId);
            cached.erase(oldest);
        }
    }
};

namespace {

void materializeInstance(b3WorldId worldId, const b3ShapeDef& sd, InstanceTableState& t,
                         std::uint32_t idx, std::uint64_t tick) {
    auto it = t.cached.find(idx);
    if (it != t.cached.end()) { it->second.lastUsed = tick; return; }
    const InstanceTableGeom& g = *t.geom;
    const InstancePrim& pr = g.prims[idx];
    b3BodyDef bd = b3DefaultBodyDef();
    bd.type = b3_staticBody;
    bd.userData = tag(t.bodySlot);

    b3BodyId bid = b3_nullBodyId;
    if (g.shape == InstanceShape::Box || g.shape == InstanceShape::YawBox) {
        bd.position = b3Pos{pr.p[0], pr.p[1], pr.p[2]};
        bd.rotation = quat(pr.q);
        bid = b3CreateBody(worldId, &bd);
        const b3BoxHull hull = b3MakeBoxHull(pr.h[0], pr.h[1], pr.h[2]);
        b3CreateHullShape(bid, &sd, &hull.base);
    } else if (g.shape == InstanceShape::Sphere) {
        bd.position = b3Pos{pr.p[0], pr.p[1], pr.p[2]};
        bid = b3CreateBody(worldId, &bd);
        const b3Sphere s{b3Vec3{0, 0, 0}, pr.r};
        b3CreateSphereShape(bid, &sd, &s);
    } else if (g.shape == InstanceShape::Capsule) {
        const double mx = 0.5 * (pr.p[0] + pr.p2[0]);
        const double my = 0.5 * (pr.p[1] + pr.p2[1]);
        const double mz = 0.5 * (pr.p[2] + pr.p2[2]);
        bd.position = b3Pos{mx, my, mz};
        bid = b3CreateBody(worldId, &bd);
        const b3Capsule cap{
            b3Vec3{static_cast<float>(pr.p[0] - mx), static_cast<float>(pr.p[1] - my), static_cast<float>(pr.p[2] - mz)},
            b3Vec3{static_cast<float>(pr.p2[0] - mx), static_cast<float>(pr.p2[1] - my), static_cast<float>(pr.p2[2] - mz)},
            pr.r};
        b3CreateCapsuleShape(bid, &sd, &cap);
    }
    if (b3Body_IsValid(bid)) {
        t.cached.emplace(idx, CachedInstanceBody{bid, tick});
        t.evictIfFull(tick);
    }
}

InstanceTableState* findTable(const std::vector<std::shared_ptr<InstanceTableState>>& tables, std::uint32_t body) {
    for (const auto& tp : tables) {
        if (tp && tp->bodySlot == body) return tp.get();
    }
    return nullptr;
}

}  // namespace

namespace snap_detail {

void raycastInstanceGeom(const InstanceTableGeom& g, const std::vector<std::uint8_t>& active,
                         std::uint32_t bodySlot, const double o[3], const double d[3], RayHitD& best) {
    if (g.nodes.empty()) return;
    const double invD[3] = {
        std::fabs(d[0]) > 1e-12 ? 1.0 / d[0] : (d[0] >= 0.0 ? 1e30 : -1e30),
        std::fabs(d[1]) > 1e-12 ? 1.0 / d[1] : (d[1] >= 0.0 ? 1e30 : -1e30),
        std::fabs(d[2]) > 1e-12 ? 1.0 / d[2] : (d[2] >= 0.0 ? 1e30 : -1e30),
    };
    struct StackItem { std::int32_t node; double nearT; };
    StackItem stack[64];
    int sp = 0;
    double rootNear = 0.0;
    if (!rayAabbD(o, invD, best.distance, g.nodes[0].min, g.nodes[0].max, rootNear)) return;
    stack[sp++] = {0, rootNear};
    while (sp > 0) {
        const StackItem cur = stack[--sp];
        if (cur.nearT >= best.distance) continue;
        const BvhNode& node = g.nodes[static_cast<std::size_t>(cur.node)];
        if (node.count > 0) {
            for (std::int32_t i = 0; i < node.count; ++i) {
                const std::uint32_t idx = g.primOrder[static_cast<std::size_t>(node.leftOrFirst + i)];
                if (idx >= active.size() || !active[idx]) continue;
                const InstancePrim& pr = g.prims[idx];
                double pNear = 0.0;
                if (!rayAabbD(o, invD, best.distance, pr.min, pr.max, pNear)) continue;
                double hitT = best.distance;
                float hitN[3] = {0, 1, 0};
                bool hit = false;
                if (g.shape == InstanceShape::Box || g.shape == InstanceShape::YawBox) {
                    hit = rayObbD(o, d, best.distance, pr.p, pr.q, pr.h, hitT, hitN);
                } else if (g.shape == InstanceShape::Sphere) {
                    hit = raySphereD(o, d, best.distance, pr.p, pr.r, hitT, hitN);
                } else {
                    hit = rayCapsuleD(o, d, best.distance, pr.p, pr.p2, pr.r, hitT, hitN);
                }
                const bool closer = hitT < best.distance;
                const bool resolveInst = (best.hit && best.body == bodySlot && best.instance < 0 &&
                                          hitT <= best.distance + 1e-3);
                if (hit && (closer || resolveInst)) {
                    best.hit = true;
                    best.body = bodySlot;
                    best.instance = static_cast<std::int32_t>(idx);
                    best.distance = hitT;
                    best.point[0] = o[0] + d[0] * hitT;
                    best.point[1] = o[1] + d[1] * hitT;
                    best.point[2] = o[2] + d[2] * hitT;
                    best.normal[0] = hitN[0]; best.normal[1] = hitN[1]; best.normal[2] = hitN[2];
                }
            }
        } else {
            const std::int32_t l = node.leftOrFirst, r = l + 1;
            double nl = 0.0, nr = 0.0;
            const bool hl = rayAabbD(o, invD, best.distance, g.nodes[static_cast<std::size_t>(l)].min,
                                     g.nodes[static_cast<std::size_t>(l)].max, nl);
            const bool hr = rayAabbD(o, invD, best.distance, g.nodes[static_cast<std::size_t>(r)].min,
                                     g.nodes[static_cast<std::size_t>(r)].max, nr);
            if (hl && hr && sp + 2 <= 64) {
                if (nl < nr) { stack[sp++] = {r, nr}; stack[sp++] = {l, nl}; }
                else         { stack[sp++] = {l, nl}; stack[sp++] = {r, nr}; }
            } else if (hl && sp + 1 <= 64) {
                stack[sp++] = {l, nl};
            } else if (hr && sp + 1 <= 64) {
                stack[sp++] = {r, nr};
            }
        }
    }
}

}  // namespace snap_detail

InstanceTableSnap World::Impl::makeTableSnap(const InstanceTableState& t) const {
    t.activeShared = true;
    return InstanceTableSnap{t.bodySlot, t.bodyDesc.layers, t.geom, t.active};
}

void World::Impl::destroyInstanceTables() {
    for (auto& t : instanceTables) if (t) t->clearCache();
    instanceTables.clear();
}

void World::Impl::removeTableForBody(std::uint32_t body) {
    for (std::size_t i = 0; i < instanceTables.size(); ++i) {
        if (instanceTables[i] && instanceTables[i]->bodySlot == body) {
            instanceTables[i]->clearCache();
            instanceTables.erase(instanceTables.begin() + static_cast<std::ptrdiff_t>(i));
            snapshotDirty = true;
            return;
        }
    }
}

void World::Impl::ensureTablesForAABB(const double min[3], const double max[3],
                                      std::uint32_t mask, std::uint64_t tick) const {
    auto& self = const_cast<World::Impl&>(*this);
    auto& hits = self.tableQueryScratch;
    for (auto& tp : self.instanceTables) {
        if (!tp || !tp->geom || !tp->active || !(tp->bodyDesc.layers & mask)) continue;
        hits.clear();
        queryGeomAabb(*tp->geom, *tp->active, min, max, hits);
        if (hits.empty()) continue;
        BodyDesc sdDesc = tp->bodyDesc;
        sdDesc.mass = 0.0f;
        sdDesc.events = false;
        const b3ShapeDef sd = self.shape(sdDesc, 0.0f);
        const std::size_t cap = std::min<std::size_t>(hits.size(), 32);
        for (std::size_t i = 0; i < cap; ++i) {
            materializeInstance(self.world, sd, *tp, hits[i], tick);
        }
    }
}

void World::Impl::ensureBridgesForAwakeBodies(float dt) {
    const double stepDt = std::max(0.0, static_cast<double>(dt));
    const std::uint64_t tick = ++bridgeTick;
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        const BodyRec& r = bodies[i];
        if (!r.alive || r.fixed || !b3Body_IsValid(r.id)) continue;
        if (!b3Body_IsAwake(r.id)) continue;
        const b3Pos p = b3Body_GetTransform(r.id).p;
        const b3Vec3 v = b3Body_GetLinearVelocity(r.id);
        const b3AABB& box = boundsOf(r);
        const double hx = std::max(0.5 * static_cast<double>(r.extentSize),
                                   0.5 * static_cast<double>(box.upperBound.x - box.lowerBound.x)) + 0.5;
        const double hy = std::max(0.5 * static_cast<double>(r.extentSize),
                                   0.5 * static_cast<double>(box.upperBound.y - box.lowerBound.y)) + 0.5;
        const double hz = std::max(0.5 * static_cast<double>(r.extentSize),
                                   0.5 * static_cast<double>(box.upperBound.z - box.lowerBound.z)) + 0.5;
        const double dx = static_cast<double>(v.x) * stepDt;
        const double dy = static_cast<double>(v.y) * stepDt;
        const double dz = static_cast<double>(v.z) * stepDt;
        const double mn[3] = {p.x + std::min(0.0, dx) - hx, p.y + std::min(0.0, dy) - hy, p.z + std::min(0.0, dz) - hz};
        const double mx[3] = {p.x + std::max(0.0, dx) + hx, p.y + std::max(0.0, dy) + hy, p.z + std::max(0.0, dz) + hz};
        ensureBridgesForAABB(mn, mx, 0xFFFFFFFFu, tick);
    }
}

void World::Impl::raycastTables(const double origin[3], const double dirUnit[3],
                                std::uint32_t mask, RayHitD& best) const {
    for (const auto& t : instanceTables) {
        if (t && t->geom && t->active && (t->bodyDesc.layers & mask)) {
            raycastInstanceGeom(*t->geom, *t->active, t->bodySlot, origin, dirUnit, best);
        }
    }
}

std::uint32_t World::addInstanceTable(const BodyDesc& d, InstanceShape shape, const double* rows,
                                      std::size_t count, int maxCachedBodies) {
    if (!instanceRowsFinite(shape, rows, count)) return kWorld;
    auto state = std::make_shared<InstanceTableState>();
    state->bodyDesc = d;
    state->maxCached = std::clamp(maxCachedBodies, 16, 32768);
    state->geom = buildInstanceGeom(shape, rows, count);
    state->active = std::make_shared<std::vector<std::uint8_t>>(count, 1u);
    state->activeShared = false;
    const std::uint32_t slot = impl_->allocVirtualStaticSlot(d, 4.0f);
    state->bodySlot = slot;
    impl_->instanceTables.push_back(std::move(state));
    impl_->snapshotDirty = true;
    return slot;
}

void World::updateInstanceTable(std::uint32_t body, InstanceShape shape, const double* rows, std::size_t count) {
    InstanceTableState* t = findTable(impl_->instanceTables, body);
    if (!t || !instanceRowsFinite(shape, rows, count)) return;
    t->clearCache();
    t->geom = buildInstanceGeom(shape, rows, count);
    t->active = std::make_shared<std::vector<std::uint8_t>>(count, 1u);
    t->activeShared = false;
    impl_->snapshotDirty = true;
}

void World::setInstanceActive(std::uint32_t body, std::uint32_t index, bool active) {
    InstanceTableState* t = findTable(impl_->instanceTables, body);
    if (!t || !t->active || index >= t->active->size()) return;
    const std::uint8_t next = active ? 1u : 0u;
    if ((*t->active)[index] == next) return;
    if (t->activeShared) {
        t->active = std::make_shared<std::vector<std::uint8_t>>(*t->active);
        t->activeShared = false;
    }
    (*t->active)[index] = next;
    if (!active) {
        auto it = t->cached.find(index);
        if (it != t->cached.end()) {
            if (b3Body_IsValid(it->second.bodyId)) b3DestroyBody(it->second.bodyId);
            t->cached.erase(it);
        }
    }
    impl_->snapshotDirty = true;
}

std::size_t World::queryInstanceTableAabb(std::uint32_t body, const double min[3], const double max[3],
                                          std::vector<std::uint32_t>& out) const {
    out.clear();
    const InstanceTableState* t = findTable(impl_->instanceTables, body);
    if (!t || !t->geom || !t->active) return 0;
    queryGeomAabb(*t->geom, *t->active, min, max, out);
    return out.size();
}

std::size_t World::queryInstanceTableSphere(std::uint32_t body, const double center[3], double radius,
                                            std::vector<std::uint32_t>& out) const {
    out.clear();
    if (!(radius >= 0.0)) return 0;
    const InstanceTableState* t = findTable(impl_->instanceTables, body);
    if (!t || !t->geom || !t->active) return 0;
    const double mn[3] = {center[0] - radius, center[1] - radius, center[2] - radius};
    const double mx[3] = {center[0] + radius, center[1] + radius, center[2] + radius};
    auto& scratch = impl_->tableQueryScratch;
    scratch.clear();
    queryGeomAabb(*t->geom, *t->active, mn, mx, scratch);
    const double r2 = radius * radius;
    const auto& prims = t->geom->prims;
    for (std::uint32_t idx : scratch) {
        const InstancePrim& pr = prims[idx];
        double d2 = 0.0;
        for (int k = 0; k < 3; ++k) {
            const double v = center[k] < pr.min[k] ? (pr.min[k] - center[k])
                                                   : (center[k] > pr.max[k] ? (center[k] - pr.max[k]) : 0.0);
            d2 += v * v;
        }
        if (d2 <= r2) out.push_back(idx);
    }
    return out.size();
}

void World::awakeInstanceOverlaps(std::uint32_t body, float margin, float minEnergy,
                                  std::uint32_t strikerMask, bool deactivate,
                                  std::vector<InstanceOverlap>& out) {
    out.clear();
    InstanceTableState* t = findTable(impl_->instanceTables, body);
    if (!t || !t->geom || !t->active) return;
    const double pad = std::max(0.0, static_cast<double>(margin));
    const double stepDt = static_cast<double>(impl_->lastDt);

    struct BestHit {
        float energy = -1.0f;
        InstanceOverlap ov;
    };
    std::unordered_map<std::uint32_t, BestHit> bestByInst;
    auto& scratch = impl_->tableQueryScratch;

    for (std::size_t i = 0; i < impl_->bodies.size(); ++i) {
        const BodyRec& r = impl_->bodies[i];
        if (!r.alive || r.fixed || !(r.layers & strikerMask) || !b3Body_IsValid(r.id)) continue;
        if (!b3Body_IsAwake(r.id)) continue;
        const b3Vec3 v = b3Body_GetLinearVelocity(r.id);
        const b3Vec3 w = b3Body_GetAngularVelocity(r.id);
        const float mass = b3Body_GetMass(r.id);
        const float v2 = v.x * v.x + v.y * v.y + v.z * v.z;
        const float w2 = w.x * w.x + w.y * w.y + w.z * w.z;
        const float energy = 0.5f * mass * (v2 + 0.25f * r.extentSize * r.extentSize * w2);
        if (energy < minEnergy) continue;

        const b3AABB box = b3Body_ComputeAABB(r.id);
        const double dx = static_cast<double>(v.x) * stepDt;
        const double dy = static_cast<double>(v.y) * stepDt;
        const double dz = static_cast<double>(v.z) * stepDt;
        const double mn[3] = {box.lowerBound.x + std::min(0.0, dx) - pad,
                              box.lowerBound.y + std::min(0.0, dy) - pad,
                              box.lowerBound.z + std::min(0.0, dz) - pad};
        const double mx[3] = {box.upperBound.x + std::max(0.0, dx) + pad,
                              box.upperBound.y + std::max(0.0, dy) + pad,
                              box.upperBound.z + std::max(0.0, dz) + pad};
        scratch.clear();
        queryGeomAabb(*t->geom, *t->active, mn, mx, scratch);
        for (std::uint32_t idx : scratch) {
            auto& entry = bestByInst[idx];
            if (energy <= entry.energy) continue;
            entry.energy = energy;
            entry.ov.instance = idx;
            entry.ov.strikerBody = static_cast<std::uint32_t>(i);
            const InstancePrim& pr = t->geom->prims[idx];
            entry.ov.point[0] = static_cast<float>(0.5 * (pr.min[0] + pr.max[0]));
            entry.ov.point[1] = static_cast<float>(0.5 * (pr.min[1] + pr.max[1]));
            entry.ov.point[2] = static_cast<float>(0.5 * (pr.min[2] + pr.max[2]));
            entry.ov.velocity[0] = v.x;
            entry.ov.velocity[1] = v.y;
            entry.ov.velocity[2] = v.z;
        }
    }

    out.reserve(bestByInst.size());
    for (const auto& [idx, bh] : bestByInst) out.push_back(bh.ov);
    std::sort(out.begin(), out.end(), [](const InstanceOverlap& a, const InstanceOverlap& b) {
        return a.instance < b.instance;
    });
    if (deactivate && !out.empty()) {
        for (const InstanceOverlap& ov : out) setInstanceActive(body, ov.instance, false);
    }
}

void World::harvestDebris(const std::uint32_t* candidateBodies, std::size_t candidateCount,
                          const DebrisHarvestDesc& desc, std::vector<DemotedBody>& out) {
    out.clear();
    struct Cand {
        std::uint32_t body = 0;
        float priority = 0.0f;
        bool inKeep = false;
        DemotedBody rec;
    };
    std::vector<Cand> activeCands;
    std::vector<DemotedBody> toDemote;

    const float sleepLin2 = desc.sleepSpeed * desc.sleepSpeed;
    const float sleepAng2 = (desc.sleepSpeed * 2.0f) * (desc.sleepSpeed * 2.0f);
    const float keepR2 = desc.keepRadius * desc.keepRadius;
    const float nearKeepR2 = (desc.keepRadius * 0.25f) * (desc.keepRadius * 0.25f);

    auto inspect = [&](std::uint32_t slot) {
        if (!hasBody(slot)) return;
        const BodyRec& r = impl_->bodies[slot];
        if (r.fixed || r.structure != kWorld || !(r.layers & desc.layersMask) || !b3Body_IsValid(r.id)) return;
        if (b3Body_GetType(r.id) != b3_dynamicBody) return;
        const float mass = b3Body_GetMass(r.id);
        if (!(mass > 0.0f) || mass > desc.maxMass) return;

        const b3WorldTransform t = b3Body_GetTransform(r.id);
        const b3Vec3 lv = b3Body_GetLinearVelocity(r.id);
        const b3Vec3 av = b3Body_GetAngularVelocity(r.id);
        const bool awake = b3Body_IsAwake(r.id);

        DemotedBody rec;
        rec.body = slot;
        rec.pose = poseOf(t);
        put(rec.linVel, lv);
        put(rec.angVel, av);
        rec.extentSize = r.extentSize;
        rec.mass = mass;

        float d2 = 0.0f;
        if (desc.hasEye) {
            const float dx = rec.pose.p[0] - desc.eye[0];
            const float dy = rec.pose.p[1] - desc.eye[1];
            const float dz = rec.pose.p[2] - desc.eye[2];
            d2 = dx * dx + dy * dy + dz * dz;
        }
        const float v2 = lv.x * lv.x + lv.y * lv.y + lv.z * lv.z;
        const float w2 = av.x * av.x + av.y * av.y + av.z * av.z;
        const bool settled = !awake || (v2 <= sleepLin2 && w2 <= sleepAng2 && (!desc.hasEye || d2 >= nearKeepR2));
        if (settled) {
            toDemote.push_back(rec);
            return;
        }
        Cand c;
        c.body = slot;
        c.inKeep = desc.hasEye && keepR2 > 0.0f && d2 < keepR2;
        const float dist = desc.hasEye ? std::sqrt(d2) : 0.0f;
        c.priority = mass / (1.0f + dist * 0.05f);
        c.rec = rec;
        activeCands.push_back(c);
    };

    if (candidateBodies) {
        std::vector<std::uint8_t> seen(impl_->bodies.size(), 0u);
        for (std::size_t i = 0; i < candidateCount; ++i) {
            const std::uint32_t slot = candidateBodies[i];
            if (slot < seen.size() && !seen[slot]) {
                seen[slot] = 1u;
                inspect(slot);
            }
        }
    } else {
        for (std::uint32_t slot = 0; slot < static_cast<std::uint32_t>(impl_->bodies.size()); ++slot) {
            inspect(slot);
        }
    }

    if (desc.maxActive > 0 && activeCands.size() > desc.maxActive) {
        const std::size_t excess = activeCands.size() - desc.maxActive;
        std::sort(activeCands.begin(), activeCands.end(), [](const Cand& a, const Cand& b) {
            if (a.inKeep != b.inKeep) return !a.inKeep;  // outside keepRadius demotes first
            if (a.priority != b.priority) return a.priority < b.priority;
            return a.body < b.body;
        });
        for (std::size_t i = 0; i < excess; ++i) toDemote.push_back(activeCands[i].rec);
    }

    out = std::move(toDemote);
    for (const DemotedBody& d : out) removeBody(d.body);
}

std::size_t World::writeInstances(const std::uint32_t* bodies, std::size_t count, InstanceFormat fmt,
                                  const double origin[3], const float* scales, std::size_t scaleStride,
                                  const float* colors, std::size_t colorStride, float* out) const {
    return writeInstancesInterpolated(bodies, count, fmt, nullptr, origin, 1.0f, false,
                                      scales, scaleStride, colors, colorStride, out);
}

}  // namespace bro::dynamics
