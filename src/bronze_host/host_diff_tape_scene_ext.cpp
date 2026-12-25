// Scene realism extensions for `DiffTape.bindSceneNode` & `DiffTape.renderScene`:
//   - Live PBR `albedoMap` RGBA8 <-> FP32 texture binding on `MeshNode`
//   - Live `skinPalette` (B, 16) bone matrix binding on `SkinnedMeshNode`
//   - Live `splats` (N, 16) Gaussian splat cloud binding on `GaussianSplatNode`
//   - Exact alpha-over splat/mesh compositing with reverse-mode VJP

#include "bronze_host/host_diff_tape_scene_ext.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

constexpr float kShC0 = 0.28209479177387814f;

void readFloatVec(const brotensor::Tensor* t, std::vector<float>& out) {
    const size_t n = static_cast<size_t>(t->rows) * static_cast<size_t>(t->cols);
    out.resize(n);
    if (n > 0) t->copy_to_host_raw(out.data(), n * sizeof(float));
}

void writeFloatVec(brotensor::Tensor* t, const std::vector<float>& src) {
    if (!src.empty()) t->copy_from_host_raw(src.data(), src.size() * sizeof(float));
}

}  // namespace

M4 matMul(const M4& A, const M4& B) {
    M4 C{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float s = 0.0f;
            for (int k = 0; k < 4; ++k) s += A[r * 4 + k] * B[k * 4 + c];
            C[r * 4 + c] = s;
        }
    }
    return C;
}

M4 matIdent() {
    return {1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1};
}

TrsDeriv buildTrs(const float pos[3], const float rot[3], const float scl[3]) {
    const float cx = std::cos(rot[0]), sx = std::sin(rot[0]);
    const float cy = std::cos(rot[1]), sy = std::sin(rot[1]);
    const float cz = std::cos(rot[2]), sz = std::sin(rot[2]);

    TrsDeriv out{};
    out.R = {
        cz * cy,  cz * sy * sx - sz * cx,  cz * sy * cx + sz * sx,
        sz * cy,  sz * sy * sx + cz * cx,  sz * sy * cx - cz * sx,
        -sy,      cy * sx,                 cy * cx,
    };
    const std::array<float, 9> dR_x = {
        0.0f,  cz * sy * cx + sz * sx,  -cz * sy * sx + sz * cx,
        0.0f,  sz * sy * cx - cz * sx,  -sz * sy * sx - cz * cx,
        0.0f,  cy * cx,                 -cy * sx,
    };
    const std::array<float, 9> dR_y = {
        -cz * sy,  cz * cy * sx,  cz * cy * cx,
        -sz * sy,  sz * cy * sx,  sz * cy * cx,
        -cy,      -sy * sx,      -sy * cx,
    };
    const std::array<float, 9> dR_z = {
        -sz * cy,  -sz * sy * sx - cz * cx,  -sz * sy * cx + cz * sx,
         cz * cy,   cz * sy * sx - sz * cx,   cz * sy * cx + sz * sx,
         0.0f,      0.0f,                     0.0f,
    };

    out.M = matIdent();
    out.dRx = {}; out.dRy = {}; out.dRz = {};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out.M[r * 4 + c] = out.R[r * 3 + c] * scl[c];
            out.dRx[r * 4 + c] = dR_x[r * 3 + c] * scl[c];
            out.dRy[r * 4 + c] = dR_y[r * 3 + c] * scl[c];
            out.dRz[r * 4 + c] = dR_z[r * 3 + c] * scl[c];
        }
        out.M[r * 4 + 3] = pos[r];
    }
    return out;
}

float inner4x4(const M4& A, const M4& B) {
    float s = 0.0f;
    for (int i = 0; i < 16; ++i) s += A[i] * B[i];
    return s;
}

void matMulBwd(const M4& A, const M4& B, const M4& dC, M4& dA, M4& dB) {
    dA = {}; dB = {};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            float sa = 0.0f, sb = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sa += dC[r * 4 + k] * B[c * 4 + k];
                sb += A[k * 4 + r] * dC[k * 4 + c];
            }
            dA[r * 4 + c] = sa;
            dB[r * 4 + c] = sb;
        }
    }
}

void readSplatRowsFromNode(const scene::GaussianSplatNode* node, std::vector<float>& rows) {
    if (!node) { rows.clear(); return; }
    const size_t n = node->cloud().count();
    rows.assign(n * 16, 0.0f);
    if (n > 0) node->writeRows(rows.data());
}

