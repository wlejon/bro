// Multi-View 3D Gaussian Splat Reconstruction with Adaptive Densification & Pruning
// (`tape.fitSplats(views, initSplats, opts)`):
//   - GPU-resident splat tensor, Adam moments (m, v), gradient accumulator, and
//     MSE loss/VJP across all optimization steps
//   - Compiled `.bk` `splat_adam_step` kernel performs per-attribute-LR Adam,
//     positional gradient-norm accumulation, domain clamping, and quaternion
//     renormalization in a single device dispatch
//   - Host round-trips happen only on `densifyInterval` steps (clone/split/prune
//     compaction) and optional final push into a live `GaussianSplatNode`

#include "bronze_host/host_diff_tape_scene_ext.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

constexpr const char* kSplatAdamKernelSrc = R"(
@kernel @grid(1)
pub fn splat_adam_step(
    g: grid<1>,
    splats: rw_store<f32, 1>,
    m_buf: rw_store<f32, 1>,
    v_buf: rw_store<f32, 1>,
    grad: read_store<f32, 1>,
    grad_accum: rw_store<f32, 1>,
    col_lrs: read_store<f32, 1>,
    n_splats: i32,
    inv_views: f32,
    beta1: f32,
    beta2: f32,
    inv_bc1: f32,
    inv_bc2: f32,
    eps: f32
) {
    let i: i32 = g.x();
    if (i >= n_splats) { return; }
    let sb: i32 = i * 16;

    var gx: f32 = grad[sb + 0] * inv_views;
    var gy: f32 = grad[sb + 1] * inv_views;
    var gz: f32 = grad[sb + 2] * inv_views;
    if (gx != gx || abs(gx) >= 1.0e20) { gx = 0.0; }
    if (gy != gy || abs(gy) >= 1.0e20) { gy = 0.0; }
    if (gz != gz || abs(gz) >= 1.0e20) { gz = 0.0; }
    grad_accum[i] = grad_accum[i] + sqrt(gx * gx + gy * gy + gz * gz);

    let one_m_b1: f32 = 1.0 - beta1;
    let one_m_b2: f32 = 1.0 - beta2;
    for (var c: i32 = 0; c < 16; c += 1) {
        let lr: f32 = col_lrs[c];
        if (lr > 0.0) {
            let idx: i32 = sb + c;
            var gv: f32 = grad[idx] * inv_views;
            if (gv != gv || abs(gv) >= 1.0e20) { gv = 0.0; }
            let m_new: f32 = beta1 * m_buf[idx] + one_m_b1 * gv;
            let v_new: f32 = beta2 * v_buf[idx] + one_m_b2 * gv * gv;
            m_buf[idx] = m_new;
            v_buf[idx] = v_new;
            let m_hat: f32 = m_new * inv_bc1;
            let v_hat: f32 = v_new * inv_bc2;
            splats[idx] = splats[idx] - lr * m_hat / (sqrt(v_hat) + eps);
        }
    }

    splats[sb + 3] = min(max(splats[sb + 3], 0.005), 1.0);
    splats[sb + 4] = min(max(splats[sb + 4], 1.0e-3), 2.0);
    splats[sb + 5] = min(max(splats[sb + 5], 1.0e-3), 2.0);
    splats[sb + 6] = min(max(splats[sb + 6], 1.0e-3), 2.0);

    let qx: f32 = splats[sb + 8];
    let qy: f32 = splats[sb + 9];
    let qz: f32 = splats[sb + 10];
    let qw: f32 = splats[sb + 11];
    let qn: f32 = sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
    if (qn > 1.0e-8) {
        let inv_q: f32 = 1.0 / qn;
        splats[sb + 8] = qx * inv_q;
        splats[sb + 9] = qy * inv_q;
        splats[sb + 10] = qz * inv_q;
        splats[sb + 11] = qw * inv_q;
    } else {
        splats[sb + 8] = 0.0;
        splats[sb + 9] = 0.0;
        splats[sb + 10] = 0.0;
        splats[sb + 11] = 1.0;
    }

    splats[sb + 12] = min(max(splats[sb + 12], 0.0), 1.0);
    splats[sb + 13] = min(max(splats[sb + 13], 0.0), 1.0);
    splats[sb + 14] = min(max(splats[sb + 14], 0.0), 1.0);
}
)";

