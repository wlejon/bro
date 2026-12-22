// GPU-resident O(1)-memory Path-Replay Backpropagation (PRB) Multi-Bounce Path Tracer
// (`DiffTape.traceRays` & `DiffTape.traceMeshRays`) over flat-BVH triangle meshes + spheres.
#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/host_diff_tape_pathtrace_kernels.h"

#include "embed/embed_typed_array.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct PathTraceKernelSet {
    std::shared_ptr<const brokernel::CompileResult> mod;
    const brokernel::CompiledKernel* primalFwd = nullptr;
    const brokernel::CompiledKernel* replayBwd = nullptr;
};

const PathTraceKernelSet* getPathTraceKernels(std::string* err) {
    static std::mutex s_mu;
    static PathTraceKernelSet s_ks;
    static bool s_ready = false;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_ready) return &s_ks;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;

    auto m = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kPathTraceBkSrc, "diff_tape_pathtrace.bk", copts));
    if (!m->ok) {
        if (err) *err = "pathtrace compile failed: " + m->diagnostics.format_all();
        return nullptr;
    }
    s_ks.primalFwd = m->find_kernel("pt_primal_fwd");
    s_ks.replayBwd = m->find_kernel("pt_replay_bwd");
    if (!s_ks.primalFwd || !s_ks.replayBwd) {
        if (err) *err = "missing compiled pathtrace kernel entry point";
        return nullptr;
    }
    s_ks.mod = std::move(m);
    s_ready = true;
    return &s_ks;
}

struct FlatBvhData {
    std::vector<float> nodes;     // 8 floats per node
    std::vector<int32_t> triIdx;  // 3 ints per reordered triangle
    std::vector<int32_t> triMat;  // 1 material id per reordered triangle
};

struct TriBuildItem {
    int32_t i0, i1, i2, mat;
    float bmin[3], bmax[3], cen[3];
};

int buildBvhRec(std::vector<TriBuildItem>& items, int start, int end, std::vector<float>& nodes) {
    const int nodeIdx = static_cast<int>(nodes.size() / 8);
    nodes.resize(nodes.size() + 8, 0.0f);

    float bmin[3] = {1e30f, 1e30f, 1e30f};
    float bmax[3] = {-1e30f, -1e30f, -1e30f};
    float cmin[3] = {1e30f, 1e30f, 1e30f};
    float cmax[3] = {-1e30f, -1e30f, -1e30f};
    for (int i = start; i < end; ++i) {
        for (int a = 0; a < 3; ++a) {
            bmin[a] = std::min(bmin[a], items[i].bmin[a]);
            bmax[a] = std::max(bmax[a], items[i].bmax[a]);
            cmin[a] = std::min(cmin[a], items[i].cen[a]);
            cmax[a] = std::max(cmax[a], items[i].cen[a]);
        }
    }
    for (int a = 0; a < 3; ++a) {
        nodes[nodeIdx * 8 + a] = bmin[a] - 1e-4f;
        nodes[nodeIdx * 8 + 4 + a] = bmax[a] + 1e-4f;
    }

    const int count = end - start;
    if (count <= 4) {
        nodes[nodeIdx * 8 + 3] = static_cast<float>(start);
        nodes[nodeIdx * 8 + 7] = -static_cast<float>(count);
        return nodeIdx;
    }

    int axis = 0;
    float ext0 = cmax[0] - cmin[0], ext1 = cmax[1] - cmin[1], ext2 = cmax[2] - cmin[2];
    if (ext1 > ext0) { axis = 1; ext0 = ext1; }
    if (ext2 > ext0) axis = 2;

    const int mid = start + count / 2;
    std::nth_element(items.begin() + start, items.begin() + mid, items.begin() + end,
                     [axis](const TriBuildItem& a, const TriBuildItem& b) { return a.cen[axis] < b.cen[axis]; });
    const int left = buildBvhRec(items, start, mid, nodes);
    const int right = buildBvhRec(items, mid, end, nodes);
    nodes[nodeIdx * 8 + 3] = static_cast<float>(left);
    nodes[nodeIdx * 8 + 7] = static_cast<float>(right);
    return nodeIdx;
}

