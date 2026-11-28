#include "bronze_host/host_voxeldag_internal.h"

#include "bronze_host/host_rooted.h"
#include "bronze_host/native_scene_internal.h"
#include "embed/embed_object_builder.h"

#include <bromath/aabb.h>
#include <bromesh/api.h>
#include <bromesh/manipulation/normals.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

namespace bro::bronze_host::voxeldag_detail {

namespace ev = bronze::embed;
using Value = bronze::Value;

namespace {

bool readMeshArg(Value meshValIn, bromesh::MeshData& mesh) {
    const Rooted meshVal(meshValIn);
    if (const auto* md = bromesh::api::meshDataOf(meshVal)) {
        mesh = *md;
        return true;
    }
    if (!readFloatVec(ev::getProperty(meshVal, "positions"), mesh.positions) ||
        !readU32Vec(ev::getProperty(meshVal, "indices"), mesh.indices)) {
        return false;
    }
    readFloatVec(ev::getProperty(meshVal, "normals"), mesh.normals);
    readFloatVec(ev::getProperty(meshVal, "colors"), mesh.colors);
    if (mesh.normals.empty() && !mesh.positions.empty()) bromesh::computeNormals(mesh);
    return true;
}

// ── Voxelizing off the main thread ──────────────────────────────────────────
// A mesh is copied and voxelized into a brick set (bromesh: no pool) on one
// worker thread; the job's take() interns the set into the world's pool on the
// main thread, which costs what the bricks and nodes are, not the triangles.

struct VoxelizeJob {
    bromesh::MeshData mesh;
    bromesh::DagVoxelizeOptions opts;
    bromesh::DagBrickSet set;
    std::atomic<bool> done{false};
    std::atomic<bool> cancelled{false};
};

class VoxelizeWorker {
public:
    ~VoxelizeWorker() { stop(); }

    void push(std::shared_ptr<VoxelizeJob> job) {
        {
            std::lock_guard<std::mutex> lock(mu_);
            if (stopping_) return;
            queue_.push_back(std::move(job));
            if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        }
        cv_.notify_one();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            stopping_ = true;
            queue_.clear();
        }
        cv_.notify_one();
        if (thread_.joinable()) thread_.join();
        std::lock_guard<std::mutex> lock(mu_);
        stopping_ = false;
    }

private:
    void run() {
        for (;;) {
            std::shared_ptr<VoxelizeJob> job;
            {
                std::unique_lock<std::mutex> lock(mu_);
                cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_) return;
                job = std::move(queue_.front());
                queue_.pop_front();
            }
            if (!job->cancelled.load(std::memory_order_acquire)) {
                job->set = bromesh::voxelizeMeshToBricks(job->mesh, job->opts);
            }
            job->mesh = {};
            job->done.store(true, std::memory_order_release);
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<VoxelizeJob>> queue_;
    std::thread thread_;
    bool stopping_ = false;
};

VoxelizeWorker& voxelizeWorker() {
    static VoxelizeWorker w;
    return w;
}

// The pool of a world named by its scene graph's token and node id, or null
// once either is gone (no throw: a finalizer asks too).
bromesh::VoxelDagPool* poolOf(const std::weak_ptr<scene::SceneGraph::LivenessToken>& token, uint32_t nodeId) {
    auto tok = token.lock();
    if (!tok || !tok->graph) return nullptr;
    scene::SceneNode* n = tok->graph->resolveNode(nodeId);
    if (!n || n->type() != scene::SceneNode::Type::VoxelWorld) return nullptr;
    return &static_cast<scene::VoxelWorldNode*>(n)->pool();
}

struct JobHandle {
    std::shared_ptr<VoxelizeJob> job;
    Rooted world{bronze::Value{}};    // the VoxelWorld it commits into
    std::weak_ptr<scene::SceneGraph::LivenessToken> token;
    uint32_t nodeId = 0;
    // A commit take() has begun and not finished: it holds what it interned.
    std::unique_ptr<bromesh::DagBrickCommit> commit;
    bool taken = false;

