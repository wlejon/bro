// Multi-View 3D Gaussian Splat Reconstruction with Adaptive Densification & Pruning
// (`tape.fitSplats(views, initSplats, opts)`):
//   - GPU-accelerated EWA splat forward + backward (`executeGpuSplatRender`)
//   - Per-attribute Adam learning rates (position, opacity, scale, rotation, color)
//   - Adaptive clone (small high-grad), split (large high-grad along principal axis),
//     and prune (low opacity) with moment-preserving state compaction
//   - Optional direct live push into a `GaussianSplatNode` (`opts.node`)

#include "bronze_host/host_diff_tape_scene_ext.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct SplatView {
    std::array<float, 24> cam{};
    int width = 0;
    int height = 0;
    brotensor::Tensor target;
};

void normalizeQuat(float q[4]) {
    const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (n > 1e-8f) { q[0] /= n; q[1] /= n; q[2] /= n; q[3] /= n; }
    else { q[0] = 0.0f; q[1] = 0.0f; q[2] = 0.0f; q[3] = 1.0f; }
}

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

    // 1. Parse multi-view targets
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
        } else if (auto ta = ev::typedArrayInfo(tgtV); ta && ta.elementKind == ev::elements::Float32) {
            if (ta.elementCount != static_cast<size_t>(w * h * 4)) {
                return ev::throwRangeError("DiffTape.fitSplats: Float32Array target length mismatch");
            }
            sv.target = brotensor::Tensor::from_host_on(dev, reinterpret_cast<const float*>(ta.data), w * h, 4);
        } else {
            return ev::throwTypeError("DiffTape.fitSplats: view.target must be GpuTensor or Float32Array");
        }
        views.push_back(std::move(sv));
    }

    // 2. Read initial splats (N, 16) from GpuTensor or GaussianSplatNode
    std::vector<float> splatHost;
    scene::GaussianSplatNode* liveNode = nullptr;
    if (auto* t = brotensor::api::getTensorFromHandle(args[1])) {
        if (t->dtype != brotensor::Dtype::FP32 || t->cols != 16 || t->rows <= 0) {
            return ev::throwRangeError("DiffTape.fitSplats: initSplats must be (N, 16) FP32");
        }
        splatHost.resize(static_cast<size_t>(t->rows) * 16);
        t->copy_to_host_raw(splatHost.data(), splatHost.size() * sizeof(float));
    } else if (auto* sn = unwrapSceneNode(args[1]); sn && sn->type() == scene::SceneNode::Type::GaussianSplat) {
        liveNode = static_cast<scene::GaussianSplatNode*>(sn);
        readSplatRowsFromNode(liveNode, splatHost);
    } else {
        return ev::throwTypeError("DiffTape.fitSplats: arg 1 must be (N, 16) GpuTensor or GaussianSplatNode");
    }
    int nSplats = static_cast<int>(splatHost.size() / 16);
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
        ev::Persistent o(args[2]);
        steps = std::clamp(readOptInt(o.get(), "steps", 120), 1, 5000);
        baseLr = static_cast<float>(readOptDouble(o.get(), "lr", 0.03));
        posLr = static_cast<float>(readOptDouble(o.get(), "posLr", -1.0));
        scaleLr = static_cast<float>(readOptDouble(o.get(), "scaleLr", -1.0));
        opLr = static_cast<float>(readOptDouble(o.get(), "opacityLr", -1.0));
        rotLr = static_cast<float>(readOptDouble(o.get(), "rotLr", -1.0));
        colLr = static_cast<float>(readOptDouble(o.get(), "colorLr", -1.0));
        densifyInterval = readOptInt(o.get(), "densifyInterval", 25);
        densifyUntil = readOptInt(o.get(), "densifyUntil", (steps * 3) / 4);
        gradThresh = static_cast<float>(readOptDouble(o.get(), "gradThresh", 5e-4));
        splitScale = static_cast<float>(readOptDouble(o.get(), "splitScale", 0.18));
        minOpacity = static_cast<float>(readOptDouble(o.get(), "minOpacity", 0.02));
        maxSplats = std::clamp(readOptInt(o.get(), "maxSplats", 2048), 1, 65536);
        Value nv = ev::getProperty(o.get(), "node");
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

    float colLrs[16] = {
        posLr, posLr, posLr, opLr,
        scaleLr, scaleLr, scaleLr, 0.0f,
        rotLr, rotLr, rotLr, rotLr,
        colLr, colLr, colLr, 0.0f,
    };

    const int initialCount = nSplats;
    int totalCloned = 0, totalSplit = 0, totalPruned = 0;

    std::vector<float> mBuf(static_cast<size_t>(nSplats) * 16, 0.0f);
    std::vector<float> vBuf(static_cast<size_t>(nSplats) * 16, 0.0f);
    std::vector<float> gradAccum(static_cast<size_t>(nSplats), 0.0f);
    int gradAccumSteps = 0;

    double initialLoss = -1.0;
    double finalLoss = 0.0;
    const float beta1 = 0.9f, beta2 = 0.999f, eps = 1e-8f;
    int adamStepCount = 0;

    for (int step = 1; step <= steps; ++step) {
        std::vector<float> totalGrad(static_cast<size_t>(nSplats) * 16, 0.0f);
        double stepLoss = 0.0;

        for (size_t vi = 0; vi < views.size(); ++vi) {
            DiffTapeState sub;
            sub.recording = true;

            brotensor::Tensor curT = brotensor::Tensor::from_host_on(dev, splatHost.data(), nSplats, 16);
            ev::Persistent pJs(brotensor::api::createGpuTensorValue(std::move(curT)));
            brotensor::Tensor* pPtr = brotensor::api::getTensorFromHandle(pJs.get());
            const int pSlot = sub.ensureSlot(pJs.get(), pPtr, true);

            ev::Persistent outJs(executeGpuSplatRender(sub, pJs.get(), pPtr, views[vi].cam, views[vi].width, views[vi].height));
            brotensor::Tensor* outPtr = brotensor::api::getTensorFromHandle(outJs.get());
            if (!outPtr) return ev::undefined();

            // Photometric MSE loss on GPU (host-accumulated scalar + exact dOut)
            const int nElem = views[vi].width * views[vi].height * 4;
            std::vector<float> predH(static_cast<size_t>(nElem));
            std::vector<float> tgtH(static_cast<size_t>(nElem));
            outPtr->copy_to_host_raw(predH.data(), predH.size() * sizeof(float));
            views[vi].target.copy_to_host_raw(tgtH.data(), tgtH.size() * sizeof(float));

            double vLoss = 0.0;
            std::vector<float> dOutH(static_cast<size_t>(nElem));
            const float invN = 2.0f / static_cast<float>(nElem);
            for (int k = 0; k < nElem; ++k) {
                const float diff = predH[k] - tgtH[k];
                vLoss += static_cast<double>(diff) * static_cast<double>(diff);
                dOutH[k] = diff * invN;
            }
            vLoss /= static_cast<double>(nElem);
            stepLoss += vLoss;

            const int outSlot = sub.ensureSlot(outJs.get(), outPtr, true);
            sub.slots[outSlot].grad = brotensor::Tensor::from_host_on(dev, dOutH.data(), views[vi].width * views[vi].height, 4);
            sub.slots[outSlot].hasGrad = true;

            std::string bErr;
            if (!backwardSplatRenderOp(sub, sub.ops.back(), &bErr)) {
                return ev::throwError("DiffTape.fitSplats: backward failed: " + bErr);
            }
            if (sub.slots[pSlot].hasGrad) {
                std::vector<float> gH = sub.slots[pSlot].grad.to_host_vector();
                for (size_t k = 0; k < totalGrad.size() && k < gH.size(); ++k) {
                    if (std::isfinite(gH[k])) totalGrad[k] += gH[k];
                }
            }
        }

        stepLoss /= static_cast<double>(views.size());
        const float invV = 1.0f / static_cast<float>(views.size());
        for (float& g : totalGrad) g *= invV;

        if (initialLoss < 0.0) initialLoss = stepLoss;
        finalLoss = stepLoss;

        // Track per-splat positional gradient magnitude for adaptive densification
        for (int i = 0; i < nSplats; ++i) {
            const float gx = totalGrad[i * 16 + 0];
            const float gy = totalGrad[i * 16 + 1];
            const float gz = totalGrad[i * 16 + 2];
            gradAccum[i] += std::sqrt(gx * gx + gy * gy + gz * gz);
        }
        ++gradAccumSteps;

        // Adam step with per-attribute LR and projection onto valid splat domains
        ++adamStepCount;
        const float bc1 = 1.0f - std::pow(beta1, static_cast<float>(adamStepCount));
        const float bc2 = 1.0f - std::pow(beta2, static_cast<float>(adamStepCount));
        for (int i = 0; i < nSplats; ++i) {
            for (int c = 0; c < 16; ++c) {
                if (colLrs[c] <= 0.0f) continue;
                const size_t idx = static_cast<size_t>(i * 16 + c);
                const float g = totalGrad[idx];
                mBuf[idx] = beta1 * mBuf[idx] + (1.0f - beta1) * g;
                vBuf[idx] = beta2 * vBuf[idx] + (1.0f - beta2) * g * g;
                const float mHat = mBuf[idx] / bc1;
                const float vHat = vBuf[idx] / bc2;
                splatHost[idx] -= colLrs[c] * mHat / (std::sqrt(vHat) + eps);
            }
            float* r = &splatHost[static_cast<size_t>(i) * 16];
            r[3] = std::clamp(r[3], 0.005f, 1.0f);
            r[4] = std::clamp(r[4], 1e-3f, 2.0f);
            r[5] = std::clamp(r[5], 1e-3f, 2.0f);
            r[6] = std::clamp(r[6], 1e-3f, 2.0f);
            normalizeQuat(&r[8]);
            r[12] = std::clamp(r[12], 0.0f, 1.0f);
            r[13] = std::clamp(r[13], 0.0f, 1.0f);
            r[14] = std::clamp(r[14], 0.0f, 1.0f);
        }

        // Adaptive Densification & Pruning (clone / split / prune)
        if (densifyInterval > 0 && step < densifyUntil && (step % densifyInterval) == 0 && gradAccumSteps > 0) {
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

            for (int i = 0; i < nSplats; ++i) {
                const float* r = &splatHost[static_cast<size_t>(i) * 16];
                const float* mr = &mBuf[static_cast<size_t>(i) * 16];
                const float* vr = &vBuf[static_cast<size_t>(i) * 16];
                const float avgG = gradAccum[i] / static_cast<float>(gradAccumSteps);
                const float maxSc = std::max({r[4], r[5], r[6]});

                // Prune transparent splats (always keep at least 1 splat)
                if (r[3] < minOpacity && (static_cast<int>(nextS.size() / 16) + (nSplats - i - 1)) >= 1) {
                    ++totalPruned;
                    continue;
                }

                const int curOut = static_cast<int>(nextS.size() / 16);
                if (avgG > gradThresh && curOut + 2 <= maxSplats) {
                    if (maxSc > splitScale) {
                        // Split along principal local axis into 2 smaller splats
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
                    } else {
                        // Clone: keep original + add copy nudged along -grad_pos
                        pushRow(r, mr, vr);
                        float cloneR[16];
                        std::memcpy(cloneR, r, 16 * sizeof(float));
                        const float gx = totalGrad[i * 16 + 0], gy = totalGrad[i * 16 + 1], gz = totalGrad[i * 16 + 2];
                        const float gn = std::sqrt(gx * gx + gy * gy + gz * gz) + 1e-8f;
                        const float nudge = 0.25f * maxSc;
                        cloneR[0] -= (gx / gn) * nudge;
                        cloneR[1] -= (gy / gn) * nudge;
                        cloneR[2] -= (gz / gn) * nudge;
                        pushRow(cloneR, zeros, zeros);
                        ++totalCloned;
                    }
                } else {
                    pushRow(r, mr, vr);
                }
            }

            if (!nextS.empty()) {
                splatHost = std::move(nextS);
                mBuf = std::move(nextM);
                vBuf = std::move(nextV);
                nSplats = static_cast<int>(splatHost.size() / 16);
                gradAccum.assign(static_cast<size_t>(nSplats), 0.0f);
                gradAccumSteps = 0;
            }
        }
    }

    if (liveNode) {
        pushSplatRowsToNode(liveNode, splatHost, nSplats);
    }

    brotensor::Tensor finalT = brotensor::Tensor::from_host_on(dev, splatHost.data(), nSplats, 16);
    ev::Persistent finalJs(brotensor::api::createGpuTensorValue(std::move(finalT)));

    ev::ObjectBuilder out;
    out.set("splats", finalJs.get());
    out.set("initialLoss", ev::fromDouble(initialLoss));
    out.set("finalLoss", ev::fromDouble(finalLoss));
    out.set("initialCount", ev::fromDouble(initialCount));
    out.set("finalCount", ev::fromDouble(nSplats));
    out.set("cloned", ev::fromDouble(totalCloned));
    out.set("split", ev::fromDouble(totalSplit));
    out.set("pruned", ev::fromDouble(totalPruned));
    out.set("steps", ev::fromDouble(steps));
    return out.get();
}

}  // namespace

void registerDiffTapeSplatFitMethods(ev::ObjectBuilder& b) {
    b.def("fitSplats", 3, js_tapeFitSplats);
}

}  // namespace bro::bronze_host::diff_tape_detail
