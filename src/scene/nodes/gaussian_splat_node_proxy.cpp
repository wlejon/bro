#include "scene/nodes/gaussian_splat_node.h"

#include "render/vulkan_compute.h"
#include "util/log.h"

#include <brass/gpu/vulkan_driver.hpp>
#include <brokernel/brokernel.h>
#include <bromesh/isosurface/marching_cubes.h>
#include <bromesh/isosurface/surface_nets.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

#include "gaussian_splat_density.bk.src.h"

namespace bro::scene {

namespace {

constexpr float kShC0 = 0.28209479177387814f;

int32_t floatToOrderedI32(float x) {
    int32_t bits = 0;
    std::memcpy(&bits, &x, 4);
    const int32_t mask = (bits >> 31) & 0x7fffffff;
    return bits ^ mask;
}

float orderedI32ToFloat(int32_t ordered) {
    const int32_t mask = (ordered >> 31) & 0x7fffffff;
    const int32_t bits = ordered ^ mask;
    float out = 0.0f;
    std::memcpy(&out, &bits, 4);
    return out;
}

struct DensityGpuPipelines {
    std::shared_ptr<const brokernel::CompileResult> mod;
    const brokernel::CompiledKernel* boundsKernel = nullptr;
    const brokernel::CompiledKernel* accumKernel = nullptr;
    render::VulkanCompute* owner = nullptr;
    std::shared_ptr<render::ComputePipeline> boundsPipe;
    std::shared_ptr<render::ComputePipeline> accumPipe;
};

DensityGpuPipelines* getDensityPipelines(render::VulkanCompute* compute) {
    if (!compute || !compute->available()) return nullptr;
    static std::mutex s_mu;
    static DensityGpuPipelines s_p;
    std::lock_guard<std::mutex> lk(s_mu);

    if (!s_p.mod) {
        brokernel::Compiler compiler;
        brokernel::CompileOptions copts;
        copts.compile_cpu = false;
        copts.compile_all_functions = true;
        auto res = std::make_shared<brokernel::CompileResult>(
            compiler.compile_source(kBkGaussianSplatDensitySrc, "draw/gaussian_splat_density.bk", copts));
        if (!res->ok) {
            LOG_WARN("GaussianSplatNode: gaussian_splat_density.bk compile failed: %s",
                     res->diagnostics.format_all().c_str());
            return nullptr;
        }
        s_p.boundsKernel = res->find_kernel("splat_bounds_reduce");
        s_p.accumKernel = res->find_kernel("splat_accumulate_density");
        if (!s_p.boundsKernel || !s_p.accumKernel) return nullptr;
        s_p.mod = std::move(res);
    }

    if (s_p.owner != compute || !s_p.boundsPipe || !s_p.accumPipe) {
        auto buildPipe = [&](const brokernel::CompiledKernel& k) -> std::shared_ptr<render::ComputePipeline> {
            const auto& spv = k.spirv;
            if (spv.words.empty()) return nullptr;
            render::ComputePipelineDesc desc;
            desc.spirv = spv.words;
            desc.entry = spv.entry;
            desc.pushConstantBytes = spv.push_constant_bytes;
            for (int i = 0; i < 3; ++i) desc.localSize[i] = k.local_size[i] ? k.local_size[i] : 1u;
            desc.localSizeSpecConstants = spv.local_size_spec_constants;
            desc.label = k.name;
            return compute->createPipeline(desc);
        };
        s_p.boundsPipe = buildPipe(*s_p.boundsKernel);
        s_p.accumPipe = buildPipe(*s_p.accumKernel);
        s_p.owner = compute;
    }
    if (!s_p.boundsPipe || !s_p.accumPipe) return nullptr;
    return &s_p;
}

bool dispatchBkCompute(render::VulkanCompute& compute,
                       const brokernel::CompiledKernel& k,
                       const render::ComputePipeline& pipe,
                       uint32_t gridX,
                       std::span<const brokernel::KernelArg> args) {
    brokernel::GpuLaunch launch;
    std::string err;
    if (!k.gpu_launch(brokernel::GridShape(gridX), args, 0, launch, &err)) {
        LOG_WARN("GaussianSplatNode: gpu_launch(%s) failed: %s", k.name.c_str(), err.c_str());
        return false;
    }
    std::vector<uint8_t> push;
    if (std::string perr = brass::gpu::pack_push_constants(k.spirv, launch.args, push); !perr.empty()) {
        LOG_WARN("GaussianSplatNode: pack_push_constants(%s) failed: %s", k.name.c_str(), perr.c_str());
        return false;
    }
    return compute.dispatch(pipe, push, launch.groups);
}

void sampleTrilinearColor(const std::vector<float>& density,
                          const std::vector<float>& rgbAccum,
                          int gx, int gy, int gz,
                          const bromath::Vec3& origin, float invCell,
                          float vx, float vy, float vz,
                          float outRgba[4]) {
    const float fx = std::clamp((vx - origin.x) * invCell, 0.0f, static_cast<float>(gx - 1));
    const float fy = std::clamp((vy - origin.y) * invCell, 0.0f, static_cast<float>(gy - 1));
    const float fz = std::clamp((vz - origin.z) * invCell, 0.0f, static_cast<float>(gz - 1));
    const int x0 = std::min(static_cast<int>(fx), gx - 1);
    const int y0 = std::min(static_cast<int>(fy), gy - 1);
    const int z0 = std::min(static_cast<int>(fz), gz - 1);
    const int x1 = std::min(x0 + 1, gx - 1);
    const int y1 = std::min(y0 + 1, gy - 1);
    const int z1 = std::min(z0 + 1, gz - 1);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const float tz = fz - static_cast<float>(z0);

    float wSum = 0.0f;
    float rSum = 0.0f, gSum = 0.0f, bSum = 0.0f;
    const int xs[2] = {x0, x1}, ys[2] = {y0, y1}, zs[2] = {z0, z1};
    const float wx[2] = {1.0f - tx, tx}, wy[2] = {1.0f - ty, ty}, wz[2] = {1.0f - tz, tz};
    for (int iz = 0; iz < 2; ++iz) {
        for (int iy = 0; iy < 2; ++iy) {
            for (int ix = 0; ix < 2; ++ix) {
                const float triW = wx[ix] * wy[iy] * wz[iz];
                const size_t idx = (static_cast<size_t>(zs[iz]) * gy + ys[iy]) * gx + xs[ix];
                wSum += triW * density[idx];
                rSum += triW * rgbAccum[idx * 3 + 0];
                gSum += triW * rgbAccum[idx * 3 + 1];
                bSum += triW * rgbAccum[idx * 3 + 2];
            }
        }
    }
    const float invW = (wSum > 1e-5f) ? (1.0f / wSum) : 0.0f;
    outRgba[0] = (wSum > 1e-5f) ? std::clamp(rSum * invW, 0.0f, 1.0f) : 0.6f;
    outRgba[1] = (wSum > 1e-5f) ? std::clamp(gSum * invW, 0.0f, 1.0f) : 0.6f;
    outRgba[2] = (wSum > 1e-5f) ? std::clamp(bSum * invW, 0.0f, 1.0f) : 0.6f;
    outRgba[3] = 1.0f;
}

bromesh::MeshData extractMeshFromGrid(const std::vector<float>& density,
                                      const std::vector<float>& rgbAccum,
                                      int gx, int gy, int gz,
                                      const bromath::Vec3& origin,
                                      float cellSize,
                                      const GaussianSplatNode::SplatProxyOptions& opts) {
    const size_t nCells = static_cast<size_t>(gx) * gy * gz;
    std::vector<float> sdf(nCells);
    for (size_t i = 0; i < nCells; ++i) {
        sdf[i] = opts.isoLevel - density[i];
    }

    bromesh::MeshData mesh = opts.marchingCubes
                                 ? bromesh::marchingCubes(sdf.data(), gx, gy, gz, 0.0f, cellSize, true)
                                 : bromesh::surfaceNets(sdf.data(), gx, gy, gz, 0.0f, cellSize);
    if (mesh.empty()) return mesh;

    const size_t nVerts = mesh.vertexCount();
    mesh.colors.resize(nVerts * 4u);
    const float invCell = 1.0f / std::max(cellSize, 1e-6f);
    for (size_t v = 0; v < nVerts; ++v) {
        mesh.positions[v * 3 + 0] += origin.x;
        mesh.positions[v * 3 + 1] += origin.y;
        mesh.positions[v * 3 + 2] += origin.z;
        sampleTrilinearColor(density, rgbAccum, gx, gy, gz, origin, invCell,
                             mesh.positions[v * 3 + 0],
                             mesh.positions[v * 3 + 1],
                             mesh.positions[v * 3 + 2],
                             &mesh.colors[v * 4]);
    }
    return mesh;
}

} // namespace

bromesh::MeshData GaussianSplatNode::extractProxyMesh(render::VulkanCompute* compute,
                                                      const SplatProxyOptions& opts) const {
    const int maxRes = std::clamp(opts.resolution, 16, 192);
    const float minOp = std::max(opts.minOpacity, 1e-4f);
    const float padCells = std::clamp(opts.paddingCells, 1.5f, 4.0f);

    // Path A: GPU-resident external (N, 16) splat buffer via gaussian_splat_density.bk
    if (externalSplatBuffer_ && externalSplatCount_ > 0 && compute && compute->available()) {
        if (auto* gp = getDensityPipelines(compute)) {
            const int32_t count = static_cast<int32_t>(externalSplatCount_);
            auto bBuf = compute->createBuffer(8 * sizeof(int32_t));
            if (bBuf) {
                const int32_t initB[8] = {
                    floatToOrderedI32(1e30f), floatToOrderedI32(1e30f), floatToOrderedI32(1e30f),
                    floatToOrderedI32(-1e30f), floatToOrderedI32(-1e30f), floatToOrderedI32(-1e30f),
                    floatToOrderedI32(0.0f), 0,
                };
                compute->write(*bBuf, 0, initB, sizeof(initB));

                const std::array<brokernel::KernelArg, 4> bArgs = {
                    brokernel::KernelArg::device(externalSplatBuffer_->address(),
                                                 externalSplatCount_ * 16u * sizeof(float),
                                                 static_cast<size_t>(externalSplatBuffer_->capacity())),
                    brokernel::KernelArg::device(bBuf->address(), 8u * sizeof(int32_t),
                                                 static_cast<size_t>(bBuf->capacity())),
                    brokernel::KernelArg(count),
                    brokernel::KernelArg(minOp),
                };
                if (!dispatchBkCompute(*compute, *gp->boundsKernel, *gp->boundsPipe,
                                       static_cast<uint32_t>(count), bArgs)) {
                    bBuf.reset();
                }

                int32_t rawB[8] = {};
                if (bBuf && compute->read(*bBuf, 0, rawB, sizeof(rawB)) && rawB[7] > 0) {
                    bromath::Vec3 bmin{orderedI32ToFloat(rawB[0]), orderedI32ToFloat(rawB[1]), orderedI32ToFloat(rawB[2])};
                    bromath::Vec3 bmax{orderedI32ToFloat(rawB[3]), orderedI32ToFloat(rawB[4]), orderedI32ToFloat(rawB[5])};
                    const float ex = std::max(bmax.x - bmin.x, 1e-3f);
                    const float ey = std::max(bmax.y - bmin.y, 1e-3f);
                    const float ez = std::max(bmax.z - bmin.z, 1e-3f);
                    const float maxExt = std::max({ex, ey, ez});
                    const float cell = maxExt / static_cast<float>(std::max(maxRes - static_cast<int>(2.0f * padCells + 1.0f), 4));
                    const bromath::Vec3 origin{bmin.x - padCells * cell, bmin.y - padCells * cell, bmin.z - padCells * cell};
                    const int gx = std::clamp(static_cast<int>(std::ceil(ex / cell)) + static_cast<int>(std::ceil(2.0f * padCells)) + 1, 8, maxRes);
                    const int gy = std::clamp(static_cast<int>(std::ceil(ey / cell)) + static_cast<int>(std::ceil(2.0f * padCells)) + 1, 8, maxRes);
                    const int gz = std::clamp(static_cast<int>(std::ceil(ez / cell)) + static_cast<int>(std::ceil(2.0f * padCells)) + 1, 8, maxRes);
                    const size_t nCells = static_cast<size_t>(gx) * gy * gz;

                    auto paramBuf = compute->createBuffer(8 * sizeof(float));
                    auto densBuf = compute->createBuffer(nCells * sizeof(int32_t));
                    auto rgbBuf = compute->createBuffer(nCells * 3u * sizeof(int32_t));
                    if (paramBuf && densBuf && rgbBuf) {
                        const float params[8] = {origin.x, origin.y, origin.z, cell, minOp, 0.0f, 0.0f, 0.0f};
                        compute->write(*paramBuf, 0, params, sizeof(params));

                        const std::array<brokernel::KernelArg, 8> aArgs = {
                            brokernel::KernelArg::device(externalSplatBuffer_->address(),
                                                         externalSplatCount_ * 16u * sizeof(float),
                                                         static_cast<size_t>(externalSplatBuffer_->capacity())),
                            brokernel::KernelArg::device(paramBuf->address(), 8u * sizeof(float),
                                                         static_cast<size_t>(paramBuf->capacity())),
                            brokernel::KernelArg::device(densBuf->address(), nCells * sizeof(int32_t),
                                                         static_cast<size_t>(densBuf->capacity())),
                            brokernel::KernelArg::device(rgbBuf->address(), nCells * 3u * sizeof(int32_t),
                                                         static_cast<size_t>(rgbBuf->capacity())),
                            brokernel::KernelArg(count),
                            brokernel::KernelArg(static_cast<int32_t>(gx)),
                            brokernel::KernelArg(static_cast<int32_t>(gy)),
                            brokernel::KernelArg(static_cast<int32_t>(gz)),
                        };
                        std::vector<int32_t> qDens(nCells);
                        std::vector<int32_t> qRgb(nCells * 3u);
                        if (dispatchBkCompute(*compute, *gp->accumKernel, *gp->accumPipe,
                                              static_cast<uint32_t>(count), aArgs) &&
                            compute->read(*densBuf, 0, qDens.data(), nCells * sizeof(int32_t)) &&
                            compute->read(*rgbBuf, 0, qRgb.data(), nCells * 3u * sizeof(int32_t))) {
                            std::vector<float> dens(nCells), rgb(nCells * 3u);
                            constexpr float kInvQ = 1.0f / 4096.0f;
                            for (size_t i = 0; i < nCells; ++i) dens[i] = static_cast<float>(qDens[i]) * kInvQ;
                            for (size_t i = 0; i < nCells * 3u; ++i) rgb[i] = static_cast<float>(qRgb[i]) * kInvQ;
                            return extractMeshFromGrid(dens, rgb, gx, gy, gz, origin, cell, opts);
                        }
                    }
                }
            }
        }
    }

    // Path B: CPU fallback for CPU `cloud_` or `--no-gpu`
    const size_t n = cloud_.count();
    if (n == 0) return {};

    bromath::Vec3 bmin{1e30f, 1e30f, 1e30f};
    bromath::Vec3 bmax{-1e30f, -1e30f, -1e30f};
    size_t valid = 0;
    for (size_t i = 0; i < n; ++i) {
        if (cloud_.opacities[i] < minOp) continue;
        const float cx = cloud_.positions[i * 3 + 0];
        const float cy = cloud_.positions[i * 3 + 1];
        const float cz = cloud_.positions[i * 3 + 2];
        const float ms = std::max({std::fabs(cloud_.scales[i * 3 + 0]),
                                   std::fabs(cloud_.scales[i * 3 + 1]),
                                   std::fabs(cloud_.scales[i * 3 + 2]), 1e-4f});
        const float pad = 2.5f * ms;
        bmin.x = std::min(bmin.x, cx - pad); bmin.y = std::min(bmin.y, cy - pad); bmin.z = std::min(bmin.z, cz - pad);
        bmax.x = std::max(bmax.x, cx + pad); bmax.y = std::max(bmax.y, cy + pad); bmax.z = std::max(bmax.z, cz + pad);
        ++valid;
    }
    if (valid == 0) return {};

    const float ex = std::max(bmax.x - bmin.x, 1e-3f);
    const float ey = std::max(bmax.y - bmin.y, 1e-3f);
    const float ez = std::max(bmax.z - bmin.z, 1e-3f);
    const float maxExt = std::max({ex, ey, ez});
    const float cell = maxExt / static_cast<float>(std::max(maxRes - static_cast<int>(2.0f * padCells + 1.0f), 4));
    const float invCell = 1.0f / std::max(cell, 1e-6f);
    const bromath::Vec3 origin{bmin.x - padCells * cell, bmin.y - padCells * cell, bmin.z - padCells * cell};
    const int gx = std::clamp(static_cast<int>(std::ceil(ex / cell)) + static_cast<int>(std::ceil(2.0f * padCells)) + 1, 8, maxRes);
    const int gy = std::clamp(static_cast<int>(std::ceil(ey / cell)) + static_cast<int>(std::ceil(2.0f * padCells)) + 1, 8, maxRes);
    const int gz = std::clamp(static_cast<int>(std::ceil(ez / cell)) + static_cast<int>(std::ceil(2.0f * padCells)) + 1, 8, maxRes);
    const size_t nCells = static_cast<size_t>(gx) * gy * gz;

    std::vector<float> density(nCells, 0.0f);
    std::vector<float> rgbAccum(nCells * 3u, 0.0f);
    const size_t shStride = static_cast<size_t>(cloud_.shStride());
    const float minSc = 0.55f * cell;

    for (size_t i = 0; i < n; ++i) {
        const float op = cloud_.opacities[i];
        if (op < minOp) continue;
        const float cx = cloud_.positions[i * 3 + 0];
        const float cy = cloud_.positions[i * 3 + 1];
        const float cz = cloud_.positions[i * 3 + 2];
        const float sx = std::max(std::fabs(cloud_.scales[i * 3 + 0]), minSc);
        const float sy = std::max(std::fabs(cloud_.scales[i * 3 + 1]), minSc);
        const float sz = std::max(std::fabs(cloud_.scales[i * 3 + 2]), minSc);
        const float invSx = 1.0f / sx, invSy = 1.0f / sy, invSz = 1.0f / sz;

        float qx = cloud_.rotations[i * 4 + 0], qy = cloud_.rotations[i * 4 + 1];
        float qz = cloud_.rotations[i * 4 + 2], qw = cloud_.rotations[i * 4 + 3];
        const float qlen = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw + 1e-12f);
        qx /= qlen; qy /= qlen; qz /= qlen; qw /= qlen;

        const float r00 = 1.0f - 2.0f * (qy * qy + qz * qz);
        const float r10 = 2.0f * (qx * qy + qw * qz);
        const float r20 = 2.0f * (qx * qz - qw * qy);
        const float r01 = 2.0f * (qx * qy - qw * qz);
        const float r11 = 1.0f - 2.0f * (qx * qx + qz * qz);
        const float r21 = 2.0f * (qy * qz + qw * qx);
        const float r02 = 2.0f * (qx * qz + qw * qy);
        const float r12 = 2.0f * (qy * qz - qw * qx);
        const float r22 = 1.0f - 2.0f * (qx * qx + qy * qy);

        const float maxS = std::max({sx, sy, sz});
        const int rad = std::min(std::max(static_cast<int>(std::ceil(2.5f * maxS * invCell)), 1), 6);
        const int fx = static_cast<int>(std::floor((cx - origin.x) * invCell));
        const int fy = static_cast<int>(std::floor((cy - origin.y) * invCell));
        const int fz = static_cast<int>(std::floor((cz - origin.z) * invCell));
        const int x0 = std::max(1, fx - rad), x1 = std::min(gx - 2, fx + rad + 1);
        const int y0 = std::max(1, fy - rad), y1 = std::min(gy - 2, fy + rad + 1);
        const int z0 = std::max(1, fz - rad), z1 = std::min(gz - 2, fz + rad + 1);

        const float cr = (cloud_.sh.size() >= (i + 1) * shStride) ? std::max(0.0f, kShC0 * cloud_.sh[i * shStride + 0] + 0.5f) : 0.6f;
        const float cg = (cloud_.sh.size() >= (i + 1) * shStride) ? std::max(0.0f, kShC0 * cloud_.sh[i * shStride + 1] + 0.5f) : 0.6f;
        const float cb = (cloud_.sh.size() >= (i + 1) * shStride) ? std::max(0.0f, kShC0 * cloud_.sh[i * shStride + 2] + 0.5f) : 0.6f;

        for (int z = z0; z <= z1; ++z) {
            const float dz = origin.z + static_cast<float>(z) * cell - cz;
            for (int y = y0; y <= y1; ++y) {
                const float dy = origin.y + static_cast<float>(y) * cell - cy;
                const size_t zyOff = (static_cast<size_t>(z) * gy + y) * gx;
                for (int x = x0; x <= x1; ++x) {
                    const float dx = origin.x + static_cast<float>(x) * cell - cx;
                    const float lx = (r00 * dx + r10 * dy + r20 * dz) * invSx;
                    const float ly = (r01 * dx + r11 * dy + r21 * dz) * invSy;
                    const float lz = (r02 * dx + r12 * dy + r22 * dz) * invSz;
                    const float d2 = lx * lx + ly * ly + lz * lz;
                    if (d2 < 6.25f) {
                        const float w = op * std::exp(-0.5f * d2);
                        const size_t idx = zyOff + x;
                        density[idx] += w;
                        rgbAccum[idx * 3 + 0] += w * cr;
                        rgbAccum[idx * 3 + 1] += w * cg;
                        rgbAccum[idx * 3 + 2] += w * cb;
                    }
                }
            }
        }
    }