    void dropCommit() {
        if (!commit) return;
        if (auto* pool = poolOf(token, nodeId)) commit->release(*pool);
        commit.reset();
    }
    ~JobHandle() {
        if (job) job->cancelled.store(true, std::memory_order_release);
        dropCommit();
    }
};

ev::HostClass g_jobClass;

void decorateJobClass(ev::ObjectBuilder& b) {
    b.accessor("ready", [](Value self, std::span<const Value>) -> Value {
        auto* h = static_cast<JobHandle*>(g_jobClass.unwrap(self));
        return ev::fromBool(h && h->job && h->job->done.load(std::memory_order_acquire));
    });
    // The archetype, interned into the pool (null before `ready`, or once
    // taken). With { budgetMs } the interning stops when that time is spent
    // and take() is null; the next take() goes on from there.
    b.def("take", 1, [](Value self, std::span<const Value> args) -> Value {
        auto* h = static_cast<JobHandle*>(g_jobClass.unwrap(self));
        if (!h || !h->job || h->taken || !h->job->done.load(std::memory_order_acquire)) return ev::null();
        scene::VoxelWorldNode* vw = nullptr;
        worldOf(h->world, "VoxelizeJob.take", &vw);
        double budgetMs = -1.0;
        if (!args.empty() && ev::isObject(args[0])) {
            const Value b = ev::getProperty(args[0], "budgetMs");
            if (ev::isNumber(b)) budgetMs = std::max(0.0, ev::toDouble(b));
        }
        if (!h->commit) h->commit = std::make_unique<bromesh::DagBrickCommit>(std::move(h->job->set));
        const auto t0 = std::chrono::steady_clock::now();
        // A slice is a few hundred interns, a few tenths of a millisecond.
        while (!h->commit->step(vw->pool(), 256)) {
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            if (budgetMs >= 0.0 && ms >= budgetMs) return ev::null();
        }
        h->taken = true;
        const uint32_t ref = h->commit->root();
        const int depth = h->commit->depth();
        vw->bumpRegionsGeneration();
        const Value out = makeArchetypeResult(vw, ref, false, depth);   // the world's hold
        h->dropCommit();
        return out;
    });
    b.def("cancel", 0, [](Value self, std::span<const Value>) -> Value {
        auto* h = static_cast<JobHandle*>(g_jobClass.unwrap(self));
        if (h && h->job) h->job->cancelled.store(true, std::memory_order_release);
        if (h) {
            h->taken = true;
            h->dropCommit();
        }
        return ev::undefined();
    });
}

}  // namespace

Value buildSdfArchetype(Value selfIn, std::span<const Value> args, bromesh::VoxelState defaultState) {
    const Rooted selfRoot(selfIn);
    scene::VoxelWorldNode* vw = nullptr;
    worldOf(selfRoot, "VoxelWorld.addArchetypeFromSdf", &vw);
    if (args.empty()) return ev::throwTypeError("addArchetypeFromSdf: shape or callback required");

    const Rooted shapeOrFn(args[0]);
    const int depth = args.size() >= 2 && ev::isNumber(args[1]) ? std::clamp(static_cast<int>(ev::toDouble(args[1])), 1, 6) : 2;
    const Rooted opts(args.size() >= 3 ? args[2] : ev::undefined());
    const bromesh::DagVoxelizeOptions dagOpts = parseVoxOpts(opts, depth, defaultState);
    const bromath::AABB3 box{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}};

    int outDepth = 0;
    uint32_t ref = bromesh::kDagNullNode;
    if (ev::isFunction(shapeOrFn)) {
        const auto sdfCb = [&](float x, float y, float z) -> float {
            Value argv[3] = {ev::fromDouble(x), ev::fromDouble(y), ev::fromDouble(z)};
            const ev::CallResult r = ev::call(shapeOrFn, ev::undefined(), argv);
            if (r.thrown) ev::throwValue(r.value);
            return ev::isNumber(r.value) ? static_cast<float>(ev::toDouble(r.value)) : 1.0f;
        };
        ref = bromesh::voxelizeSdfToDag(vw->pool(), sdfCb, box, dagOpts, &outDepth);
        // Re-validate node liveness in case the JS SDF callback destroyed the scene/node.
        vw = nullptr;
        worldOf(selfRoot, "VoxelWorld.addArchetypeFromSdf", &vw);
    } else if (ev::isObject(shapeOrFn)) {
        auto fn = buildAnalyticSdf(shapeOrFn);
        ref = bromesh::voxelizeSdfToDag(vw->pool(), fn, box, dagOpts, &outDepth);
    } else {
        return ev::throwTypeError("addArchetypeFromSdf: expected shape object or (x,y,z)=>dist function");
    }