std::shared_ptr<const brokernel::CompileResult> getSplatAdamKernel(std::string* err) {
    static std::mutex s_mu;
    static std::shared_ptr<const brokernel::CompileResult> s_cached;
    std::lock_guard<std::mutex> lock(s_mu);
    if (s_cached) return s_cached;

    brokernel::Compiler compiler;
    brokernel::CompileOptions copts;
    copts.compile_cpu = true;
    copts.compile_all_functions = true;
    auto res = std::make_shared<brokernel::CompileResult>(
        compiler.compile_source(kSplatAdamKernelSrc, "diff_tape_splat_adam.bk", copts));
    if (!res->ok) {
        if (err) {
            const std::string fmt = res->diagnostics.format_all();
            *err = fmt.empty() ? "failed to compile splat_adam_step kernel" : fmt;
        }
        return nullptr;
    }
    s_cached = res;
    return s_cached;
}

const brokernel::CompiledKernel* findSplatAdamKernel(const brokernel::CompileResult& res) {
    for (const auto& k : res.kernels) {
        if (k.name == "splat_adam_step") return &k;
    }
    return nullptr;
}

struct SplatView {
    std::array<float, 24> cam{};
    int width = 0;
    int height = 0;
    brotensor::Tensor target;
    brotensor::Tensor dOutScratch;
};

// Rotate local axis (ax, ay, az) by unit quaternion (qx, qy, qz, qw)
void rotateByQuat(const float q[4], const float v[3], float out[3]) {
    const float qx = q[0], qy = q[1], qz = q[2], qw = q[3];
    const float tx = 2.0f * (qy * v[2] - qz * v[1]);
    const float ty = 2.0f * (qz * v[0] - qx * v[2]);
    const float tz = 2.0f * (qx * v[1] - qy * v[0]);
    out[0] = v[0] + qw * tx + (qy * tz - qz * ty);
    out[1] = v[1] + qw * ty + (qz * tx - qx * tz);
    out[2] = v[2] + qw * tz + (qx * ty - qy * tx);
}

