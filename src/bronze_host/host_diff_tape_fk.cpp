// Differentiable Hierarchical Skeleton Forward Kinematics (`tape.skeletonFk`):
// Exact forward and reverse-mode VJP through an arbitrary topological bone tree
// supporting Euler XYZ (B, 3) or delta-quaternion (B, 4) joint rotations,
// differentiable bone offsets (`restLocalPos`) and root translation (`rootPos`),
// feeding directly into GPU `tape.skinMesh` and optional live `SkinnedMeshNode`
// skinning-matrix updates (`pushToNode`).

#include "bronze_host/host_diff_tape_internal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

struct Vec3 {
    double x = 0.0, y = 0.0, z = 0.0;
};

struct Quat {
    double x = 0.0, y = 0.0, z = 0.0, w = 0.0;
};

inline Quat qNorm(const Quat& q, double& invLen) {
    const double n2 = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    const double n = std::sqrt(std::max(n2, 1e-16));
    invLen = 1.0 / n;
    return {q.x * invLen, q.y * invLen, q.z * invLen, q.w * invLen};
}

inline Quat qNormBwd(const Quat& qUnit, double invLen, const Quat& gUnit) {
    const double dot = gUnit.x * qUnit.x + gUnit.y * qUnit.y + gUnit.z * qUnit.z + gUnit.w * qUnit.w;
    return {
        (gUnit.x - dot * qUnit.x) * invLen,
        (gUnit.y - dot * qUnit.y) * invLen,
        (gUnit.z - dot * qUnit.z) * invLen,
        (gUnit.w - dot * qUnit.w) * invLen,
    };
}

inline Quat qMul(const Quat& a, const Quat& b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
    };
}

inline void qMulBwd(const Quat& a, const Quat& b, const Quat& gc, Quat& ga, Quat& gb) {
    ga.x += gc.x * b.w - gc.y * b.z + gc.z * b.y - gc.w * b.x;
    ga.y += gc.x * b.z + gc.y * b.w - gc.z * b.x - gc.w * b.y;
    ga.z += -gc.x * b.y + gc.y * b.x + gc.z * b.w - gc.w * b.z;
    ga.w += gc.x * b.x + gc.y * b.y + gc.z * b.z + gc.w * b.w;

    gb.x += gc.x * a.w + gc.y * a.z - gc.z * a.y - gc.w * a.x;
    gb.y += -gc.x * a.z + gc.y * a.w + gc.z * a.x - gc.w * a.y;
    gb.z += gc.x * a.y - gc.y * a.x + gc.z * a.w - gc.w * a.z;
    gb.w += gc.x * a.x + gc.y * a.y + gc.z * a.z + gc.w * a.w;
}

inline Vec3 qRot(const Quat& q, const Vec3& v) {
    const double tx = 2.0 * (q.y * v.z - q.z * v.y);
    const double ty = 2.0 * (q.z * v.x - q.x * v.z);
    const double tz = 2.0 * (q.x * v.y - q.y * v.x);
    return {
        v.x + q.w * tx + (q.y * tz - q.z * ty),
        v.y + q.w * ty + (q.z * tx - q.x * tz),
        v.z + q.w * tz + (q.x * ty - q.y * tx),
    };
}

inline void qRotBwd(const Quat& q, const Vec3& v, const Vec3& gr, Quat& gq, Vec3& gv) {
    const double tx = 2.0 * (q.y * v.z - q.z * v.y);
    const double ty = 2.0 * (q.z * v.x - q.x * v.z);
    const double tz = 2.0 * (q.x * v.y - q.y * v.x);

    gq.w += gr.x * tx + gr.y * ty + gr.z * tz;
    const double gtx = q.w * gr.x + (gr.y * q.z - gr.z * q.y);
    const double gty = q.w * gr.y + (gr.z * q.x - gr.x * q.z);
    const double gtz = q.w * gr.z + (gr.x * q.y - gr.y * q.x);

    gq.x += (ty * gr.z - tz * gr.y) + 2.0 * (v.y * gtz - v.z * gty);
    gq.y += (tz * gr.x - tx * gr.z) + 2.0 * (v.z * gtx - v.x * gtz);
    gq.z += (tx * gr.y - ty * gr.x) + 2.0 * (v.x * gty - v.y * gtx);

    gv.x += gr.x + 2.0 * (gty * q.z - gtz * q.y);
    gv.y += gr.y + 2.0 * (gtz * q.x - gtx * q.z);
    gv.z += gr.z + 2.0 * (gtx * q.y - gty * q.x);
}