    vw->bumpRegionsGeneration();
    return makeArchetypeResult(vw, ref, false, outDepth);
}

Value js_addArchetypeFromMesh(Value self, std::span<const Value> args) {
    scene::VoxelWorldNode* vw = nullptr;
    worldOf(self, "VoxelWorld.addArchetypeFromMesh", &vw);
    if (args.empty() || !ev::isObject(args[0])) {
        return ev::throwTypeError("addArchetypeFromMesh: expected Mesh or { positions, indices }");
    }
    const Rooted meshVal(args[0]);
    bromesh::MeshData mesh;
    if (!readMeshArg(meshVal, mesh)) {
        return ev::throwTypeError("addArchetypeFromMesh: positions and indices required");
    }
    const int depth = args.size() >= 2 && ev::isNumber(args[1]) ? std::clamp(static_cast<int>(ev::toDouble(args[1])), 1, 6) : 2;
    const Rooted opts(args.size() >= 3 ? args[2] : ev::undefined());
    const bromesh::DagVoxelizeOptions dagOpts = parseVoxOpts(opts, depth, bromesh::VoxelState::Solid);
    int outDepth = 0;
    const uint32_t ref = bromesh::voxelizeMeshToDag(vw->pool(), mesh, dagOpts, &outDepth);
    vw->bumpRegionsGeneration();
    return makeArchetypeResult(vw, ref, false, outDepth);
}

Value js_addArchetypeFromMeshLater(Value selfIn, std::span<const Value> args) {
    const Rooted self(selfIn);
    scene::VoxelWorldNode* vw = nullptr;
    worldOf(self, "VoxelWorld.addArchetypeFromMeshLater", &vw);
    if (args.empty() || !ev::isObject(args[0])) {
        return ev::throwTypeError("addArchetypeFromMeshLater: expected Mesh or { positions, indices }");
    }
    const Rooted meshVal(args[0]);
    const Rooted opts(args.size() >= 3 ? args[2] : ev::undefined());
    const int depth = args.size() >= 2 && ev::isNumber(args[1]) ? std::clamp(static_cast<int>(ev::toDouble(args[1])), 1, 6) : 2;
    auto job = std::make_shared<VoxelizeJob>();
    if (!readMeshArg(meshVal, job->mesh)) {
        return ev::throwTypeError("addArchetypeFromMeshLater: positions and indices required");
    }
    job->opts = parseVoxOpts(opts, depth, bromesh::VoxelState::Solid);
    voxelizeWorker().push(job);
    auto h = std::make_unique<JobHandle>();
    h->job = std::move(job);
    h->world.set(self);
    const auto* wh = static_cast<WorldHandle*>(g_worldClass.unwrap(self));
    h->token = wh->token;
    h->nodeId = wh->nodeId;
    return g_jobClass.make(
        h.release(), [](void* p) { delete static_cast<JobHandle*>(p); }, ev::Finalize::Deferred);
}

Value js_addArchetypeFromVox(Value self, std::span<const Value> args) {
    scene::VoxelWorldNode* vw = nullptr;
    worldOf(self, "VoxelWorld.addArchetypeFromVox", &vw);
    if (args.empty()) return ev::throwTypeError("addArchetypeFromVox: expected Uint8Array or ArrayBuffer");
    const Rooted bufVal(args[0]);
    std::vector<uint8_t> bytes;
    if (auto ti = ev::typedArrayInfo(bufVal); ti && ti.data) {
        bytes.resize(ti.byteLength);
        std::memcpy(bytes.data(), ti.data, ti.byteLength);
    } else if (auto ab = ev::arrayBufferInfo(bufVal); ab && ab.data) {
        bytes.resize(ab.byteLength);
        std::memcpy(bytes.data(), ab.data, ab.byteLength);
    } else {
        return ev::throwTypeError("addArchetypeFromVox: expected Uint8Array or ArrayBuffer");
    }
    const bromesh::DagVoxelizeOptions opts = parseVoxOpts(args.size() >= 2 ? args[1] : ev::undefined(), 2, bromesh::VoxelState::Solid);
    int outDepth = 0;
    const uint32_t ref = bromesh::loadVoxToDag(vw->pool(), bytes.data(), bytes.size(), &outDepth, opts.roughness);
    vw->bumpRegionsGeneration();
    return makeArchetypeResult(vw, ref, false, outDepth);
}