void pushSplatRowsToNode(scene::GaussianSplatNode* node, const std::vector<float>& rows, int count) {
    if (!node || count <= 0 || rows.size() < static_cast<size_t>(count) * 16) return;
    bromesh::GaussianSplatCloud cloud;
    cloud.shDegree = 0;
    cloud.positions.resize(static_cast<size_t>(count) * 3);
    cloud.scales.resize(static_cast<size_t>(count) * 3);
    cloud.rotations.resize(static_cast<size_t>(count) * 4);
    cloud.opacities.resize(static_cast<size_t>(count));
    cloud.sh.resize(static_cast<size_t>(count) * 3);

    for (int i = 0; i < count; ++i) {
        const float* r = &rows[static_cast<size_t>(i) * 16];
        cloud.positions[i * 3 + 0] = r[0];
        cloud.positions[i * 3 + 1] = r[1];
        cloud.positions[i * 3 + 2] = r[2];
        cloud.opacities[i] = std::clamp(r[3], 0.0f, 1.0f);
        cloud.scales[i * 3 + 0] = std::max(r[4], 1e-4f);
        cloud.scales[i * 3 + 1] = std::max(r[5], 1e-4f);
        cloud.scales[i * 3 + 2] = std::max(r[6], 1e-4f);
        float qx = r[8], qy = r[9], qz = r[10], qw = r[11];
        const float qn = std::sqrt(qx * qx + qy * qy + qz * qz + qw * qw);
        if (qn > 1e-8f) { qx /= qn; qy /= qn; qz /= qn; qw /= qn; }
        else { qx = 0.0f; qy = 0.0f; qz = 0.0f; qw = 1.0f; }
        cloud.rotations[i * 4 + 0] = qx;
        cloud.rotations[i * 4 + 1] = qy;
        cloud.rotations[i * 4 + 2] = qz;
        cloud.rotations[i * 4 + 3] = qw;
        cloud.sh[i * 3 + 0] = (r[12] - 0.5f) / kShC0;
        cloud.sh[i * 3 + 1] = (r[13] - 0.5f) / kShC0;
        cloud.sh[i * 3 + 2] = (r[14] - 0.5f) / kShC0;
    }
    node->setCloud(std::move(cloud));
}

