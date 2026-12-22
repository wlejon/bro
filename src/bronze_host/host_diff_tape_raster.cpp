// GPU-resident Tiled Differentiable Triangle Mesh + Cook-Torrance GGX PBR + UV-Texture
// Rasterizer (`DiffTape.rasterizeMesh`).
//
// Pipeline (100% zero-copy on `brotensor::Tensor` Vulkan BDA / CPU buffers):
//   1. `mesh_project_fwd` (`.bk`, auto-differentiated via `brokernel::compile_vjp`!)
//   2. `mesh_tile_count` + prefix sum + `mesh_tile_fill` (16x16 screen tiles)
//   3. `mesh_raster_fwd` / `mesh_raster_bwd` (tiled SoftRas + multi-light GGX PBR + bilinear UV texture)
//   4. `mesh_project_fwd_vjp` (pulling screen-space `d_proj` back into `d_verts` and `d_cam`)
#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/host_diff_tape_raster_kernels.h"

#include "embed/embed_typed_array.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct MeshRasterKernelSet {
    std::shared_ptr<const brokernel::CompileResult> projMod;
    std::shared_ptr<const brokernel::CompileResult> projVjpMod;
    std::shared_ptr<const brokernel::CompileResult> rasterMod;
    const brokernel::CompiledKernel* projFwd = nullptr;
    const brokernel::CompiledKernel* projVjp = nullptr;
    const brokernel::CompiledKernel* tileCount = nullptr;
    const brokernel::CompiledKernel* tileFill = nullptr;
    const brokernel::CompiledKernel* rasterFwd = nullptr;
    const brokernel::CompiledKernel* rasterBwd = nullptr;
};

const MeshRasterKernelSet* getMeshRasterKernels(std::string* err) {
    static std::mutex s_mu;
    static MeshRasterKernelSet s_ks;
    static bool s_ready = false;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_ready) return &s_ks;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;

    auto pm = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kMeshProjectBkSrc, "diff_tape_mesh_proj.bk", copts));
    if (!pm->ok) {
        if (err) *err = "mesh_project_fwd compile failed: " + pm->diagnostics.format_all();
        return nullptr;
    }
    brokernel::CompileResult::VjpOptions vopts;
    vopts.store_params = {"verts", "cam"};
    vopts.grid_dim = 1u;
    auto pvm = std::make_shared<brokernel::CompileResult>(pm->compile_vjp("mesh_project_fwd", vopts));
    if (!pvm->ok) {
        if (err) *err = "mesh_project_fwd VJP synthesis failed: " + pvm->diagnostics.format_all();
        return nullptr;
    }
    auto rm = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kMeshRasterBkSrc, "diff_tape_mesh_raster.bk", copts));
    if (!rm->ok) {
        if (err) *err = "mesh_raster compile failed: " + rm->diagnostics.format_all();
        return nullptr;
    }

    s_ks.projFwd = pm->find_kernel("mesh_project_fwd");
    s_ks.projVjp = pvm->find_kernel("mesh_project_fwd_vjp");
    if (!s_ks.projVjp && !pvm->kernels.empty()) s_ks.projVjp = &pvm->kernels.front();
    s_ks.tileCount = rm->find_kernel("mesh_tile_count");
    s_ks.tileFill = rm->find_kernel("mesh_tile_fill");
    s_ks.rasterFwd = rm->find_kernel("mesh_raster_fwd");
    s_ks.rasterBwd = rm->find_kernel("mesh_raster_bwd");
    if (!s_ks.projFwd || !s_ks.projVjp || !s_ks.tileCount || !s_ks.tileFill || !s_ks.rasterFwd || !s_ks.rasterBwd) {
        if (err) *err = "missing compiled mesh raster kernel entry point";
        return nullptr;
    }
    s_ks.projMod = std::move(pm);
    s_ks.projVjpMod = std::move(pvm);
    s_ks.rasterMod = std::move(rm);
    s_ready = true;
    return &s_ks;
}