Value js_tapeFitSplats(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.fitSplats");
    if (!st) return ev::throwTypeError("DiffTape.fitSplats: invalid tape");
    if (args.size() < 2 || !ev::isArray(args[0])) {
        return ev::throwTypeError("DiffTape.fitSplats: expects (viewsArray, initSplatsOrNode, opts?)");
    }

    const brotensor::Device dev = brotensor::default_device();

    // 1. Parse multi-view targets (kept device-resident)
    ev::Persistent viewsArr(args[0]);
    const uint32_t numViews = static_cast<uint32_t>(ev::toDouble(ev::getProperty(viewsArr.get(), "length")));
    if (numViews == 0) return ev::throwRangeError("DiffTape.fitSplats: views array must be non-empty");

    std::vector<SplatView> views;
    views.reserve(numViews);
    for (uint32_t i = 0; i < numViews; ++i) {
        ev::Persistent vObj(ev::getElement(viewsArr.get(), i));
        if (!ev::isObject(vObj.get())) {
            return ev::throwTypeError("DiffTape.fitSplats: each view must be { camera, target, width, height }");
        }
        const int w = readOptInt(vObj.get(), "width", 32);
        const int h = readOptInt(vObj.get(), "height", 32);
        if (w <= 0 || h <= 0 || w > 1024 || h > 1024) {
            return ev::throwRangeError("DiffTape.fitSplats: view width/height must be in [1, 1024]");
        }
        SplatView sv;
        sv.width = w;
        sv.height = h;
        std::string err;
        if (!parseSplatCameraPublic(ev::getProperty(vObj.get(), "camera"), w, h, sv.cam, err)) {
            return ev::throwTypeError("DiffTape.fitSplats: view[" + std::to_string(i) + "].camera: " + err);
        }
        Value tgtV = ev::getProperty(vObj.get(), "target");
        if (auto* t = brotensor::api::getTensorFromHandle(tgtV)) {
            if (t->rows * t->cols != w * h * 4) {
                return ev::throwRangeError("DiffTape.fitSplats: view target size mismatch");
            }
            sv.target = (t->device == dev && t->dtype == brotensor::Dtype::FP32) ? t->clone() : t->to(dev);
            sv.target.rows = w * h;
            sv.target.cols = 4;
        } else if (auto ta = ev::typedArrayInfo(tgtV); ta && ta.elementKind == ev::elements::Float32) {
            if (ta.elementCount != static_cast<size_t>(w * h * 4)) {
                return ev::throwRangeError("DiffTape.fitSplats: Float32Array target length mismatch");
            }
            sv.target = brotensor::Tensor::from_host_on(dev, reinterpret_cast<const float*>(ta.data), w * h, 4);
        } else {
            return ev::throwTypeError("DiffTape.fitSplats: view.target must be GpuTensor or Float32Array");
        }
        sv.dOutScratch = brotensor::Tensor::empty_on(dev, w * h, 4, brotensor::Dtype::FP32);
        views.push_back(std::move(sv));
    }

    // 2. Initialize device-resident splats tensor (N, 16) from GpuTensor or GaussianSplatNode
    brotensor::Tensor initSplatsT;
    scene::GaussianSplatNode* liveNode = nullptr;
    if (auto* t = brotensor::api::getTensorFromHandle(args[1])) {
        if (t->dtype != brotensor::Dtype::FP32 || t->cols != 16 || t->rows <= 0) {
            return ev::throwRangeError("DiffTape.fitSplats: initSplats must be (N, 16) FP32");
        }
        initSplatsT = (t->device == dev) ? t->clone() : t->to(dev);
    } else if (auto* sn = unwrapSceneNode(args[1]); sn && sn->type() == scene::SceneNode::Type::GaussianSplat) {
        liveNode = static_cast<scene::GaussianSplatNode*>(sn);
        std::vector<float> splatHost;
        readSplatRowsFromNode(liveNode, splatHost);
        const int n0 = static_cast<int>(splatHost.size() / 16);
        if (n0 <= 0) return ev::throwRangeError("DiffTape.fitSplats: empty initial splats");
        initSplatsT = brotensor::Tensor::from_host_on(dev, splatHost.data(), n0, 16);
    } else {
        return ev::throwTypeError("DiffTape.fitSplats: arg 1 must be (N, 16) GpuTensor or GaussianSplatNode");
    }
    int nSplats = initSplatsT.rows;
    if (nSplats <= 0) return ev::throwRangeError("DiffTape.fitSplats: empty initial splats");

    // 3. Parse options
    int steps = 120;
    float baseLr = 0.03f;
    float posLr = -1.0f, scaleLr = -1.0f, opLr = -1.0f, rotLr = -1.0f, colLr = -1.0f;
    int densifyInterval = 25;
    int densifyUntil = -1;
    float gradThresh = 5e-4f;
    float splitScale = 0.18f;
    float minOpacity = 0.02f;
    int maxSplats = 2048;

    if (args.size() >= 3 && ev::isObject(args[2])) {
        const ev::Options o(args[2], "DiffTape.fitSplats",
                            {"steps", "lr", "posLr", "scaleLr", "opacityLr", "rotLr", "colorLr", "densifyInterval",
                             "densifyUntil", "gradThresh", "splitScale", "minOpacity", "maxSplats", "node"});
        steps = std::clamp(readOptInt(o, "steps", 120), 1, 5000);
        baseLr = static_cast<float>(readOptDouble(o, "lr", 0.03));
        posLr = static_cast<float>(readOptDouble(o, "posLr", -1.0));
        scaleLr = static_cast<float>(readOptDouble(o, "scaleLr", -1.0));
        opLr = static_cast<float>(readOptDouble(o, "opacityLr", -1.0));
        rotLr = static_cast<float>(readOptDouble(o, "rotLr", -1.0));
        colLr = static_cast<float>(readOptDouble(o, "colorLr", -1.0));
        densifyInterval = readOptInt(o, "densifyInterval", 25);
        densifyUntil = readOptInt(o, "densifyUntil", (steps * 3) / 4);
        gradThresh = static_cast<float>(readOptDouble(o, "gradThresh", 5e-4));
        splitScale = static_cast<float>(readOptDouble(o, "splitScale", 0.18));
        minOpacity = static_cast<float>(readOptDouble(o, "minOpacity", 0.02));
        maxSplats = std::clamp(readOptInt(o, "maxSplats", 2048), 1, 65536);
        Value nv = o.get("node");
        if (auto* sn = unwrapSceneNode(nv); sn && sn->type() == scene::SceneNode::Type::GaussianSplat) {
            liveNode = static_cast<scene::GaussianSplatNode*>(sn);
        }
    }
    if (densifyUntil < 0) densifyUntil = (steps * 3) / 4;
    if (posLr < 0.0f) posLr = baseLr * 0.5f;
    if (scaleLr < 0.0f) scaleLr = baseLr * 0.35f;
    if (opLr < 0.0f) opLr = baseLr * 1.0f;
    if (rotLr < 0.0f) rotLr = baseLr * 0.4f;
    if (colLr < 0.0f) colLr = baseLr * 1.2f;

    std::string kErr;
    auto adamMod = getSplatAdamKernel(&kErr);
    const brokernel::CompiledKernel* adamKernel = adamMod ? findSplatAdamKernel(*adamMod) : nullptr;
    if (!adamKernel) {
        return ev::throwError("DiffTape.fitSplats: " + (kErr.empty() ? "missing splat_adam_step kernel" : kErr));
    }

    const float colLrs[16] = {
        posLr, posLr, posLr, opLr,
        scaleLr, scaleLr, scaleLr, 0.0f,
        rotLr, rotLr, rotLr, rotLr,
        colLr, colLr, colLr, 0.0f,
    };
    brotensor::Tensor colLrsT = brotensor::Tensor::from_host_on(dev, colLrs, 16, 1);

    const int initialCount = nSplats;
    int totalCloned = 0, totalSplit = 0, totalPruned = 0;
    int hostSyncs = 0;

    ev::Persistent splatsJs(brotensor::api::createGpuTensorValue(std::move(initSplatsT)));
    brotensor::Tensor* splatsPtr = brotensor::api::getTensorFromHandle(splatsJs.get());
    brotensor::Tensor mT = brotensor::Tensor::zeros_on(dev, nSplats, 16, brotensor::Dtype::FP32);
    brotensor::Tensor vT = brotensor::Tensor::zeros_on(dev, nSplats, 16, brotensor::Dtype::FP32);
    brotensor::Tensor totalGradT = brotensor::Tensor::zeros_on(dev, nSplats, 16, brotensor::Dtype::FP32);
    brotensor::Tensor gradAccumT = brotensor::Tensor::zeros_on(dev, nSplats, 1, brotensor::Dtype::FP32);
    int gradAccumSteps = 0;

    double initialLoss = -1.0;
    double finalLoss = 0.0;
    const float beta1 = 0.9f, beta2 = 0.999f, eps = 1e-8f;
    const float invV = 1.0f / static_cast<float>(views.size());
    int adamStepCount = 0;

    for (int step = 1; step <= steps; ++step) {
        totalGradT.zero();
        double stepLoss = 0.0;

        for (size_t vi = 0; vi < views.size(); ++vi) {
            DiffTapeState sub;
            sub.recording = true;
            const int pSlot = sub.ensureSlot(splatsJs.get(), splatsPtr, true);

            ev::Persistent outJs(executeGpuSplatRender(
                sub, splatsJs.get(), splatsPtr, views[vi].cam, views[vi].width, views[vi].height));
            brotensor::Tensor* outPtr = brotensor::api::getTensorFromHandle(outJs.get());
            if (!outPtr) return ev::undefined();

            // Photometric MSE backward on device. The loss itself comes back to the host as a
            // number, which waits on the GPU, so it is read only where it is reported: the first
            // step (initialLoss) and the last (finalLoss). The gradient does not need it.
            if (step == 1 || step == steps) {
                stepLoss += static_cast<double>(brotensor::mse_vec_forward(*outPtr, views[vi].target));
            }
            brotensor::mse_vec_backward(*outPtr, views[vi].target, views[vi].dOutScratch);

            const int outSlot = sub.ensureSlot(outJs.get(), outPtr, true);
            std::swap(sub.slots[outSlot].grad, views[vi].dOutScratch);
            sub.slots[outSlot].hasGrad = true;

            std::string bErr;
            const bool okBwd = backwardSplatRenderOp(sub, sub.ops.back(), &bErr);
            std::swap(sub.slots[outSlot].grad, views[vi].dOutScratch);
            if (!okBwd) {
                return ev::throwError("DiffTape.fitSplats: backward failed: " + bErr);
            }
            if (sub.slots[pSlot].hasGrad) {
                brotensor::add_inplace(totalGradT, sub.slots[pSlot].grad);
            }
        }

        stepLoss *= static_cast<double>(invV);
        if (initialLoss < 0.0) initialLoss = stepLoss;
        finalLoss = stepLoss;

        // Single GPU dispatch: grad norm accum + per-column Adam + clamp + quat normalize
        ++gradAccumSteps;
        ++adamStepCount;
        const float invBc1 = 1.0f / (1.0f - std::pow(beta1, static_cast<float>(adamStepCount)));
        const float invBc2 = 1.0f / (1.0f - std::pow(beta2, static_cast<float>(adamStepCount)));

        std::vector<KernelDispatchItem> items;
        items.reserve(13);
        auto pushT = [&](brotensor::Tensor* t) {
            KernelDispatchItem it;
            it.tensor = t;
            items.push_back(it);
        };
        auto pushI32 = [&](int32_t v) {
            KernelDispatchItem it;
            it.scalarArg = brokernel::KernelArg(v);
            items.push_back(it);
        };
        auto pushF32 = [&](float v) {
            KernelDispatchItem it;
            it.scalarArg = brokernel::KernelArg(v);
            items.push_back(it);
        };
        pushT(splatsPtr);
        pushT(&mT);
        pushT(&vT);
        pushT(&totalGradT);
        pushT(&gradAccumT);
        pushT(&colLrsT);
        pushI32(static_cast<int32_t>(nSplats));
        pushF32(invV);
        pushF32(beta1);
        pushF32(beta2);
        pushF32(invBc1);
        pushF32(invBc2);
        pushF32(eps);

        const brokernel::GridShape grid{static_cast<uint32_t>(nSplats), 1u, 1u};
        std::string dErr;
        if (!dispatchCompiledKernelOnTensors(*adamKernel, grid, items, false, &dErr)) {
            return ev::throwError("DiffTape.fitSplats: splat_adam_step dispatch failed: " + dErr);
        }

        // Adaptive Densification & Pruning (only syncs to host every `densifyInterval` steps)
        if (densifyInterval > 0 && step < densifyUntil && (step % densifyInterval) == 0 && gradAccumSteps > 0) {
            ++hostSyncs;
            std::vector<float> splatHost(static_cast<size_t>(nSplats) * 16);
            std::vector<float> mBuf(static_cast<size_t>(nSplats) * 16);
            std::vector<float> vBuf(static_cast<size_t>(nSplats) * 16);
            std::vector<float> totalGrad(static_cast<size_t>(nSplats) * 16);
            std::vector<float> gradAccum(static_cast<size_t>(nSplats));
            splatsPtr->copy_to_host_raw(splatHost.data(), splatHost.size() * sizeof(float));
            mT.copy_to_host_raw(mBuf.data(), mBuf.size() * sizeof(float));
            vT.copy_to_host_raw(vBuf.data(), vBuf.size() * sizeof(float));
            totalGradT.copy_to_host_raw(totalGrad.data(), totalGrad.size() * sizeof(float));
            gradAccumT.copy_to_host_raw(gradAccum.data(), gradAccum.size() * sizeof(float));

            std::vector<float> nextS, nextM, nextV;
            nextS.reserve(splatHost.size() * 2);
            nextM.reserve(mBuf.size() * 2);
            nextV.reserve(vBuf.size() * 2);

            auto pushRow = [&](const float row[16], const float mRow[16], const float vRow[16]) {
                nextS.insert(nextS.end(), row, row + 16);
                nextM.insert(nextM.end(), mRow, mRow + 16);
                nextV.insert(nextV.end(), vRow, vRow + 16);
            };
            float zeros[16] = {};
            bool topologyChanged = false;

            for (int i = 0; i < nSplats; ++i) {
                const float* r = &splatHost[static_cast<size_t>(i) * 16];
                const float* mr = &mBuf[static_cast<size_t>(i) * 16];
                const float* vr = &vBuf[static_cast<size_t>(i) * 16];
                const float avgG = gradAccum[i] / static_cast<float>(gradAccumSteps);
                const float maxSc = std::max({r[4], r[5], r[6]});

                // Prune transparent splats (always keep at least 1 splat)
                if (r[3] < minOpacity && (static_cast<int>(nextS.size() / 16) + (nSplats - i - 1)) >= 1) {
                    ++totalPruned;
                    topologyChanged = true;
                    continue;
                }

                const int curOut = static_cast<int>(nextS.size() / 16);
                if (avgG > gradThresh && curOut + 2 <= maxSplats) {
                    if (maxSc > splitScale) {
                        float axis[3] = {0.0f, 0.0f, 0.0f};
                        if (r[4] >= r[5] && r[4] >= r[6]) axis[0] = 0.5f * r[4];
                        else if (r[5] >= r[6]) axis[1] = 0.5f * r[5];
                        else axis[2] = 0.5f * r[6];
                        float off[3];
                        rotateByQuat(&r[8], axis, off);

                        float c1[16], c2[16];
                        std::memcpy(c1, r, 16 * sizeof(float));
                        std::memcpy(c2, r, 16 * sizeof(float));
                        for (int k = 0; k < 3; ++k) {
                            c1[k] += off[k];
                            c2[k] -= off[k];
                            c1[4 + k] = std::max(1e-3f, r[4 + k] / 1.6f);
                            c2[4 + k] = std::max(1e-3f, r[4 + k] / 1.6f);
                        }
                        pushRow(c1, zeros, zeros);
                        pushRow(c2, zeros, zeros);
                        ++totalSplit;
                        topologyChanged = true;
                    } else {
                        pushRow(r, mr, vr);
                        float cloneR[16];
                        std::memcpy(cloneR, r, 16 * sizeof(float));
                        const float gx = totalGrad[i * 16 + 0] * invV;
                        const float gy = totalGrad[i * 16 + 1] * invV;
                        const float gz = totalGrad[i * 16 + 2] * invV;
                        const float gn = std::sqrt(gx * gx + gy * gy + gz * gz) + 1e-8f;
                        const float nudge = 0.25f * maxSc;
                        cloneR[0] -= (gx / gn) * nudge;
                        cloneR[1] -= (gy / gn) * nudge;
                        cloneR[2] -= (gz / gn) * nudge;
                        pushRow(cloneR, zeros, zeros);
                        ++totalCloned;
                        topologyChanged = true;
                    }
                } else {
                    pushRow(r, mr, vr);
                }
            }

            if (topologyChanged && !nextS.empty()) {
                nSplats = static_cast<int>(nextS.size() / 16);
                brotensor::Tensor newSplats = brotensor::Tensor::from_host_on(dev, nextS.data(), nSplats, 16);
                splatsJs.set(brotensor::api::createGpuTensorValue(std::move(newSplats)));
                splatsPtr = brotensor::api::getTensorFromHandle(splatsJs.get());
                mT = brotensor::Tensor::from_host_on(dev, nextM.data(), nSplats, 16);
                vT = brotensor::Tensor::from_host_on(dev, nextV.data(), nSplats, 16);
                totalGradT = brotensor::Tensor::zeros_on(dev, nSplats, 16, brotensor::Dtype::FP32);
                gradAccumT = brotensor::Tensor::zeros_on(dev, nSplats, 1, brotensor::Dtype::FP32);
            } else {
                gradAccumT.zero();
            }
            gradAccumSteps = 0;
        }
    }

    if (liveNode) {
        ++hostSyncs;
        std::vector<float> splatHost(static_cast<size_t>(nSplats) * 16);
        splatsPtr->copy_to_host_raw(splatHost.data(), splatHost.size() * sizeof(float));
        pushSplatRowsToNode(liveNode, splatHost, nSplats);
    }

    ev::ObjectBuilder out;
    out.set("splats", splatsJs.get());
    out.set("initialLoss", ev::fromDouble(initialLoss));
    out.set("finalLoss", ev::fromDouble(finalLoss));
    out.set("initialCount", ev::fromDouble(initialCount));
    out.set("finalCount", ev::fromDouble(nSplats));
    out.set("cloned", ev::fromDouble(totalCloned));
    out.set("split", ev::fromDouble(totalSplit));
    out.set("pruned", ev::fromDouble(totalPruned));
    out.set("steps", ev::fromDouble(steps));
    out.set("gpuResident", ev::fromBool(dev.is_gpu()));
    out.set("hostSyncs", ev::fromDouble(hostSyncs));
    return out.get();
}

}  // namespace

void registerDiffTapeSplatFitMethods(ev::ObjectBuilder& b) {
    b.def("fitSplats", 3, js_tapeFitSplats);
}

}  // namespace bro::bronze_host::diff_tape_detail