Value js_addArchetypeFromBox(Value self, std::span<const Value> args) {
    scene::VoxelWorldNode* vw = nullptr;
    worldOf(self, "VoxelWorld.addArchetypeFromBox", &vw);

    float rgba[4] = {0.75f, 0.75f, 0.75f, 1.0f};
    if (!args.empty()) {
        const Rooted cval(args[0]);
        parseColorValue(cval, rgba[0], rgba[1], rgba[2], rgba[3]);
    }
    const int depth = args.size() >= 2 && ev::isNumber(args[1]) ? std::clamp(static_cast<int>(ev::toDouble(args[1])), 0, 4) : 1;
    const Rooted opts(args.size() >= 3 ? args[2] : ev::undefined());
    const bromesh::VoxelState state = parseStateOpt(opts, bromesh::VoxelState::Solid);
    const float roughness = static_cast<float>(std::clamp(numberOr(opts, "roughness", 0.8), 0.04, 1.0));
    const float emissive = static_cast<float>(std::clamp(numberOr(opts, "emissive", 0.0), 0.0, 1.0));

    if (depth == 0) {
        uint32_t ref = bromesh::kDagNullNode;
        if (state == bromesh::VoxelState::Carve) {
            ref = vw->pool().internBrick(0u, 0u, 0xFFFFFFFFu, 0xFFFFFFFFu, {});
        } else {
            const uint32_t cPack = bromesh::dag_pack::packRgba8(rgba[0], rgba[1], rgba[2], rgba[3]);
            std::vector<bromesh::DagVoxelAttr> vattrs;
            vattrs.reserve(64);
            for (int lz = 0; lz < 4; ++lz) {
                for (int ly = 0; ly < 4; ++ly) {
                    for (int lx = 0; lx < 4; ++lx) {
                        float nx = (lx == 0) ? -1.0f : (lx == 3 ? 1.0f : 0.0f);
                        float ny = (ly == 0) ? -1.0f : (ly == 3 ? 1.0f : 0.0f);
                        float nz = (lz == 0) ? -1.0f : (lz == 3 ? 1.0f : 0.0f);
                        if (nx == 0.0f && ny == 0.0f && nz == 0.0f) ny = 1.0f;
                        vattrs.push_back({cPack, bromesh::dag_pack::packNormalMat(nx, ny, nz, roughness, emissive)});
                    }
                }
            }
            ref = vw->pool().internBrick(0xFFFFFFFFu, 0xFFFFFFFFu, 0u, 0u, vattrs);
        }
        vw->bumpRegionsGeneration();
        return makeArchetypeResult(vw, ref, true, 0);
    }

    bromesh::DagVoxelizeOptions dagOpts;
    dagOpts.resolution = 4 << depth;
    dagOpts.state = state;
    dagOpts.roughness = roughness;
    dagOpts.fillInterior = true;
    for (int k = 0; k < 4; ++k) dagOpts.defaultColor[k] = rgba[k];
    int outDepth = 0;
    const uint32_t ref = bromesh::voxelizeSdfToDag(
        vw->pool(),
        [](float x, float y, float z) {
            return std::max(std::abs(x), std::max(std::abs(y), std::abs(z))) - 0.92f;
        },
        bromath::AABB3{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}},
        dagOpts,
        &outDepth);
    vw->bumpRegionsGeneration();
    return makeArchetypeResult(vw, ref, false, outDepth);
}

void installVoxelDagJobClass() {
    g_jobClass.install("VoxelizeJob", 0, nullptr, decorateJobClass, /*global=*/false);
}

void stopVoxelizeWorker() {
    voxelizeWorker().stop();
}

}  // namespace bro::bronze_host::voxeldag_detail