    return extractMeshFromGrid(density, rgbAccum, gx, gy, gz, origin, cell, opts);
}

void GaussianSplatNode::setProxyMesh(bromesh::MeshData&& mesh) {
    proxyMesh_ = std::move(mesh);
    proxyBounds_ = bromath::AABB3{};
    if (!proxyMesh_.positions.empty()) {
        bromath::Vec3 lo{1e30f, 1e30f, 1e30f}, hi{-1e30f, -1e30f, -1e30f};
        const size_t nv = proxyMesh_.vertexCount();
        for (size_t i = 0; i < nv; ++i) {
            const float x = proxyMesh_.positions[i * 3 + 0];
            const float y = proxyMesh_.positions[i * 3 + 1];
            const float z = proxyMesh_.positions[i * 3 + 2];
            lo.x = std::min(lo.x, x); lo.y = std::min(lo.y, y); lo.z = std::min(lo.z, z);
            hi.x = std::max(hi.x, x); hi.y = std::max(hi.y, y); hi.z = std::max(hi.z, z);
        }
        proxyBounds_ = bromath::AABB3{lo, hi};
    }
    proxyBvh_.reset();
    proxyBvhDirty_ = !proxyMesh_.empty();
    ++proxyMeshGen_;
}

void GaussianSplatNode::clearProxyMesh() {
    proxyMesh_.clear();
    proxyBounds_ = bromath::AABB3{};
    proxyBvh_.reset();
    proxyBvhDirty_ = false;
    raytraceProxy_ = false;
    ++proxyMeshGen_;
}

const bromesh::MeshBVH& GaussianSplatNode::proxyBvh() const {
    if (!proxyBvh_) {
        proxyBvh_ = std::make_unique<bromesh::MeshBVH>();
        proxyBvhDirty_ = true;
    }
    if (proxyBvhDirty_) {
        *proxyBvh_ = bromesh::MeshBVH::build(proxyMesh_);
        proxyBvhDirty_ = false;
    }
    return *proxyBvh_;
}

void GaussianSplatNode::setRaytraceProxy(bool enabled) {
    raytraceProxy_ = enabled;
}

} // namespace bro::scene