bool readIndicesI32(Value v, std::vector<int32_t>& out) {
    if (brotensor::Tensor* t = brotensor::api::getTensorFromHandle(v)) {
        const size_t n = static_cast<size_t>(t->rows * t->cols);
        if (t->dtype == brotensor::Dtype::INT32) {
            out.resize(n);
            t->copy_to_host_raw(out.data(), n * sizeof(int32_t));
            return true;
        }
        std::vector<float> tmp(n);
        t->copy_to_host_raw(tmp.data(), n * sizeof(float));
        out.resize(n);
        for (size_t i = 0; i < n; ++i) out[i] = static_cast<int32_t>(tmp[i]);
        return true;
    }
    if (auto ta = ev::typedArrayInfo(v)) {
        out.resize(ta.elementCount);
        if (ta.elementKind == ev::elements::Int32 || ta.elementKind == ev::elements::Uint32) {
            std::memcpy(out.data(), ta.data, ta.elementCount * sizeof(int32_t));
            return true;
        }
    }
    if (ev::isObject(v)) {
        ev::Persistent arr(v);
        Value lv = ev::getProperty(arr.get(), "length");
        if (ev::isNumber(lv)) {
            uint32_t n = static_cast<uint32_t>(ev::toDouble(lv));
            out.resize(n);
            for (uint32_t i = 0; i < n; ++i) out[i] = static_cast<int32_t>(ev::toDouble(ev::getElement(arr.get(), i)));
            return true;
        }
    }
    return false;
}

struct SavedGpuMeshState {
    brotensor::Device dev = brotensor::Device::CPU;
    int W = 0, H = 0, V = 0, F = 0, L = 1, tile = 16;
    int texW = 0, texH = 0;
    float sigma = 1e-4f, gamma = 1e-2f, zRef = 2.0f, aspect = 1.0f;
    int sVerts = -1, sPbr = -1, sLight = -1, sCam = -1, sUvs = -1, sTex = -1;
    brotensor::Tensor proj;
    brotensor::Tensor indices;
    brotensor::Tensor dummyUvs;
    brotensor::Tensor dummyTex;
    brotensor::Tensor tileStarts;
    brotensor::Tensor tileTris;
    brotensor::Tensor outAux;
};

bool binMeshTrianglesByTile(const MeshRasterKernelSet& ks, brotensor::Device dev,
                            brotensor::Tensor& proj, brotensor::Tensor& indices,
                            int nTris, int W, int H, float haloNdc,
                            int& outTile, brotensor::Tensor& outStarts, brotensor::Tensor& outTris,
                            std::string* err) {
    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    const brokernel::GridShape byTri(static_cast<uint32_t>(std::max(nTris, 1)));

    for (int tile = 16;; tile *= 2) {
        const int tiles = ((W + tile - 1) / tile) * ((H + tile - 1) / tile);
        brotensor::Tensor counts = brotensor::Tensor::zeros_on(dev, tiles, 1, brotensor::Dtype::INT32);
        const std::array<KernelDispatchItem, 8> countItems = {
            tItem(&proj), tItem(&indices), tItem(&counts),
            iItem(nTris), iItem(W), iItem(H), iItem(tile), fItem(haloNdc),
        };
        if (!dispatchCompiledKernelOnTensors(*ks.tileCount, byTri, countItems, false, err)) {
            return false;
        }
        std::vector<int32_t> starts(static_cast<size_t>(tiles) + 1, 0);
        counts.copy_to_host_raw(starts.data(), static_cast<size_t>(tiles) * sizeof(int32_t));
        int64_t totalListed = 0;
        for (int t = 0; t < tiles; ++t) {
            const int32_t c = starts[t];
            starts[t] = static_cast<int32_t>(std::min<int64_t>(totalListed, INT32_MAX));
            totalListed += c;
        }
        starts[tiles] = static_cast<int32_t>(std::min<int64_t>(totalListed, INT32_MAX));
        if (totalListed > (int64_t(1) << 25) && tile < std::max(W, H)) continue;

        outTile = tile;
        outStarts = brotensor::Tensor::zeros_on(dev, tiles + 1, 1, brotensor::Dtype::INT32);
        outStarts.copy_from_host_raw(starts.data(), starts.size() * sizeof(int32_t));
        brotensor::Tensor cursors = brotensor::Tensor::zeros_on(dev, tiles, 1, brotensor::Dtype::INT32);
        cursors.copy_from_host_raw(starts.data(), static_cast<size_t>(tiles) * sizeof(int32_t));
        const int listLen = static_cast<int>(std::max<int64_t>(totalListed, 1));
        outTris = brotensor::Tensor::zeros_on(dev, listLen, 1, brotensor::Dtype::INT32);
        if (totalListed > 0) {
            const std::array<KernelDispatchItem, 9> fillItems = {
                tItem(&proj), tItem(&indices), tItem(&cursors), tItem(&outTris),
                iItem(nTris), iItem(W), iItem(H), iItem(tile), fItem(haloNdc),
            };
            if (!dispatchCompiledKernelOnTensors(*ks.tileFill, byTri, fillItems, false, err)) return false;
        }
        return true;
    }
}

}  // namespace