inline Quat eulerXyzToQuat(double rx, double ry, double rz) {
    const Quat qx{std::sin(0.5 * rx), 0.0, 0.0, std::cos(0.5 * rx)};
    const Quat qy{0.0, std::sin(0.5 * ry), 0.0, std::cos(0.5 * ry)};
    const Quat qz{0.0, 0.0, std::sin(0.5 * rz), std::cos(0.5 * rz)};
    return qMul(qz, qMul(qy, qx));
}

inline Vec3 eulerXyzToQuatBwd(double rx, double ry, double rz, const Quat& gq) {
    const double sx = std::sin(0.5 * rx), cx = std::cos(0.5 * rx);
    const double sy = std::sin(0.5 * ry), cy = std::cos(0.5 * ry);
    const double sz = std::sin(0.5 * rz), cz = std::cos(0.5 * rz);
    const Quat qx{sx, 0.0, 0.0, cx};
    const Quat qy{0.0, sy, 0.0, cy};
    const Quat qz{0.0, 0.0, sz, cz};
    const Quat qyx = qMul(qy, qx);

    Quat gqz{}, gqyx{}, gqy{}, gqx{};
    qMulBwd(qz, qyx, gq, gqz, gqyx);
    qMulBwd(qy, qx, gqyx, gqy, gqx);

    return {
        0.5 * (gqx.x * cx - gqx.w * sx),
        0.5 * (gqy.y * cy - gqy.w * sy),
        0.5 * (gqz.z * cz - gqz.w * sz),
    };
}

// Column-major 4x4 skinning matrix M = T(worldPos) * R(worldQuat) * T(-bindPos)
inline void writeSkinMat4(float* dst, const Vec3& wp, const Quat& wq, const Vec3& bp) {
    const double x = wq.x, y = wq.y, z = wq.z, w = wq.w;
    const double xx = x * x, yy = y * y, zz = z * z;
    const double xy = x * y, xz = x * z, yz = y * z;
    const double wx = w * x, wy = w * y, wz = w * z;

    const double r00 = 1.0 - 2.0 * (yy + zz), r01 = 2.0 * (xy - wz), r02 = 2.0 * (xz + wy);
    const double r10 = 2.0 * (xy + wz), r11 = 1.0 - 2.0 * (xx + zz), r12 = 2.0 * (yz - wx);
    const double r20 = 2.0 * (xz - wy), r21 = 2.0 * (yz + wx), r22 = 1.0 - 2.0 * (xx + yy);

    const double tx = wp.x - (r00 * bp.x + r01 * bp.y + r02 * bp.z);
    const double ty = wp.y - (r10 * bp.x + r11 * bp.y + r12 * bp.z);
    const double tz = wp.z - (r20 * bp.x + r21 * bp.y + r22 * bp.z);

    dst[0] = static_cast<float>(r00); dst[1] = static_cast<float>(r10); dst[2] = static_cast<float>(r20); dst[3] = 0.0f;
    dst[4] = static_cast<float>(r01); dst[5] = static_cast<float>(r11); dst[6] = static_cast<float>(r21); dst[7] = 0.0f;
    dst[8] = static_cast<float>(r02); dst[9] = static_cast<float>(r12); dst[10] = static_cast<float>(r22); dst[11] = 0.0f;
    dst[12] = static_cast<float>(tx); dst[13] = static_cast<float>(ty); dst[14] = static_cast<float>(tz); dst[15] = 1.0f;
}

std::vector<float> readTensorHostF32(const brotensor::Tensor& t) {
    brotensor::Tensor cpu = (t.device == brotensor::Device::CPU && t.dtype == brotensor::Dtype::FP32)
        ? t
        : (t.dtype == brotensor::Dtype::FP32 ? t.to(brotensor::Device::CPU)
                                             : [&] {
                                                   brotensor::Tensor c = t.to(brotensor::Device::CPU);
                                                   brotensor::Tensor f = brotensor::Tensor::zeros(c.rows, c.cols, brotensor::Dtype::FP32);
                                                   brotensor::cast(c, f, brotensor::Dtype::FP32);
                                                   return f;
                                               }());
    const size_t n = static_cast<size_t>(cpu.rows) * static_cast<size_t>(cpu.cols);
    std::vector<float> out(n);
    if (n > 0) std::memcpy(out.data(), cpu.data, n * sizeof(float));
    return out;
}