FlatBvhData buildFlatBvh(const std::vector<float>& vertsHost,
                         const std::vector<int32_t>& idxHost,
                         const std::vector<int32_t>& triMatHost) {
    FlatBvhData out;
    const size_t F = idxHost.size() / 3;
    if (F == 0) return out;
    std::vector<TriBuildItem> items;
    items.reserve(F);
    const int nVerts = static_cast<int>(vertsHost.size() / 3);
    for (size_t f = 0; f < F; ++f) {
        TriBuildItem it{};
        it.i0 = std::clamp(idxHost[f * 3 + 0], 0, std::max(0, nVerts - 1));
        it.i1 = std::clamp(idxHost[f * 3 + 1], 0, std::max(0, nVerts - 1));
        it.i2 = std::clamp(idxHost[f * 3 + 2], 0, std::max(0, nVerts - 1));
        it.mat = (f < triMatHost.size()) ? triMatHost[f] : 0;
        for (int a = 0; a < 3; ++a) {
            float p0 = vertsHost[it.i0 * 3 + a];
            float p1 = vertsHost[it.i1 * 3 + a];
            float p2 = vertsHost[it.i2 * 3 + a];
            it.bmin[a] = std::min({p0, p1, p2});
            it.bmax[a] = std::max({p0, p1, p2});
            it.cen[a] = (p0 + p1 + p2) * (1.0f / 3.0f);
        }
        items.push_back(it);
    }
    out.nodes.reserve(F * 16);
    buildBvhRec(items, 0, static_cast<int>(items.size()), out.nodes);
    out.triIdx.reserve(F * 3);
    out.triMat.reserve(F);
    for (const auto& it : items) {
        out.triIdx.push_back(it.i0);
        out.triIdx.push_back(it.i1);
        out.triIdx.push_back(it.i2);
        out.triMat.push_back(it.mat);
    }
    return out;
}

bool readI32VecPt(Value v, std::vector<int32_t>& out) {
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

struct SavedGpuPtState {
    brotensor::Device dev = brotensor::Device::CPU;
    int W = 16, H = 16, spp = 4, maxBounces = 2, seed = 42;
    int nSpheres = 0, nBvhNodes = 0;
    float shadowSoft = 0.12f;
    int sSpheres = -1, sVerts = -1, sMats = -1, sLight = -1, sCam = -1;
    brotensor::Tensor dummySpheres;
    brotensor::Tensor dummyVerts;
    brotensor::Tensor triIdx;
    brotensor::Tensor triMat;
    brotensor::Tensor bvhNodes;
};

}  // namespace