SceneExtraBindResult bindSceneExtraProp(DiffTapeState& st, scene::SceneNode* node,
                                        std::weak_ptr<scene::SceneGraph::LivenessToken> tok,
                                        const std::string& prop, brotensor::Device dev) {
    SceneExtraBindResult res;
    const uint32_t nodeId = node->id();

    if (prop == "albedoMap") {
        res.handled = true;
        if (node->type() != scene::SceneNode::Type::Mesh) {
            res.error = "DiffTape.bindSceneNode: 'albedoMap' requires MeshNode";
            return res;
        }
        auto* mn = static_cast<scene::MeshNode*>(node);
        const auto& tex = mn->baseColorTexture();
        if (tex.empty() || tex.width <= 0 || tex.height <= 0) {
            res.error = "DiffTape.bindSceneNode: 'albedoMap' requires a MeshNode with an initialized baseColorTexture";
            return res;
        }
        const int tw = tex.width, th = tex.height;
        const int nPix = tw * th;
        std::vector<float> init(static_cast<size_t>(nPix) * 3);
        for (int i = 0; i < nPix; ++i) {
            init[i * 3 + 0] = static_cast<float>(tex.rgba[i * 4 + 0]) / 255.0f;
            init[i * 3 + 1] = static_cast<float>(tex.rgba[i * 4 + 1]) / 255.0f;
            init[i * 3 + 2] = static_cast<float>(tex.rgba[i * 4 + 2]) / 255.0f;
        }

        auto pullImpl = [tok, nodeId, nPix](brotensor::Tensor* t) {
            auto tk = scene::reach(tok);
            if (!tk || !tk->graph) return;
            if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Mesh) {
                const auto& tx = static_cast<scene::MeshNode*>(n)->baseColorTexture();
                if (tx.width * tx.height == nPix) {
                    std::vector<float> f(static_cast<size_t>(nPix) * 3);
                    for (int i = 0; i < nPix; ++i) {
                        f[i * 3 + 0] = static_cast<float>(tx.rgba[i * 4 + 0]) / 255.0f;
                        f[i * 3 + 1] = static_cast<float>(tx.rgba[i * 4 + 1]) / 255.0f;
                        f[i * 3 + 2] = static_cast<float>(tx.rgba[i * 4 + 2]) / 255.0f;
                    }
                    writeFloatVec(t, f);
                }
            }
        };
        auto pushImpl = [tok, nodeId, tw, th, nPix](brotensor::Tensor* t) {
            auto tk = scene::reach(tok);
            if (!tk || !tk->graph) return;
            if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Mesh) {
                std::vector<float> f;
                readFloatVec(t, f);
                std::vector<uint8_t> rgba(static_cast<size_t>(nPix) * 4, 255);
                for (int i = 0; i < nPix; ++i) {
                    for (int c = 0; c < 3; ++c) {
                        f[i * 3 + c] = std::clamp(f[i * 3 + c], 0.0f, 1.0f);
                        rgba[i * 4 + c] = static_cast<uint8_t>(std::lround(f[i * 3 + c] * 255.0f));
                    }
                }
                writeFloatVec(t, f);
                static_cast<scene::MeshNode*>(n)->setBaseColorTexture(tw, th, rgba.data());
            }
        };

        brotensor::Tensor initT = brotensor::Tensor::from_host_on(dev, init.data(), nPix, 3);
        brotensor::Tensor* paramPtr = nullptr;
        Value paramJs = st.registerLiveParam("scene:" + std::to_string(nodeId) + ":albedoMap",
                                             std::move(initT), nullptr, nullptr, paramPtr);
        st.liveBindings.back().pullFromLive = [pullImpl, paramPtr]() { pullImpl(paramPtr); };
        st.liveBindings.back().pushToLive = [pushImpl, paramPtr]() { pushImpl(paramPtr); };
        ScenePropBinding sb;
        sb.nodeId = nodeId;
        sb.prop = prop;
        sb.paramJs.set(paramJs);
        sb.paramTensor = paramPtr;
        st.sceneBindings.push_back(std::move(sb));
        res.ok = true;
        res.paramJs = paramJs;
        return res;
    }

    if (prop == "skinPalette") {
        res.handled = true;
        auto* sm = (node->type() == scene::SceneNode::Type::Mesh)
            ? static_cast<scene::MeshNode*>(node)->asSkinnedMesh()
            : nullptr;
        if (!sm || !sm->skinReady()) {
            res.error = "DiffTape.bindSceneNode: 'skinPalette' requires a ready SkinnedMeshNode";
            return res;
        }
        const int B = sm->boneCount();
        std::vector<float> init = sm->skinPalette();
        if (static_cast<int>(init.size()) < B * 16) {
            init.assign(static_cast<size_t>(B) * 16, 0.0f);
            for (int b = 0; b < B; ++b) {
                init[b * 16 + 0] = init[b * 16 + 5] = init[b * 16 + 10] = init[b * 16 + 15] = 1.0f;
            }
        }

        auto pullImpl = [tok, nodeId, B](brotensor::Tensor* t) {
            auto tk = scene::reach(tok);
            if (!tk || !tk->graph) return;
            if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Mesh) {
                if (auto* s = static_cast<scene::MeshNode*>(n)->asSkinnedMesh(); s && s->boneCount() == B) {
                    writeFloatVec(t, s->skinPalette());
                }
            }
        };
        auto pushImpl = [tok, nodeId, B](brotensor::Tensor* t) {
            auto tk = scene::reach(tok);
            if (!tk || !tk->graph) return;
            if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Mesh) {
                if (auto* s = static_cast<scene::MeshNode*>(n)->asSkinnedMesh()) {
                    std::vector<float> f;
                    readFloatVec(t, f);
                    s->setSkinningMatrices(f.data(), static_cast<size_t>(B));
                }
            }
        };

        brotensor::Tensor initT = brotensor::Tensor::from_host_on(dev, init.data(), B, 16);
        brotensor::Tensor* paramPtr = nullptr;
        Value paramJs = st.registerLiveParam("scene:" + std::to_string(nodeId) + ":skinPalette",
                                             std::move(initT), nullptr, nullptr, paramPtr);
        st.liveBindings.back().pullFromLive = [pullImpl, paramPtr]() { pullImpl(paramPtr); };
        st.liveBindings.back().pushToLive = [pushImpl, paramPtr]() { pushImpl(paramPtr); };
        ScenePropBinding sb;
        sb.nodeId = nodeId;
        sb.prop = prop;
        sb.paramJs.set(paramJs);
        sb.paramTensor = paramPtr;
        st.sceneBindings.push_back(std::move(sb));
        res.ok = true;
        res.paramJs = paramJs;
        return res;
    }

    if (prop == "splats") {
        res.handled = true;
        if (node->type() != scene::SceneNode::Type::GaussianSplat) {
            res.error = "DiffTape.bindSceneNode: 'splats' requires GaussianSplatNode";
            return res;
        }
        auto* sn = static_cast<scene::GaussianSplatNode*>(node);
        std::vector<float> init;
        readSplatRowsFromNode(sn, init);
        const int nSplats = static_cast<int>(init.size() / 16);
        if (nSplats <= 0) {
            res.error = "DiffTape.bindSceneNode: GaussianSplatNode has empty cloud";
            return res;
        }

        auto pullImpl = [tok, nodeId, nSplats](brotensor::Tensor* t) {
            auto tk = scene::reach(tok);
            if (!tk || !tk->graph) return;
            if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::GaussianSplat) {
                std::vector<float> rows;
                readSplatRowsFromNode(static_cast<scene::GaussianSplatNode*>(n), rows);
                if (static_cast<int>(rows.size() / 16) == nSplats) writeFloatVec(t, rows);
            }
        };
        auto pushImpl = [tok, nodeId, nSplats](brotensor::Tensor* t) {
            auto tk = scene::reach(tok);
            if (!tk || !tk->graph) return;
            if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::GaussianSplat) {
                std::vector<float> rows;
                readFloatVec(t, rows);
                pushSplatRowsToNode(static_cast<scene::GaussianSplatNode*>(n), rows, nSplats);
            }
        };

        brotensor::Tensor initT = brotensor::Tensor::from_host_on(dev, init.data(), nSplats, 16);
        brotensor::Tensor* paramPtr = nullptr;
        Value paramJs = st.registerLiveParam("scene:" + std::to_string(nodeId) + ":splats",
                                             std::move(initT), nullptr, nullptr, paramPtr);
        st.liveBindings.back().pullFromLive = [pullImpl, paramPtr]() { pullImpl(paramPtr); };
        st.liveBindings.back().pushToLive = [pushImpl, paramPtr]() { pushImpl(paramPtr); };
        ScenePropBinding sb;
        sb.nodeId = nodeId;
        sb.prop = prop;
        sb.paramJs.set(paramJs);
        sb.paramTensor = paramPtr;
        st.sceneBindings.push_back(std::move(sb));
        res.ok = true;
        res.paramJs = paramJs;
        return res;
    }

    return res;
}