// tape.skeletonFk(parents, restLocalPos, restLocalQuat, jointRot, opts?)
//   -> { bonePos: GpuTensor(B,3), boneQuat: GpuTensor(B,4) }
Value js_tapeSkeletonFk(Value self, std::span<const Value> args) {
    auto* st = tapeOf(self, "DiffTape.skeletonFk");
    if (!st) return ev::undefined();
    if (args.size() < 4) {
        return ev::throwTypeError(
            "DiffTape.skeletonFk: expects (parents, restLocalPos, restLocalQuat, jointRot, opts?)");
    }
    if (!ev::isArray(args[0])) {
        return ev::throwTypeError("DiffTape.skeletonFk: parents must be an Array of bone parent indices");
    }
    brotensor::Tensor* restPosT = requireTapeTensor(args[1], "DiffTape.skeletonFk");
    brotensor::Tensor* restQuatT = requireTapeTensor(args[2], "DiffTape.skeletonFk");
    brotensor::Tensor* jointRotT = requireTapeTensor(args[3], "DiffTape.skeletonFk");
    if (!restPosT || !restQuatT || !jointRotT) return ev::undefined();

    const int B = restPosT->rows;
    const bool isEuler = (jointRotT->cols == 3);
    const bool isQuat = (jointRotT->cols == 4);
    if (B <= 0 || restPosT->cols != 3 || restQuatT->rows != B || restQuatT->cols != 4 ||
        jointRotT->rows != B || (!isEuler && !isQuat)) {
        return ev::throwRangeError(
            "DiffTape.skeletonFk: expects restLocalPos(B,3), restLocalQuat(B,4), jointRot(B,3|4)");
    }

    Value lenV = ev::getProperty(args[0], "length");
    const int pLen = ev::isNumber(lenV) ? static_cast<int>(ev::toDouble(lenV)) : 0;
    if (pLen != B) {
        return ev::throwRangeError("DiffTape.skeletonFk: parents.length must equal bone count B");
    }
    std::vector<int> parents(static_cast<size_t>(B), -1);
    for (int b = 0; b < B; ++b) {
        Value pv = ev::getElement(args[0], static_cast<uint32_t>(b));
        int p = ev::isNumber(pv) ? static_cast<int>(ev::toDouble(pv)) : -1;
        if (p >= b || p < -1) {
            return ev::throwRangeError(
                "DiffTape.skeletonFk: parents must be topologically ordered (-1 <= parent[b] < b)");
        }
        parents[b] = p;
    }

    // Optional args
    Value rootPosJs = ev::undefined();
    brotensor::Tensor* rootPosT = nullptr;
    brotensor::Tensor* bindPosT = nullptr;
    ev::Persistent pushNodeP(ev::undefined());
    if (args.size() >= 5 && ev::isObject(args[4])) {
        const ev::Options opts(args[4], "DiffTape.skeletonFk", {"rootPos", "bindPositions", "pushToNode"});
        Value rpV = opts.get("rootPos");
        if (ev::isObject(rpV)) {
            rootPosT = brotensor::api::getTensorFromHandle(rpV);
            if (!rootPosT || rootPosT->rows * rootPosT->cols != 3) {
                return ev::throwRangeError("DiffTape.skeletonFk: opts.rootPos must have 3 elements");
            }
            rootPosJs = rpV;
        }
        Value bpV = opts.get("bindPositions");
        if (ev::isObject(bpV)) {
            bindPosT = brotensor::api::getTensorFromHandle(bpV);
            if (!bindPosT || bindPosT->rows != B || bindPosT->cols != 3) {
                return ev::throwRangeError("DiffTape.skeletonFk: opts.bindPositions must be (B, 3)");
            }
        }
        Value pnV = opts.get("pushToNode");
        if (ev::isObject(pnV)) pushNodeP.set(pnV);
    }

    const std::vector<float> rpHost = readTensorHostF32(*restPosT);
    const std::vector<float> rqHost = readTensorHostF32(*restQuatT);
    const std::vector<float> jrHost = readTensorHostF32(*jointRotT);
    Vec3 rootPos{0.0, 0.0, 0.0};
    if (rootPosT) {
        auto rv = readTensorHostF32(*rootPosT);
        rootPos = {rv[0], rv[1], rv[2]};
    }

    struct SavedFk {
        brotensor::Device dev;
        int B = 0;
        bool isEuler = true;
        int restPosSlot = -1, restQuatSlot = -1, jointRotSlot = -1, rootPosSlot = -1;
        int rootRows = 1, rootCols = 3;
        int outPosSlot = -1, outQuatSlot = -1;
        std::vector<int> parents;
        std::vector<Vec3> restPos;
        std::vector<Quat> restQUnit;
        std::vector<double> restQInvLen;
        std::vector<Quat> deltaQUnit;
        std::vector<double> deltaQInvLen;
        std::vector<Vec3> eulerAngles;
        std::vector<Quat> localQ;
        std::vector<Vec3> worldPos;
        std::vector<Quat> worldQ;
    };

    auto sv = std::make_shared<SavedFk>();
    sv->dev = jointRotT->device;
    sv->B = B;
    sv->isEuler = isEuler;
    sv->parents = parents;
    sv->restPos.resize(B);
    sv->restQUnit.resize(B);
    sv->restQInvLen.resize(B);
    sv->deltaQUnit.resize(B);
    sv->deltaQInvLen.resize(B, 1.0);
    sv->eulerAngles.resize(B);
    sv->localQ.resize(B);
    sv->worldPos.resize(B);
    sv->worldQ.resize(B);

    std::vector<float> outPosHost(static_cast<size_t>(B * 3));
    std::vector<float> outQuatHost(static_cast<size_t>(B * 4));

    for (int b = 0; b < B; ++b) {
        sv->restPos[b] = {rpHost[b * 3 + 0], rpHost[b * 3 + 1], rpHost[b * 3 + 2]};
        const Quat rqRaw{rqHost[b * 4 + 0], rqHost[b * 4 + 1], rqHost[b * 4 + 2], rqHost[b * 4 + 3]};
        sv->restQUnit[b] = qNorm(rqRaw, sv->restQInvLen[b]);

        if (isEuler) {
            const Vec3 ea{jrHost[b * 3 + 0], jrHost[b * 3 + 1], jrHost[b * 3 + 2]};
            sv->eulerAngles[b] = ea;
            sv->deltaQUnit[b] = eulerXyzToQuat(ea.x, ea.y, ea.z);
        } else {
            const Quat dqRaw{jrHost[b * 4 + 0], jrHost[b * 4 + 1], jrHost[b * 4 + 2], jrHost[b * 4 + 3]};
            sv->deltaQUnit[b] = qNorm(dqRaw, sv->deltaQInvLen[b]);
        }

        sv->localQ[b] = qMul(sv->restQUnit[b], sv->deltaQUnit[b]);
        const int p = parents[b];
        if (p < 0) {
            sv->worldPos[b] = {rootPos.x + sv->restPos[b].x, rootPos.y + sv->restPos[b].y, rootPos.z + sv->restPos[b].z};
            sv->worldQ[b] = sv->localQ[b];
        } else {
            const Vec3 rotOff = qRot(sv->worldQ[p], sv->restPos[b]);
            sv->worldPos[b] = {
                sv->worldPos[p].x + rotOff.x,
                sv->worldPos[p].y + rotOff.y,
                sv->worldPos[p].z + rotOff.z,
            };
            sv->worldQ[b] = qMul(sv->worldQ[p], sv->localQ[b]);
        }

        outPosHost[b * 3 + 0] = static_cast<float>(sv->worldPos[b].x);
        outPosHost[b * 3 + 1] = static_cast<float>(sv->worldPos[b].y);
        outPosHost[b * 3 + 2] = static_cast<float>(sv->worldPos[b].z);
        outQuatHost[b * 4 + 0] = static_cast<float>(sv->worldQ[b].x);
        outQuatHost[b * 4 + 1] = static_cast<float>(sv->worldQ[b].y);
        outQuatHost[b * 4 + 2] = static_cast<float>(sv->worldQ[b].z);
        outQuatHost[b * 4 + 3] = static_cast<float>(sv->worldQ[b].w);
    }

    // Optional live push to a SkinnedMeshNode via setSkinningMatrices(Float32Array)
    if (ev::isObject(pushNodeP.get())) {
        Value setFn = ev::getProperty(pushNodeP.get(), "setSkinningMatrices");
        if (ev::isFunction(setFn)) {
            std::vector<Vec3> bindPos(B);
            if (bindPosT) {
                auto bpH = readTensorHostF32(*bindPosT);
                for (int b = 0; b < B; ++b) bindPos[b] = {bpH[b * 3 + 0], bpH[b * 3 + 1], bpH[b * 3 + 2]};
            } else {
                // Default rest world bind positions (zero joint rotations)
                std::vector<Quat> restWQ(B);
                for (int b = 0; b < B; ++b) {
                    const int p = parents[b];
                    if (p < 0) {
                        bindPos[b] = sv->restPos[b];
                        restWQ[b] = sv->restQUnit[b];
                    } else {
                        const Vec3 off = qRot(restWQ[p], sv->restPos[b]);
                        bindPos[b] = {bindPos[p].x + off.x, bindPos[p].y + off.y, bindPos[p].z + off.z};
                        restWQ[b] = qMul(restWQ[p], sv->restQUnit[b]);
                    }
                }
            }
            ev::Persistent matsTa(ev::createTypedArray(ev::elements::Float32, static_cast<uint32_t>(B * 16)));
            if (auto info = ev::typedArrayInfo(matsTa.get())) {
                auto* dst = reinterpret_cast<float*>(info.data);
                for (int b = 0; b < B; ++b) {
                    writeSkinMat4(dst + b * 16, sv->worldPos[b], sv->worldQ[b], bindPos[b]);
                }
            }
            Value argv[1] = {matsTa.get()};
            auto r = ev::call(setFn, pushNodeP.get(), std::span<const Value>(argv, 1));
            if (r.thrown) return ev::throwValue(r.value);
        }
    }

    brotensor::Tensor* outPosPtr = nullptr;
    brotensor::Tensor* outQuatPtr = nullptr;
    ev::Persistent outPosJs(st->allocArenaOutput(sv->dev, B, 3, brotensor::Dtype::FP32, outPosPtr));
    ev::Persistent outQuatJs(st->allocArenaOutput(sv->dev, B, 4, brotensor::Dtype::FP32, outQuatPtr));
    if (!outPosPtr || !outQuatPtr) return ev::undefined();
    outPosPtr->copy_from_host_raw(outPosHost.data(), outPosHost.size() * sizeof(float));
    outQuatPtr->copy_from_host_raw(outQuatHost.data(), outQuatHost.size() * sizeof(float));

    sv->restPosSlot = st->ensureSlot(args[1], restPosT, false);
    sv->restQuatSlot = st->ensureSlot(args[2], restQuatT, false);
    sv->jointRotSlot = st->ensureSlot(args[3], jointRotT, false);
    if (rootPosT) {
        sv->rootPosSlot = st->ensureSlot(rootPosJs, rootPosT, false);
        sv->rootRows = rootPosT->rows;
        sv->rootCols = rootPosT->cols;
    }

    const bool anyReq = st->slots[sv->restPosSlot].requiresGrad ||
                        st->slots[sv->restQuatSlot].requiresGrad ||
                        st->slots[sv->jointRotSlot].requiresGrad ||
                        (sv->rootPosSlot >= 0 && st->slots[sv->rootPosSlot].requiresGrad);
    sv->outPosSlot = st->ensureSlot(outPosJs.get(), outPosPtr, anyReq);
    sv->outQuatSlot = st->ensureSlot(outQuatJs.get(), outQuatPtr, anyReq);

    if (anyReq && st->recording) {
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = sv->outPosSlot;
        op.customBackward = [sv](DiffTapeState& tapeSt, const TapeOp&, std::string*) -> bool {
            const bool hasP = tapeSt.slots[sv->outPosSlot].hasGrad;
            const bool hasQ = tapeSt.slots[sv->outQuatSlot].hasGrad;
            if (!hasP && !hasQ) return true;

            const int B = sv->B;
            std::vector<Vec3> gWorldPos(B);
            std::vector<Quat> gWorldQ(B);
            if (hasP) {
                auto gp = readTensorHostF32(tapeSt.slots[sv->outPosSlot].grad);
                for (int b = 0; b < B; ++b) gWorldPos[b] = {gp[b * 3 + 0], gp[b * 3 + 1], gp[b * 3 + 2]};
            }
            if (hasQ) {
                auto gq = readTensorHostF32(tapeSt.slots[sv->outQuatSlot].grad);
                for (int b = 0; b < B; ++b) gWorldQ[b] = {gq[b * 4 + 0], gq[b * 4 + 1], gq[b * 4 + 2], gq[b * 4 + 3]};
            }

            std::vector<float> gRestPos(static_cast<size_t>(B * 3), 0.0f);
            std::vector<float> gRestQuat(static_cast<size_t>(B * 4), 0.0f);
            std::vector<float> gJointRot(static_cast<size_t>(B * (sv->isEuler ? 3 : 4)), 0.0f);
            Vec3 gRootPos{0.0, 0.0, 0.0};

            for (int b = B - 1; b >= 0; --b) {
                const int p = sv->parents[b];
                Quat gLocalQ{};
                Vec3 gRestP{};

                if (p < 0) {
                    gRootPos.x += gWorldPos[b].x;
                    gRootPos.y += gWorldPos[b].y;
                    gRootPos.z += gWorldPos[b].z;
                    gRestP = gWorldPos[b];
                    gLocalQ = gWorldQ[b];
                } else {
                    gWorldPos[p].x += gWorldPos[b].x;
                    gWorldPos[p].y += gWorldPos[b].y;
                    gWorldPos[p].z += gWorldPos[b].z;

                    qRotBwd(sv->worldQ[p], sv->restPos[b], gWorldPos[b], gWorldQ[p], gRestP);
                    qMulBwd(sv->worldQ[p], sv->localQ[b], gWorldQ[b], gWorldQ[p], gLocalQ);
                }

                Quat gRestQU{}, gDeltaQU{};
                qMulBwd(sv->restQUnit[b], sv->deltaQUnit[b], gLocalQ, gRestQU, gDeltaQU);

                const Quat gRestQRaw = qNormBwd(sv->restQUnit[b], sv->restQInvLen[b], gRestQU);
                gRestPos[b * 3 + 0] = static_cast<float>(gRestP.x);
                gRestPos[b * 3 + 1] = static_cast<float>(gRestP.y);
                gRestPos[b * 3 + 2] = static_cast<float>(gRestP.z);
                gRestQuat[b * 4 + 0] = static_cast<float>(gRestQRaw.x);
                gRestQuat[b * 4 + 1] = static_cast<float>(gRestQRaw.y);
                gRestQuat[b * 4 + 2] = static_cast<float>(gRestQRaw.z);
                gRestQuat[b * 4 + 3] = static_cast<float>(gRestQRaw.w);

                if (sv->isEuler) {
                    const Vec3 ge = eulerXyzToQuatBwd(
                        sv->eulerAngles[b].x, sv->eulerAngles[b].y, sv->eulerAngles[b].z, gDeltaQU);
                    gJointRot[b * 3 + 0] = static_cast<float>(ge.x);
                    gJointRot[b * 3 + 1] = static_cast<float>(ge.y);
                    gJointRot[b * 3 + 2] = static_cast<float>(ge.z);
                } else {
                    const Quat gDeltaRaw = qNormBwd(sv->deltaQUnit[b], sv->deltaQInvLen[b], gDeltaQU);
                    gJointRot[b * 4 + 0] = static_cast<float>(gDeltaRaw.x);
                    gJointRot[b * 4 + 1] = static_cast<float>(gDeltaRaw.y);
                    gJointRot[b * 4 + 2] = static_cast<float>(gDeltaRaw.z);
                    gJointRot[b * 4 + 3] = static_cast<float>(gDeltaRaw.w);
                }
            }

            if (tapeSt.slots[sv->restPosSlot].requiresGrad) {
                tapeSt.accumulateGrad(sv->restPosSlot,
                    brotensor::Tensor::from_host_on(sv->dev, gRestPos.data(), B, 3));
            }
            if (tapeSt.slots[sv->restQuatSlot].requiresGrad) {
                tapeSt.accumulateGrad(sv->restQuatSlot,
                    brotensor::Tensor::from_host_on(sv->dev, gRestQuat.data(), B, 4));
            }
            if (tapeSt.slots[sv->jointRotSlot].requiresGrad) {
                tapeSt.accumulateGrad(sv->jointRotSlot,
                    brotensor::Tensor::from_host_on(sv->dev, gJointRot.data(), B, sv->isEuler ? 3 : 4));
            }
            if (sv->rootPosSlot >= 0 && tapeSt.slots[sv->rootPosSlot].requiresGrad) {
                float gr[3] = {static_cast<float>(gRootPos.x), static_cast<float>(gRootPos.y), static_cast<float>(gRootPos.z)};
                tapeSt.accumulateGrad(sv->rootPosSlot,
                    brotensor::Tensor::from_host_on(sv->dev, gr, sv->rootRows, sv->rootCols));
            }
            return true;
        };
        st->ops.push_back(std::move(op));
    }

    ev::ObjectBuilder out;
    out.set("bonePos", outPosJs.get());
    out.set("boneQuat", outQuatJs.get());
    return out.get();
}

} // namespace

void registerDiffTapeFkMethods(ev::ObjectBuilder& b) {
    b.def("skeletonFk", 4, js_tapeSkeletonFk);
}

} // namespace bro::bronze_host::diff_tape_detail