Value executeGpuPathTrace(
    DiffTapeState& st,
    Value spheresJs, brotensor::Tensor* spheresT,
    Value vertsJs, brotensor::Tensor* vertsT,
    const std::vector<int32_t>& idxHost,
    const std::vector<int32_t>& triMatHost,
    Value matsJs, brotensor::Tensor* matsT,
    Value lightJs, brotensor::Tensor* lightT,
    Value camJs, brotensor::Tensor* camT,
    int W, int H, int spp, int maxBounces, int seed, float shadowSoft) {
    std::string kerr;
    const PathTraceKernelSet* ks = getPathTraceKernels(&kerr);
    if (!ks) return ev::throwError("DiffTape.traceRays: " + kerr);

    const brotensor::Device dev = matsT->device;
    auto saved = std::make_shared<SavedGpuPtState>();
    saved->dev = dev;
    saved->W = W; saved->H = H; saved->spp = spp;
    saved->maxBounces = maxBounces; saved->seed = seed; saved->shadowSoft = shadowSoft;
    saved->nSpheres = spheresT ? spheresT->rows : 0;

    if (!spheresT) saved->dummySpheres = brotensor::Tensor::zeros_on(dev, 1, 4, brotensor::Dtype::FP32);
    if (!vertsT) saved->dummyVerts = brotensor::Tensor::zeros_on(dev, 1, 3, brotensor::Dtype::FP32);

    if (vertsT && !idxHost.empty()) {
        std::vector<float> vHost(static_cast<size_t>(vertsT->rows * 3), 0.0f);
        vertsT->copy_to_host_raw(vHost.data(), vHost.size() * sizeof(float));
        FlatBvhData bvh = buildFlatBvh(vHost, idxHost, triMatHost);
        saved->nBvhNodes = static_cast<int>(bvh.nodes.size() / 8);
        saved->bvhNodes = brotensor::Tensor::zeros_on(dev, std::max(1, saved->nBvhNodes), 8, brotensor::Dtype::FP32);
        if (!bvh.nodes.empty()) saved->bvhNodes.copy_from_host_raw(bvh.nodes.data(), bvh.nodes.size() * sizeof(float));
        saved->triIdx = brotensor::Tensor::zeros_on(dev, std::max<int>(1, static_cast<int>(bvh.triIdx.size())), 1, brotensor::Dtype::INT32);
        if (!bvh.triIdx.empty()) saved->triIdx.copy_from_host_raw(bvh.triIdx.data(), bvh.triIdx.size() * sizeof(int32_t));
        saved->triMat = brotensor::Tensor::zeros_on(dev, std::max<int>(1, static_cast<int>(bvh.triMat.size())), 1, brotensor::Dtype::INT32);
        if (!bvh.triMat.empty()) saved->triMat.copy_from_host_raw(bvh.triMat.data(), bvh.triMat.size() * sizeof(int32_t));
    } else {
        saved->nBvhNodes = 0;
        saved->bvhNodes = brotensor::Tensor::zeros_on(dev, 1, 8, brotensor::Dtype::FP32);
        saved->triIdx = brotensor::Tensor::zeros_on(dev, 3, 1, brotensor::Dtype::INT32);
        saved->triMat = brotensor::Tensor::zeros_on(dev, 1, 1, brotensor::Dtype::INT32);
    }

    brotensor::Tensor* activeSpheres = spheresT ? spheresT : &saved->dummySpheres;
    brotensor::Tensor* activeVerts = vertsT ? vertsT : &saved->dummyVerts;

    brotensor::Tensor* outPtr = nullptr;
    Value outJs = st.allocArenaOutput(dev, W * H, 3, brotensor::Dtype::FP32, outPtr);

    auto tItem = [](brotensor::Tensor* t) { KernelDispatchItem it; it.tensor = t; return it; };
    auto iItem = [](int32_t v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };
    auto fItem = [](float v) { KernelDispatchItem it; it.scalarArg = brokernel::KernelArg(v); return it; };

    const std::array<KernelDispatchItem, 17> fwdItems = {
        tItem(activeSpheres), tItem(activeVerts), tItem(&saved->triIdx), tItem(&saved->triMat),
        tItem(&saved->bvhNodes), tItem(matsT), tItem(lightT), tItem(camT), tItem(outPtr),
        iItem(saved->nSpheres), iItem(saved->nBvhNodes), iItem(W), iItem(H),
        iItem(spp), iItem(maxBounces), iItem(seed), fItem(shadowSoft),
    };
    if (!dispatchCompiledKernelOnTensors(*ks->primalFwd, brokernel::GridShape(static_cast<uint32_t>(W * H)),
                                         fwdItems, false, &kerr)) {
        return ev::throwError("DiffTape.traceRays: forward failed: " + kerr);
    }

    if (spheresT) saved->sSpheres = st.ensureSlot(spheresJs, spheresT);
    if (vertsT) saved->sVerts = st.ensureSlot(vertsJs, vertsT);
    saved->sMats = st.ensureSlot(matsJs, matsT);
    saved->sLight = st.ensureSlot(lightJs, lightT);
    saved->sCam = st.ensureSlot(camJs, camT);

    const bool req = (saved->sSpheres >= 0 && st.slots[saved->sSpheres].requiresGrad) ||
                     (saved->sVerts >= 0 && st.slots[saved->sVerts].requiresGrad) ||
                     st.slots[saved->sMats].requiresGrad ||
                     st.slots[saved->sLight].requiresGrad ||
                     st.slots[saved->sCam].requiresGrad;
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

            brotensor::Tensor* sphT = (saved->sSpheres >= 0) ? tape.slots[saved->sSpheres].value : &saved->dummySpheres;
            brotensor::Tensor* vT = (saved->sVerts >= 0) ? tape.slots[saved->sVerts].value : &saved->dummyVerts;
            brotensor::Tensor* mT = tape.slots[saved->sMats].value;
            brotensor::Tensor* lT = tape.slots[saved->sLight].value;
            brotensor::Tensor* cT = tape.slots[saved->sCam].value;

            brotensor::Tensor dMats = brotensor::Tensor::zeros_on(d, mT->rows, mT->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dLight = brotensor::Tensor::zeros_on(d, lT->rows, lT->cols, brotensor::Dtype::FP32);
            brotensor::Tensor dVerts = brotensor::Tensor::zeros_on(d, vT->rows, vT->cols, brotensor::Dtype::FP32);

            const std::array<KernelDispatchItem, 20> bwdItems = {
                tItem(sphT), tItem(vT), tItem(&saved->triIdx), tItem(&saved->triMat),
                tItem(&saved->bvhNodes), tItem(mT), tItem(lT), tItem(cT),
                tItem(&tape.slots[o.outSlot].grad), tItem(&dMats), tItem(&dLight), tItem(&dVerts),
                iItem(saved->nSpheres), iItem(saved->nBvhNodes), iItem(saved->W), iItem(saved->H),
                iItem(saved->spp), iItem(saved->maxBounces), iItem(saved->seed), fItem(saved->shadowSoft),
            };
            if (!dispatchCompiledKernelOnTensors(*ks->replayBwd,
                                                 brokernel::GridShape(static_cast<uint32_t>(saved->W * saved->H)),
                                                 bwdItems, false, err)) {
                return false;
            }
            if (tape.slots[saved->sMats].requiresGrad) tape.accumulateGrad(saved->sMats, dMats);
            if (tape.slots[saved->sLight].requiresGrad) tape.accumulateGrad(saved->sLight, dLight);
            if (saved->sVerts >= 0 && tape.slots[saved->sVerts].requiresGrad) tape.accumulateGrad(saved->sVerts, dVerts);
            return true;
        };
        st.ops.push_back(std::move(op));
    }
    return outJs;
}

