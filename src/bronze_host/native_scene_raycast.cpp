// native_scene_raycast.cpp — Hardware GPU (SceneRayWorld) & CPU fallback batch
// raycasting on SceneGraph (`scene.raycastBatch` and `scene.raycastTensor`).
#include "bronze_host/native_scene_internal.h"
#include "bronze_host/host_extensions.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_kernel_gpu.h"
#include "bronze_host/host_shared_tensor.h"
#include "bronze_host/host_tensor_gpu_bridge.h"
#include "embed/embed_typed_array.h"
#include "render/vulkan_compute.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/mesh_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/scene_gpu_mesh_readback.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"

#include <brokernel/api.h>
#include <bromath/mat.h>
#include <bromath/vec.h>
#include <bromesh/analysis/bvh.h>
#include <bromesh/analysis/raycast.h>
#include <brotensor/api.h>
#include <brotensor/runtime.h>
#include <brotensor/tensor.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace bro::bronze_host {

namespace {

bool readDoubles3N(Value v, std::vector<double>& out) {
    out.clear();
    if (auto* t = brotensor::api::getTensorFromHandle(v)) {
        if (t->dtype != brotensor::Dtype::FP32 || (t->cols != 3 && t->cols != 4)) return false;
        const int rows = t->rows;
        const int cols = t->cols;
        if (rows <= 0) return true;
        const std::vector<float> host = t->to_host_vector();
        out.resize(static_cast<size_t>(rows) * 3u);
        for (int i = 0; i < rows; ++i) {
            out[static_cast<size_t>(i) * 3u + 0u] = static_cast<double>(host[static_cast<size_t>(i) * cols + 0u]);
            out[static_cast<size_t>(i) * 3u + 1u] = static_cast<double>(host[static_cast<size_t>(i) * cols + 1u]);
            out[static_cast<size_t>(i) * 3u + 2u] = static_cast<double>(host[static_cast<size_t>(i) * cols + 2u]);
        }
        return true;
    }
    if (ev::isTypedArray(v)) {
        const auto info = ev::typedArrayInfo(v);
        if (!info.data) return info.elementCount == 0;
        out.resize(info.elementCount);
        if (info.elementKind == ev::elements::Float64) {
            std::memcpy(out.data(), info.data, info.elementCount * sizeof(double));
            return true;
        }
        if (info.elementKind == ev::elements::Float32) {
            const auto* p = reinterpret_cast<const float*>(info.data);
            for (uint32_t i = 0; i < info.elementCount; ++i) out[i] = static_cast<double>(p[i]);
            return true;
        }
        return false;
    }
    return readSceneDoubles(v, out);
}

bool readFloats3N(Value v, std::vector<float>& out) {
    out.clear();
    if (auto* t = brotensor::api::getTensorFromHandle(v)) {
        if (t->dtype != brotensor::Dtype::FP32 || (t->cols != 3 && t->cols != 4)) return false;
        const int rows = t->rows;
        const int cols = t->cols;
        if (rows <= 0) return true;
        const std::vector<float> host = t->to_host_vector();
        out.resize(static_cast<size_t>(rows) * 3u);
        for (int i = 0; i < rows; ++i) {
            out[static_cast<size_t>(i) * 3u + 0u] = host[static_cast<size_t>(i) * cols + 0u];
            out[static_cast<size_t>(i) * 3u + 1u] = host[static_cast<size_t>(i) * cols + 1u];
            out[static_cast<size_t>(i) * 3u + 2u] = host[static_cast<size_t>(i) * cols + 2u];
        }
        return true;
    }
    if (ev::isTypedArray(v)) {
        const auto info = ev::typedArrayInfo(v);
        if (!info.data) return info.elementCount == 0;
        out.resize(info.elementCount);
        if (info.elementKind == ev::elements::Float32) {
            std::memcpy(out.data(), info.data, info.elementCount * sizeof(float));
            return true;
        }
        if (info.elementKind == ev::elements::Float64) {
            const auto* p = reinterpret_cast<const double*>(info.data);
            for (uint32_t i = 0; i < info.elementCount; ++i) out[i] = static_cast<float>(p[i]);
            return true;
        }
        return false;
    }
    std::vector<double> tmp;
    if (!readSceneDoubles(v, tmp)) return false;
    out.resize(tmp.size());
    for (size_t i = 0; i < tmp.size(); ++i) out[i] = static_cast<float>(tmp[i]);
    return true;
}

}  // namespace