Value executeGpuMeshRasterize(
    DiffTapeState& st,
    Value vertsJs, brotensor::Tensor* vertsT,
    const std::vector<int32_t>& idxHost,
    Value pbrJs, brotensor::Tensor* pbrT,
    Value lightJs, brotensor::Tensor* lightT,
    Value camJs, brotensor::Tensor* camT,
    Value uvsJs, brotensor::Tensor* uvsT,
    Value texJs, brotensor::Tensor* texT,
    int texW, int texH,
    int W, int H, float sigma, float gamma, float zRef,
    const std::array<float, 3>& bg) {
    std::string kerr;
    const MeshRasterKernelSet* ks = getMeshRasterKernels(&kerr);
    if (!ks) return ev::throwError("DiffTape.rasterizeMesh: " + kerr);

    const int V = vertsT->rows;
    const int F = static_cast<int>(idxHost.size() / 3);
    const int L = std::max(1, (lightT->rows * lightT->cols) / 7);
    const brotensor::Device dev = vertsT->device;
    const float aspect = static_cast<float>(W) / static_cast<float>(H);
    const float haloNdc = std::min(2.0f, std::sqrt(12.0f * sigma));

    auto saved = std::make_shared<SavedGpuMeshState>();
    saved->dev = dev;
    saved->W = W; saved->H = H; saved->V = V; saved->F = F; saved->L = L;
    saved->texW = (uvsT && texT && texW > 0 && texH > 0) ? texW : 0;
    saved->texH = (uvsT && texT && texW > 0 && texH > 0) ? texH : 0;
    saved->sigma = sigma; saved->gamma = gamma; saved->zRef = zRef; saved->aspect = aspect;

    saved->indices = brotensor::Tensor::zeros_on(dev, static_cast<int>(idxHost.size()), 1, brotensor::Dtype::INT32);
    if (!idxHost.empty()) saved->indices.copy_from_host_raw(idxHost.data(), idxHost.size() * sizeof(int32_t));
    if (saved->texW == 0 || saved->texH == 0) {
        saved->dummyUvs = brotensor::Tensor::zeros_on(dev, 1, 2, brotensor::Dtype::FP32);
        saved->dummyTex = brotensor::Tensor::zeros_on(dev, 1, 3, brotensor::Dtype::FP32);
    }

    brotensor::Tensor* activeUvs = (saved->texW > 0) ? uvsT : &saved->dummyUvs;
    brotensor::Tensor* activeTex = (saved->texW > 0) ? texT : &saved->dummyTex;

    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

    // 1. Project vertices on GPU/CPU
    saved->proj = brotensor::Tensor::zeros_on(dev, V, 4, brotensor::Dtype::FP32);
    {
        const std::array<KernelDispatchItem, 5> projItems = {
            tItem(vertsT), tItem(camT), tItem(&saved->proj), iItem(V), fItem(aspect),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->projFwd, brokernel::GridShape(static_cast<uint32_t>(V)),
                                             projItems, false, &kerr)) {
            return ev::throwError("DiffTape.rasterizeMesh: project failed: " + kerr);
        }
    }

    // 2. Bin triangles into 16x16 screen tiles
    if (!binMeshTrianglesByTile(*ks, dev, saved->proj, saved->indices, F, W, H, haloNdc,
                                saved->tile, saved->tileStarts, saved->tileTris, &kerr)) {
        return ev::throwError("DiffTape.rasterizeMesh: tile binning failed: " + kerr);
    }

    // 3. Tiled forward rasterization
    brotensor::Tensor* outPtr = nullptr;
    Value outJs = st.allocArenaOutput(dev, W * H, 4, brotensor::Dtype::FP32, outPtr);
    saved->outAux = brotensor::Tensor::zeros_on(dev, W * H, 2, brotensor::Dtype::FP32);
    {
        const std::array<KernelDispatchItem, 24> fwdItems = {
            tItem(vertsT), tItem(&saved->proj), tItem(&saved->indices), tItem(pbrT),
            tItem(lightT), tItem(camT), tItem(activeUvs), tItem(activeTex),
            tItem(&saved->tileStarts), tItem(&saved->tileTris), tItem(outPtr), tItem(&saved->outAux),
            iItem(W), iItem(H), iItem(saved->tile), iItem(L),
            iItem(saved->texW), iItem(saved->texH), fItem(sigma), fItem(gamma), fItem(zRef),
            fItem(bg[0]), fItem(bg[1]), fItem(bg[2]),
        };
        if (!dispatchCompiledKernelOnTensors(*ks->rasterFwd, brokernel::GridShape(static_cast<uint32_t>(W * H)),
                                             fwdItems, false, &kerr)) {
            return ev::throwError("DiffTape.rasterizeMesh: forward raster failed: " + kerr);
        }
    }

    saved->sVerts = st.ensureSlot(vertsJs, vertsT);
    saved->sPbr = st.ensureSlot(pbrJs, pbrT);
    saved->sLight = st.ensureSlot(lightJs, lightT);
    saved->sCam = st.ensureSlot(camJs, camT);
    if (saved->texW > 0 && saved->texH > 0) {
        saved->sUvs = st.ensureSlot(uvsJs, uvsT);
        saved->sTex = st.ensureSlot(texJs, texT);
    }

    const bool req = st.slots[saved->sVerts].requiresGrad || st.slots[saved->sPbr].requiresGrad ||
                     st.slots[saved->sLight].requiresGrad || st.slots[saved->sCam].requiresGrad ||
                     (saved->sUvs >= 0 && st.slots[saved->sUvs].requiresGrad) ||
                     (saved->sTex >= 0 && st.slots[saved->sTex].requiresGrad);
    const int sOut = st.ensureSlot(outJs, outPtr, req);
    if (req && st.recording) {
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = sOut;
        op.customBackward = [saved, ks](DiffTapeState& tape, const TapeOp& o, std::string* err) -> bool {
            if (!tape.slots[o.outSlot].hasGrad) return true;
            const brotensor::Device d = saved->dev;
            auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
            auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
            auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

            brotensor::Tensor* vT = tape.slots[saved->sVerts].value;
            brotensor::Tensor* pT = tape.slots[saved->sPbr].value;
            brotensor::Tensor* lT = tape.slots[saved->sLight].value;
            brotensor::Tensor* cT = tape.slots[saved->sCam].value;
            brotensor::Tensor* uT = (saved->sUvs >= 0) ? tape.slots[saved->sUvs].value : &saved->dummyUvs;
            brotensor::Tensor* xT = (saved->sTex >= 0) ? tape.slots[saved->sTex].value : &saved->dummyTex;
            brotensor::Tensor* outImgT = tape.slots[o.outSlot].value;

            brotensor::Tensor dProj = brotensor::Tensor::zeros_on(d, saved->V, 4, brotensor::Dtype::FP32);
            brotensor::Tensor dVerts = brotensor::Tensor::zeros_on(d, vT->rows, vT->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dPbr = brotensor::Tensor::zeros_on(d, pT->rows, pT->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dLights = brotensor::Tensor::zeros_on(d, lT->rows, lT->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dCam = brotensor::Tensor::zeros_on(d, cT->rows, cT->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dUvs = brotensor::Tensor::zeros_on(d, uT->rows, uT->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dTex = brotensor::Tensor::zeros_on(d, xT->rows, xT->cols, brotensor::Dtype::FP32);

            // 1. Tiled rasterizer backward pass
            const std::array<KernelDispatchItem, 29> bwdItems = {
                tItem(vT), tItem(&saved->proj), tItem(&saved->indices), tItem(pT),
                tItem(lT), tItem(cT), tItem(uT), tItem(xT),
                tItem(&saved->tileStarts), tItem(&saved->tileTris),
                tItem(outImgT), tItem(&saved->outAux), tItem(&tape.slots[o.outSlot].grad),
                tItem(&dProj), tItem(&dVerts), tItem(&dPbr), tItem(&dLights), tItem(&dCam),
                tItem(&dUvs), tItem(&dTex),
                iItem(saved->W), iItem(saved->H), iItem(saved->tile), iItem(saved->L),
                iItem(saved->texW), iItem(saved->texH), fItem(saved->sigma), fItem(saved->gamma), fItem(saved->zRef),
            };
            if (!dispatchCompiledKernelOnTensors(*ks->rasterBwd,
                                                 brokernel::GridShape(static_cast<uint32_t>(saved->W * saved->H)),
                                                 bwdItems, false, err)) {
                return false;
            }

            // 2. Compiler-synthesized `mesh_project_fwd_vjp`: pulls dProj -> dVerts, dCam!
            const std::array<KernelDispatchItem, 7> projVjpItems = {
                tItem(vT), tItem(cT), tItem(&dProj),
                iItem(saved->V), fItem(saved->aspect),
                tItem(&dVerts), tItem(&dCam),
            };
            if (!dispatchCompiledKernelOnTensors(*ks->projVjp,
                                                 brokernel::GridShape(static_cast<uint32_t>(saved->V)),
                                                 projVjpItems, false, err)) {
                return false;
            }

            if (tape.slots[saved->sVerts].requiresGrad) tape.accumulateGrad(saved->sVerts, dVerts);
            if (tape.slots[saved->sPbr].requiresGrad) tape.accumulateGrad(saved->sPbr, dPbr);
            if (tape.slots[saved->sLight].requiresGrad) tape.accumulateGrad(saved->sLight, dLights);
            if (tape.slots[saved->sCam].requiresGrad) tape.accumulateGrad(saved->sCam, dCam);
            if (saved->sUvs >= 0 && tape.slots[saved->sUvs].requiresGrad) tape.accumulateGrad(saved->sUvs, dUvs);
            if (saved->sTex >= 0 && tape.slots[saved->sTex].requiresGrad) tape.accumulateGrad(saved->sTex, dTex);
            return true;
        };
        st.ops.push_back(std::move(op));
    }
    return outJs;
}

Value js_tapeRasterizeMesh(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.rasterizeMesh");
    if (!st) return ev::throwTypeError("DiffTape.rasterizeMesh: invalid tape");
    if (args.size() < 5) {
        return ev::throwTypeError("DiffTape.rasterizeMesh: expects (verts, indices, pbrAttrs, light, camera, opts?)");
    }
    brotensor::Tensor* vertsT = brotensor::api::getTensorFromHandle(args[0]);
    brotensor::Tensor* pbrT = brotensor::api::getTensorFromHandle(args[2]);
    brotensor::Tensor* lightT = brotensor::api::getTensorFromHandle(args[3]);
    brotensor::Tensor* camT = brotensor::api::getTensorFromHandle(args[4]);
    std::vector<int32_t> idxHost;
    if (!vertsT || !pbrT || !lightT || !camT || !readIndicesI32(args[1], idxHost)) {
        return ev::throwTypeError("DiffTape.rasterizeMesh: invalid tensor/index arguments");
    }
    if (vertsT->cols != 3 || pbrT->rows != vertsT->rows || pbrT->cols != 6 ||
        lightT->rows * lightT->cols < 7 || camT->rows * camT->cols < 10 ||
        idxHost.size() < 3 || (idxHost.size() % 3) != 0) {
        return ev::throwRangeError("DiffTape.rasterizeMesh: expected verts(V,3), indices(3F), pbr(V,6), light(L,7), camera(1,10)");
    }

    int W = 32, H = 32, texW = 0, texH = 0;
    float sigma = 1e-4f, gamma = 1e-2f, zRef = 2.0f;
    std::array<float, 3> bg = {0.02f, 0.02f, 0.03f};
    Value uvsJs = ev::undefined(), texJs = ev::undefined();
    brotensor::Tensor* uvsT = nullptr;
    brotensor::Tensor* texT = nullptr;

    if (args.size() >= 6 && ev::isObject(args[5])) {
        const ev::Options oP(args[5], "DiffTape.rasterizeMesh",
                             {"width", "height", "sigma", "gamma", "zRef", "background", "uvs", "texture", "texWidth",
                              "texHeight"});
        Value wV = oP.get("width");
        Value hV = oP.get("height");
        Value sV = oP.get("sigma");
        Value gV = oP.get("gamma");
        Value zrV = oP.get("zRef");
        if (ev::isNumber(wV)) W = std::max(1, static_cast<int>(ev::toDouble(wV)));
        if (ev::isNumber(hV)) H = std::max(1, static_cast<int>(ev::toDouble(hV)));
        if (ev::isNumber(sV)) sigma = std::max(1e-7f, static_cast<float>(ev::toDouble(sV)));
        if (ev::isNumber(gV)) gamma = std::max(1e-5f, static_cast<float>(ev::toDouble(gV)));
        if (ev::isNumber(zrV)) zRef = static_cast<float>(ev::toDouble(zrV));
        Value bgV = oP.get("background");
        if (ev::isObject(bgV)) {
            ev::Persistent bP(bgV);
            for (int c = 0; c < 3; ++c) {
                Value cv = ev::getElement(bP.get(), static_cast<uint32_t>(c));
                if (ev::isNumber(cv)) bg[c] = static_cast<float>(ev::toDouble(cv));
            }
        }
        uvsJs = oP.get("uvs");
        texJs = oP.get("texture");
        uvsT = brotensor::api::getTensorFromHandle(uvsJs);
        texT = brotensor::api::getTensorFromHandle(texJs);
        Value twV = oP.get("texWidth");
        Value thV = oP.get("texHeight");
        if (ev::isNumber(twV)) texW = std::max(0, static_cast<int>(ev::toDouble(twV)));
        if (ev::isNumber(thV)) texH = std::max(0, static_cast<int>(ev::toDouble(thV)));
    }

    return executeGpuMeshRasterize(*st, args[0], vertsT, idxHost, args[2], pbrT, args[3], lightT,
                                   args[4], camT, uvsJs, uvsT, texJs, texT, texW, texH,
                                   W, H, sigma, gamma, zRef, bg);
}

void registerDiffTapeRasterMethods(ev::ObjectBuilder& b) {
    b.def("rasterizeMesh", 5, js_tapeRasterizeMesh);
}

}  // namespace bro::bronze_host::diff_tape_detail