static void parsePtOpts(const ev::Options& oP, int& W, int& H, int& spp, int& maxBounces, int& seed, float& shadowSoft) {
    auto ri = [&](const char* k, int def, int lo, int hi) {
        Value v = oP.get(k);
        return ev::isNumber(v) ? std::clamp(static_cast<int>(ev::toDouble(v)), lo, hi) : def;
    };
    W = ri("width", W, 1, 2048);
    H = ri("height", H, 1, 2048);
    spp = ri("spp", spp, 1, 128);
    maxBounces = ri("maxBounces", maxBounces, 1, 8);
    seed = ri("seed", seed, 0, 10000000);
    Value ss = oP.get("shadowSoftness");
    if (ev::isNumber(ss)) shadowSoft = std::max(1e-3f, static_cast<float>(ev::toDouble(ss)));
}

Value js_tapeTraceRays(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.traceRays");
    if (!st) return ev::throwTypeError("DiffTape.traceRays: invalid tape");
    if (args.size() < 4) {
        return ev::throwTypeError("DiffTape.traceRays: expects (spheres, materials, light, camera, opts?)");
    }
    brotensor::Tensor* spheresT = brotensor::api::getTensorFromHandle(args[0]);
    brotensor::Tensor* matsT = brotensor::api::getTensorFromHandle(args[1]);
    brotensor::Tensor* lightT = brotensor::api::getTensorFromHandle(args[2]);
    brotensor::Tensor* camT = brotensor::api::getTensorFromHandle(args[3]);
    if (!spheresT || !matsT || !lightT || !camT) {
        return ev::throwTypeError("DiffTape.traceRays: invalid tensor arguments");
    }
    if (spheresT->cols != 4 || matsT->cols != 6 || lightT->rows * lightT->cols < 6 || camT->rows * camT->cols < 10) {
        return ev::throwRangeError("DiffTape.traceRays: expected spheres(S,4), mats(M,6), light(1,6), camera(1,10)");
    }
    int W = 16, H = 16, spp = 4, maxBounces = 2, seed = 42;
    float shadowSoft = 0.12f;
    if (args.size() >= 5) {
        parsePtOpts(ev::Options(args[4], "DiffTape.traceRays", {"width", "height", "spp", "maxBounces", "seed", "shadowSoftness"}),
                    W, H, spp, maxBounces, seed, shadowSoft);
    }

    return executeGpuPathTrace(*st, args[0], spheresT, ev::undefined(), nullptr, {}, {},
                               args[1], matsT, args[2], lightT, args[3], camT,
                               W, H, spp, maxBounces, seed, shadowSoft);
}