Value compositeSplatsOverImage(DiffTapeState& st, Value meshImgJs, brotensor::Tensor* meshImg,
                               Value splatImgJs, brotensor::Tensor* splatImg, brotensor::Device dev) {
    const int nPix = meshImg->rows;
    std::vector<float> mH(static_cast<size_t>(nPix) * 4);
    std::vector<float> sH(static_cast<size_t>(nPix) * 4);
    meshImg->copy_to_host_raw(mH.data(), mH.size() * sizeof(float));
    splatImg->copy_to_host_raw(sH.data(), sH.size() * sizeof(float));

    std::vector<float> outH(static_cast<size_t>(nPix) * 4);
    for (int i = 0; i < nPix; ++i) {
        const float sa = std::clamp(sH[i * 4 + 3], 0.0f, 1.0f);
        const float ma = std::clamp(mH[i * 4 + 3], 0.0f, 1.0f);
        const float oneMinusSa = 1.0f - sa;
        // splatRender outputs premultiplied RGB with alpha in ch 3 (when background = 0)
        for (int c = 0; c < 3; ++c) {
            outH[i * 4 + c] = sH[i * 4 + c] + oneMinusSa * mH[i * 4 + c];
        }
        outH[i * 4 + 3] = sa + oneMinusSa * ma;
    }

    brotensor::Tensor* outPtr = nullptr;
    Value outJs = st.allocArenaOutput(dev, nPix, 4, brotensor::Dtype::FP32, outPtr);
    outPtr->copy_from_host_raw(outH.data(), outH.size() * sizeof(float));

    const int sMesh = st.ensureSlot(meshImgJs, meshImg);
    const int sSplat = st.ensureSlot(splatImgJs, splatImg);
    const bool req = st.slots[sMesh].requiresGrad || st.slots[sSplat].requiresGrad;
    const int sOut = st.ensureSlot(outJs, outPtr, req);

    if (req && st.recording) {
        auto mSave = std::make_shared<std::vector<float>>(std::move(mH));
        auto sSave = std::make_shared<std::vector<float>>(std::move(sH));
        TapeOp op;
        op.kind = OpKind::CustomBackward;
        op.outSlot = sOut;
        op.customBackward = [mSave, sSave, sMesh, sSplat, sOut, nPix, dev](
                                DiffTapeState& tape, const TapeOp&, std::string*) -> bool {
            if (!tape.slots[sOut].hasGrad) return true;
            std::vector<float> dOut = tape.slots[sOut].grad.to_host_vector();
            std::vector<float> dM(static_cast<size_t>(nPix) * 4, 0.0f);
            std::vector<float> dS(static_cast<size_t>(nPix) * 4, 0.0f);
            for (int i = 0; i < nPix; ++i) {
                const float sa = std::clamp((*sSave)[i * 4 + 3], 0.0f, 1.0f);
                const float ma = std::clamp((*mSave)[i * 4 + 3], 0.0f, 1.0f);
                const float oneMinusSa = 1.0f - sa;
                float dSa = dOut[i * 4 + 3] * (1.0f - ma);
                for (int c = 0; c < 3; ++c) {
                    const float g = dOut[i * 4 + c];
                    dS[i * 4 + c] = g;
                    dM[i * 4 + c] = g * oneMinusSa;
                    dSa -= g * (*mSave)[i * 4 + c];
                }
                dM[i * 4 + 3] = dOut[i * 4 + 3] * oneMinusSa;
                dS[i * 4 + 3] = dSa;
            }
            if (tape.slots[sMesh].requiresGrad) {
                tape.accumulateGrad(sMesh, brotensor::Tensor::from_host_on(dev, dM.data(), nPix, 4));
            }
            if (tape.slots[sSplat].requiresGrad) {
                tape.accumulateGrad(sSplat, brotensor::Tensor::from_host_on(dev, dS.data(), nPix, 4));
            }
            return true;
        };
        st.ops.push_back(std::move(op));
    }
    return outJs;
}