void raycastSceneSingleCpu(scene::SceneGraph& g, const bromath::Vec3& o, const bromath::Vec3& d,
                           float maxDist, float out9[9]) {
    float bestDist = maxDist;
    bool hitAny = false;
    bromath::Vec3 bestPt{0, 0, 0};
    bromath::Vec3 bestN{0, 1, 0};
    uint32_t bestNodeId = 0;
    float bestTrans = 0.0f;
    render::VulkanCompute* compute = g.renderer().vulkanCompute();

    auto walk = [&](auto&& self, scene::SceneNode* node) -> void {
        if (!node || !node->visible()) return;
        if (node->type() == scene::SceneNode::Type::Mesh) {
            auto* mn = static_cast<scene::MeshNode*>(node);
            bromesh::MeshData gpuMesh;
            bromesh::MeshBVH gpuBvh;
            const bromesh::MeshData* mdPtr = nullptr;
            const bromesh::MeshBVH* bvhPtr = nullptr;
            if (mn->externalVertexBuffer() && scene::readGpuMeshNodeGeometry(*mn, compute, gpuMesh)) {
                gpuBvh = bromesh::MeshBVH::build(gpuMesh);
                mdPtr = &gpuMesh;
                bvhPtr = &gpuBvh;
            } else {
                const bromesh::MeshData& md = mn->mesh();
                if (!md.positions.empty() && !md.indices.empty()) {
                    mdPtr = &md;
                    bvhPtr = &mn->bvh();
                }
            }
            if (mdPtr && bvhPtr) {
                const bromath::Mat4& wm = mn->worldMatrix();
                const bromath::Mat4 inv = bromath::minverse(wm);
                const bromath::Vec3 lo = bromath::mtransformPoint(inv, o);
                bromath::Vec3 ld = bromath::mtransformDir(inv, d);
                const float ldLen = bromath::vlen(ld);
                if (ldLen > 1e-6f) {
                    ld = ld * (1.0f / ldLen);
                    const bromesh::RayHit h = bvhPtr->raycast(*mdPtr, &lo.x, &ld.x, bestDist * ldLen);
                    if (h.hit) {
                        const float wd = h.distance / ldLen;
                        if (wd > 1e-3f && wd < bestDist) {
                            bestDist = wd;
                            bestPt = o + d * wd;
                            bromath::Vec3 wn = bromath::mtransformDir(wm, {h.normal[0], h.normal[1], h.normal[2]});
                            const float nl = bromath::vlen(wn);
                            bestN = nl > 1e-5f ? (wn * (1.0f / nl)) : bromath::Vec3{0, 1, 0};
                            bestNodeId = mn->id();
                            bestTrans = mn->color()[3] < 0.92f ? 0.45f : 0.0f;
                            hitAny = true;
                        }
                    }
                }
            }
        } else if (node->type() == scene::SceneNode::Type::InstancedMesh) {
            auto* im = static_cast<scene::InstancedMeshNode*>(node);
            const bromesh::MeshData& md = im->mesh().empty() && im->hasLods() ? im->lods()[0].mesh : im->mesh();
            if (!md.positions.empty() && !md.indices.empty() && im->instanceCount() > 0) {
                const bromesh::MeshBVH& bvh = im->mesh().empty() && im->hasLods() ? im->lod0Bvh() : im->bvh();
                auto testRow = [&](const float rows[12]) {
                    bromath::Mat4 il = bromath::midentity();
                    il.at(0, 0) = rows[0]; il.at(0, 1) = rows[1]; il.at(0, 2) = rows[2]; il.at(0, 3) = rows[3];
                    il.at(1, 0) = rows[4]; il.at(1, 1) = rows[5]; il.at(1, 2) = rows[6]; il.at(1, 3) = rows[7];
                    il.at(2, 0) = rows[8]; il.at(2, 1) = rows[9]; il.at(2, 2) = rows[10]; il.at(2, 3) = rows[11];
                    const bromath::Mat4 wm = bromath::mmul(im->worldMatrix(), il);
                    const bromath::Mat4 inv = bromath::minverse(wm);
                    const bromath::Vec3 lo = bromath::mtransformPoint(inv, o);
                    bromath::Vec3 ld = bromath::mtransformDir(inv, d);
                    const float ldLen = bromath::vlen(ld);
                    if (ldLen > 1e-6f) {
                        ld = ld * (1.0f / ldLen);
                        const bromesh::RayHit h = bvh.raycast(md, &lo.x, &ld.x, bestDist * ldLen);
                        if (h.hit) {
                            const float wd = h.distance / ldLen;
                            if (wd > 1e-3f && wd < bestDist) {
                                bestDist = wd;
                                bestPt = o + d * wd;
                                bromath::Vec3 wn = bromath::mtransformDir(wm, {h.normal[0], h.normal[1], h.normal[2]});
                                const float nl = bromath::vlen(wn);
                                bestN = nl > 1e-5f ? (wn * (1.0f / nl)) : bromath::Vec3{0, 1, 0};
                                bestNodeId = im->id();
                                bestTrans = im->color()[3] < 0.92f ? 0.45f : 0.0f;
                                hitAny = true;
                            }
                        }
                    }
                };
                if (im->instanceRowsBuffer() != nullptr) {
                    std::vector<std::array<float, 12>> gpuRows;
                    if (scene::readGpuInstancedRows(*im, compute, 1024u, gpuRows)) {
                        for (const auto& r : gpuRows) testRow(r.data());
                    }
                } else if (!im->instanceData().empty()) {
                    const size_t nInst = std::min<size_t>(im->instanceCount(), 1024u);
                    for (size_t i = 0; i < nInst; ++i) {
                        float rows[12];
                        if (im->instanceRows(i, rows)) testRow(rows);
                    }
                }
            }
        } else if (node->type() == scene::SceneNode::Type::VoxelWorld) {
            auto* vw = static_cast<scene::VoxelWorldNode*>(node);
            scene::VoxelWorldNode::VoxelRayHit vh;
            if (vw->raycast(o, d, bestDist, vh) && vh.distance > 1e-3f && vh.distance < bestDist) {
                bestDist = vh.distance;
                bestPt = {vh.point[0], vh.point[1], vh.point[2]};
                bestN = {vh.normal[0], vh.normal[1], vh.normal[2]};
                bestNodeId = vw->id();
                bestTrans = vh.transmission;
                hitAny = true;
            }
        } else if (node->type() == scene::SceneNode::Type::GaussianSplat) {
            auto* sn = static_cast<scene::GaussianSplatNode*>(node);
            if (sn->raytraceProxy() && !sn->proxyMesh().empty()) {
                const bromath::Mat4& wm = sn->worldMatrix();
                const bromath::Mat4 inv = bromath::minverse(wm);
                const bromath::Vec3 lo = bromath::mtransformPoint(inv, o);
                bromath::Vec3 ld = bromath::mtransformDir(inv, d);
                const float ldLen = bromath::vlen(ld);
                if (ldLen > 1e-6f) {
                    ld = ld * (1.0f / ldLen);
                    const bromesh::RayHit h = sn->proxyBvh().raycast(sn->proxyMesh(), &lo.x, &ld.x, bestDist * ldLen);
                    if (h.hit) {
                        const float wd = h.distance / ldLen;
                        if (wd > 1e-3f && wd < bestDist) {
                            bestDist = wd;
                            bestPt = o + d * wd;
                            bromath::Vec3 wn = bromath::mtransformDir(wm, {h.normal[0], h.normal[1], h.normal[2]});
                            const float nl = bromath::vlen(wn);
                            bestN = nl > 1e-5f ? (wn * (1.0f / nl)) : bromath::Vec3{0, 1, 0};
                            bestNodeId = sn->id();
                            bestTrans = 0.0f;
                            hitAny = true;
                        }
                    }
                }
            }
        }
        for (auto* ch : node->children()) self(self, ch);
    };
    if (g.root()) walk(walk, g.root());

    if (hitAny) {
        out9[0] = bestDist;
        out9[1] = bestPt.x; out9[2] = bestPt.y; out9[3] = bestPt.z;
        out9[4] = bestN.x;  out9[5] = bestN.y;  out9[6] = bestN.z;
        out9[7] = static_cast<float>(bestNodeId);
        out9[8] = bestTrans;
    } else {
        out9[0] = -1.0f;
        out9[1] = out9[2] = out9[3] = 0.0f;
        out9[4] = 0.0f; out9[5] = 1.0f; out9[6] = 0.0f;
        out9[7] = 0.0f;
        out9[8] = 0.0f;
    }
}