Value js_tapeTraceMeshRays(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.traceMeshRays");
    if (!st) return ev::throwTypeError("DiffTape.traceMeshRays: invalid tape");
    if (args.size() < 5) {
        return ev::throwTypeError("DiffTape.traceMeshRays: expects (verts, indices, materials, light, camera, opts?)");
    }
    brotensor::Tensor* vertsT = brotensor::api::getTensorFromHandle(args[0]);
    brotensor::Tensor* matsT = brotensor::api::getTensorFromHandle(args[2]);
    brotensor::Tensor* lightT = brotensor::api::getTensorFromHandle(args[3]);
    brotensor::Tensor* camT = brotensor::api::getTensorFromHandle(args[4]);
    std::vector<int32_t> idxHost;
    if (!vertsT || !matsT || !lightT || !camT || !readI32VecPt(args[1], idxHost)) {
        return ev::throwTypeError("DiffTape.traceMeshRays: invalid tensor/index arguments");
    }
    if (vertsT->cols != 3 || matsT->cols != 6 || lightT->rows * lightT->cols < 6 || camT->rows * camT->cols < 10 ||
        idxHost.size() < 3 || (idxHost.size() % 3) != 0) {
        return ev::throwRangeError("DiffTape.traceMeshRays: expected verts(V,3), indices(3F), mats(M,6), light(1,6), camera(1,10)");
    }
    int W = 16, H = 16, spp = 4, maxBounces = 2, seed = 42;
    float shadowSoft = 0.12f;
    std::vector<int32_t> triMatHost(idxHost.size() / 3, 0);
    if (args.size() >= 6 && ev::isObject(args[5])) {
        const ev::Options oP(args[5], "DiffTape.traceMeshRays",
                             {"width", "height", "spp", "maxBounces", "seed", "shadowSoftness", "triMaterials"});
        parsePtOpts(oP, W, H, spp, maxBounces, seed, shadowSoft);
        Value tmV = oP.get("triMaterials");
        std::vector<int32_t> parsedTm;
        if (ev::isObject(tmV) && readI32VecPt(tmV, parsedTm) && parsedTm.size() == triMatHost.size()) {
            triMatHost = std::move(parsedTm);
        }
    }
    return executeGpuPathTrace(*st, ev::undefined(), nullptr, args[0], vertsT, idxHost, triMatHost,
                               args[2], matsT, args[3], lightT, args[4], camT,
                               W, H, spp, maxBounces, seed, shadowSoft);
}

void registerDiffTapePathTraceMethods(ev::ObjectBuilder& b) {
    b.def("traceRays", 4, js_tapeTraceRays);
    b.def("traceMeshRays", 5, js_tapeTraceMeshRays);
}

}  // namespace bro::bronze_host::diff_tape_detail