void applyLbsSkinningForward(const std::vector<float>& bindVerts,
                             const std::vector<uint16_t>& joints,
                             const std::vector<float>& weights,
                             const std::vector<float>& palette,
                             int boneCount,
                             std::vector<float>& outSkinnedVerts) {
    const int V = static_cast<int>(bindVerts.size() / 3);
    outSkinnedVerts.resize(bindVerts.size());
    for (int vi = 0; vi < V; ++vi) {
        const float px = bindVerts[vi * 3 + 0];
        const float py = bindVerts[vi * 3 + 1];
        const float pz = bindVerts[vi * 3 + 2];
        float ox = 0.0f, oy = 0.0f, oz = 0.0f;
        for (int k = 0; k < 4; ++k) {
            const float w = weights[static_cast<size_t>(vi * 4 + k)];
            if (w == 0.0f) continue;
            const int j = std::clamp(static_cast<int>(joints[static_cast<size_t>(vi * 4 + k)]), 0, boneCount - 1);
            const float* M = &palette[static_cast<size_t>(j) * 16]; // column-major 4x4
            ox += w * (M[0] * px + M[4] * py + M[8] * pz + M[12]);
            oy += w * (M[1] * px + M[5] * py + M[9] * pz + M[13]);
            oz += w * (M[2] * px + M[6] * py + M[10] * pz + M[14]);
        }
        outSkinnedVerts[vi * 3 + 0] = ox;
        outSkinnedVerts[vi * 3 + 1] = oy;
        outSkinnedVerts[vi * 3 + 2] = oz;
    }
}

void backpropLbsSkinningPalette(const std::vector<float>& bindVerts,
                                const std::vector<uint16_t>& joints,
                                const std::vector<float>& weights,
                                const std::vector<float>& dLocalVerts,
                                int boneCount,
                                std::vector<float>& dPalette) {
    const int V = static_cast<int>(bindVerts.size() / 3);
    dPalette.assign(static_cast<size_t>(boneCount) * 16, 0.0f);
    for (int vi = 0; vi < V; ++vi) {
        const float px = bindVerts[vi * 3 + 0];
        const float py = bindVerts[vi * 3 + 1];
        const float pz = bindVerts[vi * 3 + 2];
        const float gx = dLocalVerts[vi * 3 + 0];
        const float gy = dLocalVerts[vi * 3 + 1];
        const float gz = dLocalVerts[vi * 3 + 2];
        for (int k = 0; k < 4; ++k) {
            const float w = weights[static_cast<size_t>(vi * 4 + k)];
            if (w == 0.0f) continue;
            const int j = std::clamp(static_cast<int>(joints[static_cast<size_t>(vi * 4 + k)]), 0, boneCount - 1);
            float* dM = &dPalette[static_cast<size_t>(j) * 16];
            const float wx = w * gx, wy = w * gy, wz = w * gz;
            dM[0] += wx * px; dM[4] += wx * py; dM[8] += wx * pz; dM[12] += wx;
            dM[1] += wy * px; dM[5] += wy * py; dM[9] += wy * pz; dM[13] += wy;
            dM[2] += wz * px; dM[6] += wz * py; dM[10] += wz * pz; dM[14] += wz;
        }
    }
}

}  // namespace bro::bronze_host::diff_tape_detail