Value sgRaycastBatch(Value self, std::span<const Value> a) {
    if (a.size() < 2 || ev::isUndefined(a[0]) || ev::isUndefined(a[1])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastBatch: expects (origins, directions, maxDistance?, out?, options?)");
    }
    const ev::Persistent selfP(self);
    const ev::Persistent origP(a[0]);
    const ev::Persistent dirP(a[1]);
    const ev::Persistent maxP(a.size() >= 3 ? a[2] : ev::undefined());
    const ev::Persistent outP(a.size() >= 4 ? a[3] : ev::undefined());
    const ev::Persistent optP(a.size() >= 5 ? a[4] : ev::undefined());

    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastBatch: invalid scene");
    g->rebaseOrigins();

    std::vector<double> origins;
    std::vector<float> dirs;
    if (!readDoubles3N(origP.get(), origins) || !readFloats3N(dirP.get(), dirs)) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastBatch: invalid origins or directions");
    }
    size_t count = std::min(origins.size() / 3, dirs.size() / 3);

    float sharedMax = 1000.0f;
    std::vector<float> maxList;
    size_t maxStride = 0;
    if (ev::isNumber(maxP.get())) {
        sharedMax = static_cast<float>(std::max(0.0, ev::toDouble(maxP.get())));
    } else if (!ev::isUndefined(maxP.get()) && !ev::isNull(maxP.get())) {
        if (!readFloats3N(maxP.get(), maxList)) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastBatch: invalid maxDistance");
        }
        count = std::min(count, maxList.size());
        maxStride = 1;
    }

    uint32_t mask = 1u;  // kMaskVisible
    bool forceCpu = false;
    if (ev::isObject(optP.get())) {
        Value mv = ev::getProperty(optP.get(), "mask");
        if (ev::isNumber(mv)) mask = static_cast<uint32_t>(std::max(0.0, ev::toDouble(mv)));
        forceCpu = ev::toBool(ev::getProperty(optP.get(), "cpu"));
    }

    const float* maxPtr = maxStride ? maxList.data() : &sharedMax;
    const bool hasOut = !ev::isUndefined(outP.get()) && !ev::isNull(outP.get());
    auto outKbuf = hasOut ? brokernel::api::bufferOf(outP.get()) : nullptr;

    if (outKbuf) {
        const size_t maxOut = outKbuf->bytes() / (9 * sizeof(float));
        count = std::min(count, maxOut);
        if (count == 0) return ev::fromDouble(0.0);
        std::vector<float> tmp(count * 9);
        const bool usedGpu = !forceCpu && g->renderer().hasGpuRayWorld() &&
                             g->renderer().raycastBatchGpu(origins.data(), dirs.data(), maxPtr, maxStride,
                                                           count, mask, tmp.data(), nullptr);
        if (!usedGpu) {
            for (size_t i = 0; i < count; ++i) {
                bromath::Vec3 o{static_cast<float>(origins[i * 3]), static_cast<float>(origins[i * 3 + 1]),
                                static_cast<float>(origins[i * 3 + 2])};
                bromath::Vec3 d = bromath::vnorm({dirs[i * 3], dirs[i * 3 + 1], dirs[i * 3 + 2]});
                raycastSceneSingleCpu(*g, o, d, maxPtr[maxStride ? i : 0], tmp.data() + i * 9);
            }
        }
        std::string err;
        if (!outKbuf->write(0, tmp.data(), tmp.size() * sizeof(float), &err)) {
            return ev::throwError("bro.scene.SceneGraph.prototype.raycastBatch: " + err);
        }
        size_t hits = 0;
        for (size_t i = 0; i < count; ++i) if (tmp[i * 9] >= 0.0f) ++hits;
        return ev::fromDouble(static_cast<double>(hits));
    }

    std::vector<float> hits9(count * 9);
    if (count > 0) {
        const bool usedGpu = !forceCpu && g->renderer().hasGpuRayWorld() &&
                             g->renderer().raycastBatchGpu(origins.data(), dirs.data(), maxPtr, maxStride,
                                                           count, mask, hits9.data(), nullptr);
        if (!usedGpu) {
            for (size_t i = 0; i < count; ++i) {
                bromath::Vec3 o{static_cast<float>(origins[i * 3]), static_cast<float>(origins[i * 3 + 1]),
                                static_cast<float>(origins[i * 3 + 2])};
                bromath::Vec3 d = bromath::vnorm({dirs[i * 3], dirs[i * 3 + 1], dirs[i * 3 + 2]});
                raycastSceneSingleCpu(*g, o, d, maxPtr[maxStride ? i : 0], hits9.data() + i * 9);
            }
        }
    }

    if (!hasOut) {
        Value arr = ev::createTypedArray(ev::elements::Float32, static_cast<uint32_t>(count * 9));
        if (count > 0) {
            ev::fillTypedArray(arr, {reinterpret_cast<const uint8_t*>(hits9.data()), hits9.size() * sizeof(float)});
        }
        return arr;
    }

    if (!ev::isTypedArray(outP.get())) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastBatch: out must be Float32Array, Float64Array, or KernelBuffer");
    }
    const auto oi = ev::typedArrayInfo(outP.get());
    count = std::min<size_t>(count, oi.elementCount / 9);
    size_t hitCount = 0;
    if (oi.elementKind == ev::elements::Float32 && oi.data) {
        std::memcpy(oi.data, hits9.data(), count * 9 * sizeof(float));
    } else if (oi.elementKind == ev::elements::Float64 && oi.data) {
        auto* dst = reinterpret_cast<double*>(oi.data);
        for (size_t i = 0; i < count * 9; ++i) dst[i] = static_cast<double>(hits9[i]);
    } else if (count > 0) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastBatch: out must be Float32Array or Float64Array");
    }
    for (size_t i = 0; i < count; ++i) if (hits9[i * 9] >= 0.0f) ++hitCount;
    return ev::fromDouble(static_cast<double>(hitCount));
}

Value sgRaycastTensor(Value self, std::span<const Value> a) {
    if (a.size() < 2 || ev::isUndefined(a[0]) || ev::isUndefined(a[1])) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: expects (origins, directions, maxDistance?, outTensor?, options?)");
    }
    ensureTensorApi();
    const ev::Persistent selfP(self);
    const ev::Persistent origP(a[0]);
    const ev::Persistent dirP(a[1]);
    const ev::Persistent maxP(a.size() >= 3 ? a[2] : ev::undefined());
    const ev::Persistent outP(a.size() >= 4 ? a[3] : ev::undefined());
    const ev::Persistent optP(a.size() >= 5 ? a[4] : ev::undefined());

    auto* g = unwrapSceneGraph(selfP.get());
    if (!g) return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: invalid scene");
    g->rebaseOrigins();

    uint32_t mask = 1u;
    bool forceCpu = false;
    bool maskValidW = false;
    if (ev::isObject(optP.get())) {
        Value mv = ev::getProperty(optP.get(), "mask");
        if (ev::isNumber(mv)) mask = static_cast<uint32_t>(std::max(0.0, ev::toDouble(mv)));
        forceCpu = ev::toBool(ev::getProperty(optP.get(), "cpu"));
        maskValidW = ev::toBool(ev::getProperty(optP.get(), "maskValidW"));
    }

    // Pure GPU-to-GPU fast path: read (N, 3)/(N, 4) FP32 GPU tensors directly into
    // `rt_query_tensor` and write `(N, 4)` output straight into VRAM with zero PCIe readback.
    brotensor::Tensor* origT = brotensor::api::getTensorFromHandle(origP.get());
    brotensor::Tensor* dirT = brotensor::api::getTensorFromHandle(dirP.get());
    if (!forceCpu && g->renderer().hasGpuRayWorld() &&
        origT && dirT &&
        origT->dtype == brotensor::Dtype::FP32 && dirT->dtype == brotensor::Dtype::FP32 &&
        (origT->cols == 3 || origT->cols == 4) && (dirT->cols == 3 || dirT->cols == 4) &&
        origT->device.is_gpu() && dirT->device.is_gpu()) {
        const size_t count = std::min(static_cast<size_t>(std::max(origT->rows, 0)),
                                      static_cast<size_t>(std::max(dirT->rows, 0)));
        if (count == 0) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: at least 1 ray is required");
        }

        render::VulkanCompute* compute = g->renderer().vulkanCompute();
        render::VulkanContext* vkCtx = engineVulkanContext();
        if (compute && compute->available() && vkCtx) {
            float sharedMax = 100.0f;
            brotensor::Tensor* maxT = nullptr;
            std::vector<float> maxHostList;
            bool maxIsList = false;
            if (ev::isNumber(maxP.get())) {
                sharedMax = static_cast<float>(std::max(1e-4, ev::toDouble(maxP.get())));
            } else if (!ev::isUndefined(maxP.get()) && !ev::isNull(maxP.get())) {
                if (auto* mt = brotensor::api::getTensorFromHandle(maxP.get())) {
                    if (mt->dtype != brotensor::Dtype::FP32 ||
                        static_cast<size_t>(std::max(mt->rows, 0)) * static_cast<size_t>(std::max(mt->cols, 0)) < count) {
                        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: invalid maxDistance tensor");
                    }
                    maxT = mt;
                } else {
                    if (!readFloats3N(maxP.get(), maxHostList) || maxHostList.size() < count) {
                        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: invalid maxDistance array");
                    }
                    maxIsList = true;
                }
            }

            brotensor::Tensor* outT = nullptr;
            const bool hasOutArg = !ev::isUndefined(outP.get()) && !ev::isNull(outP.get());
            if (hasOutArg) {
                outT = brotensor::api::getTensorFromHandle(outP.get());
                if (!outT || outT->dtype != brotensor::Dtype::FP32 ||
                    outT->rows != static_cast<int>(count) || outT->cols != 4) {
                    return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: outTensor must be an (N, 4) FP32 GpuTensor matching ray count");
                }
            }

            // Ensure any pending brotensor writes on the source tensors are visible to the engine Vulkan queue.
            brotensor::sync(origT->device);
            if (dirT->device != origT->device) brotensor::sync(dirT->device);
            if (maxT && maxT->device.is_gpu() && maxT->device != origT->device) brotensor::sync(maxT->device);

            auto resolveInputBuf = [&](const brotensor::Tensor& t, size_t nbytes, std::string& err)
                -> std::shared_ptr<render::ComputeBuffer> {
                if (auto shared = lookupSharedComputeBufferForTensor(t)) return shared;
                auto tmp = compute->createBuffer(nbytes);
                if (!tmp) return nullptr;
                compute->flush();
                if (!copyTensorToComputeBuffer(vkCtx, t, *tmp, 0, nbytes, &err)) return nullptr;
                return tmp;
            };

            std::string gpuErr;
            const size_t origBytes = count * static_cast<size_t>(origT->cols) * sizeof(float);
            const size_t dirBytes = count * static_cast<size_t>(dirT->cols) * sizeof(float);
            const size_t outBytes = count * 4u * sizeof(float);
            auto origCb = resolveInputBuf(*origT, origBytes, gpuErr);
            auto dirCb = origCb ? resolveInputBuf(*dirT, dirBytes, gpuErr) : nullptr;
            std::shared_ptr<render::ComputeBuffer> maxCb;
            if (origCb && dirCb && maxT) {
                maxCb = resolveInputBuf(*maxT, count * sizeof(float), gpuErr);
            } else if (origCb && dirCb && maxIsList) {
                maxCb = compute->createBuffer(count * sizeof(float));
                if (maxCb && !compute->write(*maxCb, 0, maxHostList.data(), count * sizeof(float))) {
                    maxCb.reset();
                }
            }

            if (origCb && dirCb && (!maxT && !maxIsList ? true : (maxCb != nullptr))) {
                if (hasOutArg) {
                    std::shared_ptr<render::ComputeBuffer> outCb = lookupSharedComputeBufferForTensor(*outT);
                    const bool directOut = (outCb != nullptr);
                    if (!directOut) outCb = compute->createBuffer(outBytes);
                    // Flush any queued VulkanCompute buffer zero-fills / dispatches so they
                    // run strictly before SceneRayWorld::raycastTensorGpu submits.
                    compute->flush();
                    if (outCb && g->renderer().raycastTensorGpu(*origCb, static_cast<uint32_t>(origT->cols),
                                                                *dirCb, static_cast<uint32_t>(dirT->cols),
                                                                maxCb.get(), sharedMax, count, mask, maskValidW, *outCb)) {
                        if (directOut || copyComputeBufferToTensor(vkCtx, *outCb, 0, *outT, outBytes, &gpuErr)) {
                            return outP.get();
                        }
                    }
                } else {
                    SharedTensorAllocation alloc;
                    if (createZeroCopySharedTensor(static_cast<int>(count), 4, brotensor::Dtype::FP32,
                                                   origT->device, alloc, &gpuErr) &&
                        alloc.computeBuffer) {
                        compute->flush();
                        if (g->renderer().raycastTensorGpu(*origCb, static_cast<uint32_t>(origT->cols),
                                                           *dirCb, static_cast<uint32_t>(dirT->cols),
                                                           maxCb.get(), sharedMax, count, mask, maskValidW,
                                                           *alloc.computeBuffer)) {
                            return alloc.tensorJs;
                        }
                    }
                    auto outCb = compute->createBuffer(outBytes);
                    compute->flush();
                    if (outCb && g->renderer().raycastTensorGpu(*origCb, static_cast<uint32_t>(origT->cols),
                                                                *dirCb, static_cast<uint32_t>(dirT->cols),
                                                                maxCb.get(), sharedMax, count, mask, maskValidW, *outCb)) {
                        brotensor::Tensor outGpu = brotensor::Tensor::empty_on(
                            origT->device, static_cast<int>(count), 4, brotensor::Dtype::FP32);
                        if (copyComputeBufferToTensor(vkCtx, *outCb, 0, outGpu, outBytes, &gpuErr)) {
                            return brotensor::api::createGpuTensorValue(std::move(outGpu));
                        }
                    }
                }
            }
        }
    }

    std::vector<double> origins;
    std::vector<float> dirs;
    std::vector<float> origValidW;
    if (maskValidW && origT && origT->dtype == brotensor::Dtype::FP32 && origT->cols == 4 && origT->rows > 0) {
        const std::vector<float> host = origT->to_host_vector();
        origValidW.resize(static_cast<size_t>(origT->rows));
        for (int i = 0; i < origT->rows; ++i) origValidW[static_cast<size_t>(i)] = host[static_cast<size_t>(i) * 4u + 3u];
    }
    if (!readDoubles3N(origP.get(), origins) || !readFloats3N(dirP.get(), dirs)) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: invalid origins or directions (expected Float32Array/Array or (N,3)/(N,4) FP32 GpuTensor)");
    }
    const size_t count = std::min(origins.size() / 3, dirs.size() / 3);
    if (count == 0) {
        return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: at least 1 ray is required");
    }

    float sharedMax = 100.0f;
    std::vector<float> maxList;
    size_t maxStride = 0;
    if (ev::isNumber(maxP.get())) {
        sharedMax = static_cast<float>(std::max(1e-4, ev::toDouble(maxP.get())));
    } else if (!ev::isUndefined(maxP.get()) && !ev::isNull(maxP.get())) {
        // A tensor holds one distance a ray (its first column), as the GPU path reads it.
        if (auto* mt = brotensor::api::getTensorFromHandle(maxP.get())) {
            if (mt->dtype != brotensor::Dtype::FP32 || mt->rows <= 0 || mt->cols <= 0 ||
                static_cast<size_t>(mt->rows) < count) {
                return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: invalid maxDistance tensor");
            }
            const std::vector<float> host = mt->to_host_vector();
            maxList.resize(static_cast<size_t>(mt->rows));
            for (int i = 0; i < mt->rows; ++i) {
                maxList[static_cast<size_t>(i)] = host[static_cast<size_t>(i) * static_cast<size_t>(mt->cols)];
            }
        } else if (!readFloats3N(maxP.get(), maxList) || maxList.size() < count) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: invalid maxDistance array");
        }
        maxStride = 1;
    }

    const float* maxPtr = maxStride ? maxList.data() : &sharedMax;
    std::vector<float> hits9(count * 9u);
    const bool usedGpu = !forceCpu && g->renderer().hasGpuRayWorld() &&
                         g->renderer().raycastBatchGpu(origins.data(), dirs.data(), maxPtr, maxStride,
                                                       count, mask, hits9.data(), nullptr);
    if (!usedGpu) {
        for (size_t i = 0; i < count; ++i) {
            if (!origValidW.empty() && origValidW[i] <= 0.0f) {
                hits9[i * 9u] = -1.0f;
                continue;
            }
            bromath::Vec3 o{static_cast<float>(origins[i * 3]), static_cast<float>(origins[i * 3 + 1]),
                            static_cast<float>(origins[i * 3 + 2])};
            bromath::Vec3 d = bromath::vnorm({dirs[i * 3], dirs[i * 3 + 1], dirs[i * 3 + 2]});
            raycastSceneSingleCpu(*g, o, d, maxPtr[maxStride ? i : 0], hits9.data() + i * 9);
        }
    }

    std::vector<float> packed(count * 4u);
    for (size_t i = 0; i < count; ++i) {
        const bool maskedOut = !origValidW.empty() && origValidW[i] <= 0.0f;
        const float dist = maskedOut ? -1.0f : hits9[i * 9u + 0u];
        const float ny = hits9[i * 9u + 5u];
        const float trans = hits9[i * 9u + 8u];
        const float md = std::max(1e-4f, maxPtr[maxStride ? i : 0]);
        if (dist >= 0.0f) {
            packed[i * 4u + 0u] = 1.0f;
            packed[i * 4u + 1u] = std::clamp(dist / md, 0.0f, 1.0f);
            packed[i * 4u + 2u] = trans;
            packed[i * 4u + 3u] = ny;
        } else {
            packed[i * 4u + 0u] = 0.0f;
            packed[i * 4u + 1u] = 1.0f;
            packed[i * 4u + 2u] = 0.0f;
            packed[i * 4u + 3u] = 1.0f;
        }
    }

    if (!ev::isUndefined(outP.get()) && !ev::isNull(outP.get())) {
        brotensor::Tensor* outT = brotensor::api::getTensorFromHandle(outP.get());
        if (!outT || outT->dtype != brotensor::Dtype::FP32 ||
            outT->rows != static_cast<int>(count) || outT->cols != 4) {
            return ev::throwTypeError("bro.scene.SceneGraph.prototype.raycastTensor: outTensor must be an (N, 4) FP32 GpuTensor matching ray count");
        }
        outT->copy_from_host_raw(packed.data(), packed.size() * sizeof(float));
        return outP.get();
    }

    brotensor::Tensor outT = brotensor::Tensor::from_host(packed.data(), static_cast<int>(count), 4);
    return brotensor::api::createGpuTensorValue(std::move(outT));
}

}  // namespace bro::bronze_host
