// First-class Live `SceneGraph` Differentiation (`tape.bindSceneNode` & `tape.renderScene`).
//
// Binds live `SceneNode` / `MeshNode` / `LightNode` / `CameraNode` properties directly
// as trainable `DiffTape` `LiveBinding` parameters, differentiates through the full
// hierarchical parent->child TRS transform chain (`T * Rz * Ry * Rx * S`) into the GPU
// tiled SoftRas+PBR rasterizer (`executeGpuMeshRasterize`) or GPU BVH PRB path tracer
// (`executeGpuPathTrace`), and automatically commits updated parameters straight back
// into the live `SceneGraph` on `adamStep()` / `sgdStep()`.
#include "bronze_host/host_diff_tape_scene_ext.h"

#include <bromath/mat.h>
#include <bromath/quat.h>
#include <bromath/vec.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

namespace {

void readNodeLocalTrs(const scene::SceneNode* n, float pos[3], float rot[3], float scl[3]) {
    const auto& p = n->position();
    const auto& r = n->rotationEuler();
    const auto& s = n->scale();
    pos[0] = p.x; pos[1] = p.y; pos[2] = p.z;
    rot[0] = r.x; rot[1] = r.y; rot[2] = r.z;
    scl[0] = s.x; scl[1] = s.y; scl[2] = s.z;
}

ScenePropBinding* findSceneBinding(DiffTapeState& st, uint32_t nodeId, const std::string& prop) {
    for (auto& b : st.sceneBindings) {
        if (b.nodeId == nodeId && b.prop == prop) return &b;
    }
    return nullptr;
}

void readTensorFloats(const brotensor::Tensor* t, float* dst, size_t n) {
    std::vector<float> tmp(static_cast<size_t>(t->rows * t->cols), 0.0f);
    t->copy_to_host_raw(tmp.data(), tmp.size() * sizeof(float));
    for (size_t i = 0; i < n && i < tmp.size(); ++i) dst[i] = tmp[i];
}

void writeTensorFloats(brotensor::Tensor* t, const float* src, size_t n) {
    t->copy_from_host_raw(src, n * sizeof(float));
}

// Resolve either (sceneNode, props) or (sceneGraph, nodeNameOrNode, props)
bool parseBindArgs(std::span<const Value> args, scene::SceneGraph*& outGraph,
                   scene::SceneNode*& outNode, std::weak_ptr<scene::SceneGraph::LivenessToken>& outTok,
                   std::vector<std::string>& outProps, std::string& err) {
    if (args.size() < 2) {
        err = "DiffTape.bindSceneNode: expects (node, props) or (scene, nodeOrName, props)";
        return false;
    }
    Value propsVal = ev::undefined();
    if (auto* nc = unwrapSceneNodeCell(args[0])) {
        outTok = nc->token;
        outGraph = nc->graph();
        outNode = nc->node();
        propsVal = args[1];
    } else if (auto* gc = unwrapSceneGraphCell(args[0])) {
        if (args.size() < 3) {
            err = "DiffTape.bindSceneNode: expects (scene, nodeOrName, props)";
            return false;
        }
        outTok = gc->token;
        outGraph = gc->graph();
        if (ev::isString(args[1])) {
            outNode = outGraph ? outGraph->findByName(ev::toUtf8(args[1])) : nullptr;
        } else {
            outNode = unwrapSceneNode(args[1]);
        }
        propsVal = args[2];
    } else {
        err = "DiffTape.bindSceneNode: first argument must be a SceneNode or SceneGraph";
        return false;
    }
    if (!outGraph || !outNode) {
        err = "DiffTape.bindSceneNode: scene or node not found / destroyed";
        return false;
    }
    return readStringArray(propsVal, outProps, "DiffTape.bindSceneNode");
}

Value js_tapeBindSceneNode(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.bindSceneNode");
    if (!st) return ev::throwTypeError("DiffTape.bindSceneNode: invalid tape");

    scene::SceneGraph* graph = nullptr;
    scene::SceneNode* node = nullptr;
    std::weak_ptr<scene::SceneGraph::LivenessToken> tok;
    std::vector<std::string> props;
    std::string err;
    if (!parseBindArgs(args, graph, node, tok, props, err)) {
        return err.empty() ? ev::undefined() : ev::throwTypeError(err);
    }

    const uint32_t nodeId = node->id();
    const brotensor::Device dev = brotensor::default_device();
    ev::ObjectBuilder out;

    for (const std::string& prop : props) {
        if (auto* existing = findSceneBinding(*st, nodeId, prop)) {
            out.set(prop, existing->paramJs.get());
            continue;
        }

        std::vector<float> init;
        int rows = 1, cols = 1;
        std::function<void(brotensor::Tensor*)> pullImpl;
        std::function<void(brotensor::Tensor*)> pushImpl;

        if (prop == "position") {
            rows = 1; cols = 3;
            const auto& p = node->position();
            init = {p.x, p.y, p.z};
            pullImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId)) {
                    float v[3] = {n->position().x, n->position().y, n->position().z};
                    writeTensorFloats(t, v, 3);
                }
            };
            pushImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId)) {
                    float v[3] = {}; readTensorFloats(t, v, 3);
                    n->setPosition(v[0], v[1], v[2]);
                }
            };
        } else if (prop == "rotation") {
            rows = 1; cols = 3;
            const auto& r = node->rotationEuler();
            init = {r.x, r.y, r.z};
            pullImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId)) {
                    float v[3] = {n->rotationEuler().x, n->rotationEuler().y, n->rotationEuler().z};
                    writeTensorFloats(t, v, 3);
                }
            };
            pushImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId)) {
                    float v[3] = {}; readTensorFloats(t, v, 3);
                    n->setRotationEuler(v[0], v[1], v[2]);
                }
            };
        } else if (prop == "scale") {
            rows = 1; cols = 3;
            const auto& s = node->scale();
            init = {s.x, s.y, s.z};
            pullImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId)) {
                    float v[3] = {n->scale().x, n->scale().y, n->scale().z};
                    writeTensorFloats(t, v, 3);
                }
            };
            pushImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId)) {
                    float v[3] = {}; readTensorFloats(t, v, 3);
                    v[0] = std::max(1e-3f, v[0]); v[1] = std::max(1e-3f, v[1]); v[2] = std::max(1e-3f, v[2]);
                    writeTensorFloats(t, v, 3);
                    n->setScale(v[0], v[1], v[2]);
                }
            };
        } else if (prop == "albedo" || prop == "color") {
            rows = 1; cols = 3;
            if (node->type() == scene::SceneNode::Type::Mesh) {
                auto* mn = static_cast<scene::MeshNode*>(node);
                init = {mn->color()[0], mn->color()[1], mn->color()[2]};
                pullImpl = [tok, nodeId](brotensor::Tensor* t) {
                    auto tk = scene::reach(tok);
                    if (!tk || !tk->graph) return;
                    if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Mesh) {
                        auto* m = static_cast<scene::MeshNode*>(n);
                        float v[3] = {m->color()[0], m->color()[1], m->color()[2]};
                        writeTensorFloats(t, v, 3);
                    }
                };
                pushImpl = [tok, nodeId](brotensor::Tensor* t) {
                    auto tk = scene::reach(tok);
                    if (!tk || !tk->graph) return;
                    if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Mesh) {
                        auto* m = static_cast<scene::MeshNode*>(n);
                        float v[3] = {}; readTensorFloats(t, v, 3);
                        for (int c = 0; c < 3; ++c) v[c] = std::clamp(v[c], 0.0f, 10.0f);
                        writeTensorFloats(t, v, 3);
                        m->setColor(v[0], v[1], v[2], m->color()[3]);
                    }
                };
            } else if (node->type() == scene::SceneNode::Type::Light) {
                auto* ln = static_cast<scene::LightNode*>(node);
                init = {ln->color().x, ln->color().y, ln->color().z};
                pullImpl = [tok, nodeId](brotensor::Tensor* t) {
                    auto tk = scene::reach(tok);
                    if (!tk || !tk->graph) return;
                    if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Light) {
                        auto* l = static_cast<scene::LightNode*>(n);
                        float v[3] = {l->color().x, l->color().y, l->color().z};
                        writeTensorFloats(t, v, 3);
                    }
                };
                pushImpl = [tok, nodeId](brotensor::Tensor* t) {
                    auto tk = scene::reach(tok);
                    if (!tk || !tk->graph) return;
                    if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Light) {
                        auto* l = static_cast<scene::LightNode*>(n);
                        float v[3] = {}; readTensorFloats(t, v, 3);
                        for (int c = 0; c < 3; ++c) v[c] = std::clamp(v[c], 0.0f, 20.0f);
                        writeTensorFloats(t, v, 3);
                        l->setColor(v[0], v[1], v[2]);
                    }
                };
            } else {
                return ev::throwTypeError("DiffTape.bindSceneNode: 'albedo'/'color' requires MeshNode or LightNode");
            }
        } else if (prop == "roughness" || prop == "metallic" || prop == "emissive") {
            if (node->type() != scene::SceneNode::Type::Mesh) {
                return ev::throwTypeError("DiffTape.bindSceneNode: '" + prop + "' requires MeshNode");
            }
            auto* mn = static_cast<scene::MeshNode*>(node);
            rows = 1; cols = 1;
            float v0 = (prop == "roughness") ? mn->roughness() : (prop == "metallic" ? mn->metallic() : mn->emissive());
            init = {v0};
            pullImpl = [tok, nodeId, prop](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Mesh) {
                    auto* m = static_cast<scene::MeshNode*>(n);
                    float v = (prop == "roughness") ? m->roughness() : (prop == "metallic" ? m->metallic() : m->emissive());
                    writeTensorFloats(t, &v, 1);
                }
            };
            pushImpl = [tok, nodeId, prop](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Mesh) {
                    auto* m = static_cast<scene::MeshNode*>(n);
                    float v = 0.0f; readTensorFloats(t, &v, 1);
                    if (prop == "roughness") { v = std::clamp(v, 0.05f, 1.0f); m->setRoughness(v); }
                    else if (prop == "metallic") { v = std::clamp(v, 0.0f, 1.0f); m->setMetallic(v); }
                    else { v = std::max(0.0f, v); m->setEmissive(v); }
                    writeTensorFloats(t, &v, 1);
                }
            };
        } else if (prop == "direction") {
            if (node->type() != scene::SceneNode::Type::Light) {
                return ev::throwTypeError("DiffTape.bindSceneNode: 'direction' requires LightNode");
            }
            auto* ln = static_cast<scene::LightNode*>(node);
            rows = 1; cols = 3;
            init = {ln->direction().x, ln->direction().y, ln->direction().z};
            pullImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Light) {
                    auto* l = static_cast<scene::LightNode*>(n);
                    float v[3] = {l->direction().x, l->direction().y, l->direction().z};
                    writeTensorFloats(t, v, 3);
                }
            };
            pushImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Light) {
                    auto* l = static_cast<scene::LightNode*>(n);
                    float v[3] = {}; readTensorFloats(t, v, 3);
                    l->setDirection({v[0], v[1], v[2]});
                }
            };
        } else if (prop == "intensity") {
            if (node->type() != scene::SceneNode::Type::Light) {
                return ev::throwTypeError("DiffTape.bindSceneNode: 'intensity' requires LightNode");
            }
            auto* ln = static_cast<scene::LightNode*>(node);
            rows = 1; cols = 1;
            init = {ln->intensity()};
            pullImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Light) {
                    float v = static_cast<scene::LightNode*>(n)->intensity();
                    writeTensorFloats(t, &v, 1);
                }
            };
            pushImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Light) {
                    float v = 0.0f; readTensorFloats(t, &v, 1);
                    v = std::max(0.0f, v);
                    writeTensorFloats(t, &v, 1);
                    static_cast<scene::LightNode*>(n)->setIntensity(v);
                }
            };
        } else if (prop == "fov") {
            if (node->type() != scene::SceneNode::Type::Camera) {
                return ev::throwTypeError("DiffTape.bindSceneNode: 'fov' requires CameraNode");
            }
            auto* cn = static_cast<scene::CameraNode*>(node);
            rows = 1; cols = 1;
            init = {cn->fovRadians()};
            pullImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Camera) {
                    float v = static_cast<scene::CameraNode*>(n)->fovRadians();
                    writeTensorFloats(t, &v, 1);
                }
            };
            pushImpl = [tok, nodeId](brotensor::Tensor* t) {
                auto tk = scene::reach(tok);
                if (!tk || !tk->graph) return;
                if (auto* n = tk->graph->resolveNode(nodeId); n && n->type() == scene::SceneNode::Type::Camera) {
                    float v = 1.0f; readTensorFloats(t, &v, 1);
                    v = std::clamp(v, 0.1f, 3.0f);
                    writeTensorFloats(t, &v, 1);
                    static_cast<scene::CameraNode*>(n)->setFovRadians(v);
                }
            };
        } else {
            auto ex = bindSceneExtraProp(*st, node, tok, prop, dev);
            if (ex.handled) {
                if (!ex.ok) return ev::throwTypeError(ex.error);
                out.set(prop, ex.paramJs);
                continue;
            }
            return ev::throwTypeError("DiffTape.bindSceneNode: unknown property '" + prop + "'");
        }

        brotensor::Tensor initT = brotensor::Tensor::from_host_on(dev, init.data(), rows, cols);
        brotensor::Tensor* paramPtr = nullptr;
        Value paramJs = st->registerLiveParam(
            "scene:" + std::to_string(nodeId) + ":" + prop,
            std::move(initT),
            [pullImpl, &paramPtr]() { if (pullImpl && paramPtr) pullImpl(paramPtr); },
            [pushImpl, &paramPtr]() { if (pushImpl && paramPtr) pushImpl(paramPtr); },
            paramPtr);
        // Rebind lambdas by value capturing `paramPtr` safely!
        st->liveBindings.back().pullFromLive = [pullImpl, paramPtr]() { if (pullImpl) pullImpl(paramPtr); };
        st->liveBindings.back().pushToLive = [pushImpl, paramPtr]() { if (pushImpl) pushImpl(paramPtr); };

        ScenePropBinding sb;
        sb.nodeId = nodeId;
        sb.prop = prop;
        sb.paramJs.set(paramJs);
        sb.paramTensor = paramPtr;
        st->sceneBindings.push_back(std::move(sb));
        out.set(prop, paramJs);
    }
    return out.get();
}

// Per-node kinematic snapshot for hierarchical world-transform differentiation.
struct ChainNodeInfo {
    uint32_t nodeId = 0;
    float pos[3] = {};
    float rot[3] = {};
    float scl[3] = {1, 1, 1};
    TrsDeriv trs;
    M4 prefixWorld; // product of ancestors before this node
    M4 suffixLocal; // product of descendants after this node
    int posSlot = -1, rotSlot = -1, sclSlot = -1;
};

struct MeshRenderRec {
    uint32_t nodeId = 0;
    int vertOffset = 0;
    int vertCount = 0;
    std::vector<float> localVerts;
    std::vector<ChainNodeInfo> chain; // root-most ancestor .. this mesh node
    M4 worldMat;
    int albedoSlot = -1, roughSlot = -1, metalSlot = -1, emissSlot = -1;
    bool skinned = false;
    int skinBoneCount = 0;
    int skinPaletteSlot = -1;
    std::vector<float> bindVerts;
    std::vector<uint16_t> skinJoints;
    std::vector<float> skinWeights;
};

struct LightRenderRec {
    uint32_t nodeId = 0;
    int lightIdx = 0;
    float color[3] = {1, 1, 1};
    float intensity = 1.0f;
    int dirSlot = -1, colorSlot = -1, intensitySlot = -1;
};

struct CamRenderRec {
    bool fromCamNode = false;
    uint32_t nodeId = 0;
    std::vector<ChainNodeInfo> chain;
    int fovSlot = -1;
};

void collectSceneNodes(scene::SceneNode* n, std::vector<scene::MeshNode*>& meshes,
                       std::vector<scene::LightNode*>& lights,
                       std::vector<scene::GaussianSplatNode*>& splats) {
    if (!n || !n->visible()) return;
    if (n->type() == scene::SceneNode::Type::Mesh) meshes.push_back(static_cast<scene::MeshNode*>(n));
    else if (n->type() == scene::SceneNode::Type::Light) lights.push_back(static_cast<scene::LightNode*>(n));
    else if (n->type() == scene::SceneNode::Type::GaussianSplat) splats.push_back(static_cast<scene::GaussianSplatNode*>(n));
    for (auto* c : n->children()) collectSceneNodes(c, meshes, lights, splats);
}

std::vector<ChainNodeInfo> buildKinematicChain(DiffTapeState& st, scene::SceneNode* leaf, M4& worldOut) {
    std::vector<scene::SceneNode*> lineage;
    for (scene::SceneNode* cur = leaf; cur && cur->parent(); cur = cur->parent()) {
        lineage.push_back(cur);
    }
    std::reverse(lineage.begin(), lineage.end());

    std::vector<ChainNodeInfo> chain(lineage.size());
    for (size_t i = 0; i < lineage.size(); ++i) {
        auto* n = lineage[i];
        ChainNodeInfo& ci = chain[i];
        ci.nodeId = n->id();
        readNodeLocalTrs(n, ci.pos, ci.rot, ci.scl);
        if (auto* b = findSceneBinding(st, ci.nodeId, "position")) {
            readTensorFloats(b->paramTensor, ci.pos, 3);
            ci.posSlot = st.ensureSlot(b->paramJs.get(), b->paramTensor);
        }
        if (auto* b = findSceneBinding(st, ci.nodeId, "rotation")) {
            readTensorFloats(b->paramTensor, ci.rot, 3);
            ci.rotSlot = st.ensureSlot(b->paramJs.get(), b->paramTensor);
        }
        if (auto* b = findSceneBinding(st, ci.nodeId, "scale")) {
            readTensorFloats(b->paramTensor, ci.scl, 3);
            ci.sclSlot = st.ensureSlot(b->paramJs.get(), b->paramTensor);
        }
        ci.trs = buildTrs(ci.pos, ci.rot, ci.scl);
    }

    M4 acc = matIdent();
    for (size_t i = 0; i < chain.size(); ++i) {
        chain[i].prefixWorld = acc;
        acc = matMul(acc, chain[i].trs.M);
    }
    worldOut = acc;

    M4 suf = matIdent();
    for (int i = static_cast<int>(chain.size()) - 1; i >= 0; --i) {
        chain[static_cast<size_t>(i)].suffixLocal = suf;
        suf = matMul(chain[static_cast<size_t>(i)].trs.M, suf);
    }
    return chain;
}

void backpropWorldMatToChain(DiffTapeState& tape, const std::vector<ChainNodeInfo>& chain,
                             const M4& dWorld, brotensor::Device dev) {
    for (const auto& ci : chain) {
        if (ci.posSlot < 0 && ci.rotSlot < 0 && ci.sclSlot < 0) continue;
        // M_world = prefixWorld * M_i * suffixLocal => dM_i = prefixWorld^T * dWorld * suffixLocal^T
        M4 tmp{}, dRight{}, dMi{}, unused{};
        matMulBwd(ci.prefixWorld, matMul(ci.trs.M, ci.suffixLocal), dWorld, unused, tmp);
        matMulBwd(ci.trs.M, ci.suffixLocal, tmp, dMi, dRight);

        if (ci.posSlot >= 0 && tape.slots[ci.posSlot].requiresGrad) {
            float dp[3] = {dMi[3], dMi[7], dMi[11]};
            tape.accumulateGrad(ci.posSlot, brotensor::Tensor::from_host_on(dev, dp, 1, 3));
        }
        if (ci.rotSlot >= 0 && tape.slots[ci.rotSlot].requiresGrad) {
            float dr[3] = {
                inner4x4(dMi, ci.trs.dRx),
                inner4x4(dMi, ci.trs.dRy),
                inner4x4(dMi, ci.trs.dRz),
            };
            tape.accumulateGrad(ci.rotSlot, brotensor::Tensor::from_host_on(dev, dr, 1, 3));
        }
        if (ci.sclSlot >= 0 && tape.slots[ci.sclSlot].requiresGrad) {
            float ds[3] = {0, 0, 0};
            for (int c = 0; c < 3; ++c) {
                for (int r = 0; r < 3; ++r) ds[c] += dMi[r * 4 + c] * ci.trs.R[r * 3 + c];
            }
            tape.accumulateGrad(ci.sclSlot, brotensor::Tensor::from_host_on(dev, ds, 1, 3));
        }
    }
}

Value js_tapeRenderScene(Value self, std::span<const Value> args) {
    DiffTapeState* st = tapeOf(self, "DiffTape.renderScene");
    if (!st) return ev::throwTypeError("DiffTape.renderScene: invalid tape");
    if (args.empty()) return ev::throwTypeError("DiffTape.renderScene: expects (sceneGraph, opts?)");
    scene::SceneGraph* graph = unwrapSceneGraph(args[0]);
    if (!graph) return ev::throwTypeError("DiffTape.renderScene: argument 0 must be a live SceneGraph");

    int W = 32, H = 32, spp = 4, maxBounces = 2, seed = 42;
    float sigma = 8e-3f, gamma = 5e-2f, zRef = 2.5f, ambient = 0.15f;
    std::string mode = "raster";
    std::array<float, 3> bg = {0.02f, 0.02f, 0.03f};
    if (args.size() >= 2 && ev::isObject(args[1])) {
        const ev::Options oP(args[1], "DiffTape.renderScene",
                             {"width", "height", "spp", "maxBounces", "seed", "sigma", "gamma", "zRef", "ambient",
                              "mode", "background"});
        W = std::clamp(readOptInt(oP, "width", 32), 1, 2048);
        H = std::clamp(readOptInt(oP, "height", 32), 1, 2048);
        spp = std::clamp(readOptInt(oP, "spp", 4), 1, 64);
        maxBounces = std::clamp(readOptInt(oP, "maxBounces", 2), 1, 8);
        seed = readOptInt(oP, "seed", 42);
        sigma = std::max(1e-7f, static_cast<float>(readOptDouble(oP, "sigma", 8e-3)));
        gamma = std::max(1e-5f, static_cast<float>(readOptDouble(oP, "gamma", 5e-2)));
        zRef = static_cast<float>(readOptDouble(oP, "zRef", 2.5));
        ambient = static_cast<float>(readOptDouble(oP, "ambient", 0.15));
        Value mV = oP.get("mode");
        if (ev::isString(mV)) mode = ev::toUtf8(mV);
        Value bgV = oP.get("background");
        if (ev::isObject(bgV)) {
            ev::Persistent bP(bgV);
            for (int c = 0; c < 3; ++c) {
                Value cv = ev::getElement(bP.get(), static_cast<uint32_t>(c));
                if (ev::isNumber(cv)) bg[c] = static_cast<float>(ev::toDouble(cv));
            }
        }
    }

    std::vector<scene::MeshNode*> meshNodes;
    std::vector<scene::LightNode*> lightNodes;
    std::vector<scene::GaussianSplatNode*> splatNodes;
    collectSceneNodes(graph->root(), meshNodes, lightNodes, splatNodes);
    if (meshNodes.empty() && splatNodes.empty()) {
        return ev::throwError("DiffTape.renderScene: SceneGraph has no visible MeshNodes or GaussianSplatNodes");
    }

    const brotensor::Device dev = brotensor::default_device();

    auto renderSceneSplat = [&](bool transparentBg) -> Value {
        auto* sn = splatNodes.front();
        Value splatsJs = ev::undefined();
        brotensor::Tensor* splatsPtr = nullptr;
        if (auto* b = findSceneBinding(*st, sn->id(), "splats")) {
            splatsJs = b->paramJs.get();
            splatsPtr = b->paramTensor;
        } else {
            std::vector<float> rows;
            readSplatRowsFromNode(sn, rows);
            const int nS = static_cast<int>(rows.size() / 16);
            if (nS <= 0) return ev::undefined();
            splatsJs = st->allocArenaOutput(dev, nS, 16, brotensor::Dtype::FP32, splatsPtr);
            splatsPtr->copy_from_host_raw(rows.data(), rows.size() * sizeof(float));
        }
        std::array<float, 24> sCam{};
        std::string sErr;
        if (!parseSplatCameraPublic(args[0], W, H, sCam, sErr)) {
            return ev::throwError("DiffTape.renderScene(splat): " + sErr);
        }
        if (transparentBg) {
            sCam[20] = 0.0f; sCam[21] = 0.0f; sCam[22] = 0.0f; sCam[23] = 0.0f;
        } else {
            sCam[20] = bg[0]; sCam[21] = bg[1]; sCam[22] = bg[2]; sCam[23] = 1.0f;
        }
        return executeGpuSplatRender(*st, splatsJs, splatsPtr, sCam, W, H);
    };

    if (meshNodes.empty()) {
        return renderSceneSplat(false);
    }

    // 1. Pack scene meshes through differentiable hierarchical TRS + optional LBS skinning + UV textures!
    std::vector<float> worldVertsHost, pbrHost, ptMatsHost, uvsHost;
    std::vector<int32_t> indicesHost, triMatHost;
    std::vector<MeshRenderRec> meshRecs;
    meshRecs.reserve(meshNodes.size());
    Value boundTexJs = ev::undefined();
    brotensor::Tensor* boundTexT = nullptr;
    int texW = 0, texH = 0;

    for (size_t mi = 0; mi < meshNodes.size(); ++mi) {
        auto* mn = meshNodes[mi];
        const auto& md = mn->mesh();
        if (md.positions.empty() || md.indices.empty()) continue;

        MeshRenderRec rec;
        rec.nodeId = mn->id();
        rec.vertOffset = static_cast<int>(worldVertsHost.size() / 3);
        rec.vertCount = static_cast<int>(md.positions.size() / 3);
        rec.chain = buildKinematicChain(*st, mn, rec.worldMat);

        float albedo[3] = {mn->color()[0], mn->color()[1], mn->color()[2]};
        float rough = mn->roughness(), metal = mn->metallic(), emiss = mn->emissive();
        if (auto* b = findSceneBinding(*st, rec.nodeId, "albedo")) {
            readTensorFloats(b->paramTensor, albedo, 3);
            rec.albedoSlot = st->ensureSlot(b->paramJs.get(), b->paramTensor);
        } else if (auto* b2 = findSceneBinding(*st, rec.nodeId, "color")) {
            readTensorFloats(b2->paramTensor, albedo, 3);
            rec.albedoSlot = st->ensureSlot(b2->paramJs.get(), b2->paramTensor);
        }
        if (auto* b = findSceneBinding(*st, rec.nodeId, "roughness")) {
            readTensorFloats(b->paramTensor, &rough, 1);
            rec.roughSlot = st->ensureSlot(b->paramJs.get(), b->paramTensor);
        }
        if (auto* b = findSceneBinding(*st, rec.nodeId, "metallic")) {
            readTensorFloats(b->paramTensor, &metal, 1);
            rec.metalSlot = st->ensureSlot(b->paramJs.get(), b->paramTensor);
        }
        if (auto* b = findSceneBinding(*st, rec.nodeId, "emissive")) {
            readTensorFloats(b->paramTensor, &emiss, 1);
            rec.emissSlot = st->ensureSlot(b->paramJs.get(), b->paramTensor);
        }
        if (!boundTexT && mn->hasBaseColorTexture()) {
            const auto& bt = mn->baseColorTexture();
            if (!bt.empty() && bt.width > 0 && bt.height > 0) {
                texW = bt.width; texH = bt.height;
                if (auto* tb = findSceneBinding(*st, rec.nodeId, "albedoMap")) {
                    boundTexJs = tb->paramJs.get();
                    boundTexT = tb->paramTensor;
                } else {
                    const int nPix = texW * texH;
                    std::vector<float> tf(static_cast<size_t>(nPix) * 3);
                    for (int k = 0; k < nPix; ++k) {
                        tf[k * 3 + 0] = static_cast<float>(bt.rgba[k * 4 + 0]) / 255.0f;
                        tf[k * 3 + 1] = static_cast<float>(bt.rgba[k * 4 + 1]) / 255.0f;
                        tf[k * 3 + 2] = static_cast<float>(bt.rgba[k * 4 + 2]) / 255.0f;
                    }
                    boundTexJs = st->allocArenaOutput(dev, nPix, 3, brotensor::Dtype::FP32, boundTexT);
                    boundTexT->copy_from_host_raw(tf.data(), tf.size() * sizeof(float));
                }
            }
        }

        rec.localVerts.assign(md.positions.begin(), md.positions.begin() + static_cast<size_t>(rec.vertCount * 3));
        if (auto* sm = mn->asSkinnedMesh(); sm && sm->skinReady()) {
            rec.skinned = true;
            rec.skinBoneCount = sm->boneCount();
            rec.bindVerts = rec.localVerts;
            rec.skinJoints = sm->skinJoints();
            rec.skinWeights = sm->skinWeights();
            std::vector<float> pal = sm->skinPalette();
            if (auto* pb = findSceneBinding(*st, rec.nodeId, "skinPalette")) {
                pal.resize(static_cast<size_t>(rec.skinBoneCount) * 16);
                readTensorFloats(pb->paramTensor, pal.data(), pal.size());
                rec.skinPaletteSlot = st->ensureSlot(pb->paramJs.get(), pb->paramTensor);
            }
            applyLbsSkinningForward(rec.bindVerts, rec.skinJoints, rec.skinWeights, pal, rec.skinBoneCount, rec.localVerts);
        }

        const bool hasUv = (md.uvs.size() >= static_cast<size_t>(rec.vertCount * 2));
        for (int vi = 0; vi < rec.vertCount; ++vi) {
            const float lpx = rec.localVerts[vi * 3 + 0];
            const float lpy = rec.localVerts[vi * 3 + 1];
            const float lpz = rec.localVerts[vi * 3 + 2];
            const float wx = rec.worldMat[0] * lpx + rec.worldMat[1] * lpy + rec.worldMat[2] * lpz + rec.worldMat[3];
            const float wy = rec.worldMat[4] * lpx + rec.worldMat[5] * lpy + rec.worldMat[6] * lpz + rec.worldMat[7];
            const float wz = rec.worldMat[8] * lpx + rec.worldMat[9] * lpy + rec.worldMat[10] * lpz + rec.worldMat[11];
            worldVertsHost.push_back(wx); worldVertsHost.push_back(wy); worldVertsHost.push_back(wz);
            pbrHost.push_back(albedo[0]); pbrHost.push_back(albedo[1]); pbrHost.push_back(albedo[2]);
            pbrHost.push_back(rough); pbrHost.push_back(metal); pbrHost.push_back(emiss);
            uvsHost.push_back(hasUv ? md.uvs[static_cast<size_t>(vi * 2 + 0)] : 0.0f);
            uvsHost.push_back(hasUv ? md.uvs[static_cast<size_t>(vi * 2 + 1)] : 0.0f);
        }
        const int matId = static_cast<int>(meshRecs.size());
        ptMatsHost.push_back(albedo[0]); ptMatsHost.push_back(albedo[1]); ptMatsHost.push_back(albedo[2]);
        ptMatsHost.push_back(emiss * albedo[0]); ptMatsHost.push_back(emiss * albedo[1]); ptMatsHost.push_back(emiss * albedo[2]);

        for (size_t k = 0; k + 2 < md.indices.size(); k += 3) {
            indicesHost.push_back(rec.vertOffset + static_cast<int32_t>(md.indices[k + 0]));
            indicesHost.push_back(rec.vertOffset + static_cast<int32_t>(md.indices[k + 1]));
            indicesHost.push_back(rec.vertOffset + static_cast<int32_t>(md.indices[k + 2]));
            triMatHost.push_back(matId);
        }
        meshRecs.push_back(std::move(rec));
    }

    // 2. Pack live lights
    std::vector<float> lightsHost;
    std::vector<LightRenderRec> lightRecs;
    for (size_t li = 0; li < lightNodes.size(); ++li) {
        auto* ln = lightNodes[li];
        LightRenderRec lr;
        lr.nodeId = ln->id();
        lr.lightIdx = static_cast<int>(li);
        float dir[3] = {-ln->direction().x, -ln->direction().y, -ln->direction().z}; // to-light vector!
        lr.color[0] = ln->color().x; lr.color[1] = ln->color().y; lr.color[2] = ln->color().z;
        lr.intensity = ln->intensity();
        if (auto* b = findSceneBinding(*st, lr.nodeId, "direction")) {
            float rawD[3] = {}; readTensorFloats(b->paramTensor, rawD, 3);
            dir[0] = -rawD[0]; dir[1] = -rawD[1]; dir[2] = -rawD[2];
            lr.dirSlot = st->ensureSlot(b->paramJs.get(), b->paramTensor);
        }
        if (auto* b = findSceneBinding(*st, lr.nodeId, "color")) {
            readTensorFloats(b->paramTensor, lr.color, 3);
            lr.colorSlot = st->ensureSlot(b->paramJs.get(), b->paramTensor);
        } else if (auto* b2 = findSceneBinding(*st, lr.nodeId, "albedo")) {
            readTensorFloats(b2->paramTensor, lr.color, 3);
            lr.colorSlot = st->ensureSlot(b2->paramJs.get(), b2->paramTensor);
        }
        if (auto* b = findSceneBinding(*st, lr.nodeId, "intensity")) {
            readTensorFloats(b->paramTensor, &lr.intensity, 1);
            lr.intensitySlot = st->ensureSlot(b->paramJs.get(), b->paramTensor);
        }
        lightsHost.push_back(dir[0]); lightsHost.push_back(dir[1]); lightsHost.push_back(dir[2]);
        lightsHost.push_back(lr.color[0] * lr.intensity);
        lightsHost.push_back(lr.color[1] * lr.intensity);
        lightsHost.push_back(lr.color[2] * lr.intensity);
        lightsHost.push_back(li == 0 ? ambient : 0.0f);
        lightRecs.push_back(lr);
    }
    if (lightsHost.empty()) {
        lightsHost = {0.4f, 0.8f, 1.0f, 1.2f, 1.1f, 1.0f, ambient};
    }

    // 3. Pack live camera (Active CameraNode OR imperative SceneGraph camera)
    float camHost[10] = {0, 0, 3,  0, 0, 0,  0, 1, 0,  1.0471976f};
    CamRenderRec camRec;
    if (auto* cn = graph->activeCamera()) {
        camRec.fromCamNode = true;
        camRec.nodeId = cn->id();
        M4 cWorld{};
        camRec.chain = buildKinematicChain(*st, cn, cWorld);
        // Camera looks down local -Z with local +Y up
        camHost[0] = cWorld[3]; camHost[1] = cWorld[7]; camHost[2] = cWorld[11];
        camHost[3] = cWorld[3] - cWorld[2]; camHost[4] = cWorld[7] - cWorld[6]; camHost[5] = cWorld[11] - cWorld[10];
        camHost[6] = cWorld[1]; camHost[7] = cWorld[5]; camHost[8] = cWorld[9];
        camHost[9] = cn->fovRadians();
        if (auto* b = findSceneBinding(*st, camRec.nodeId, "fov")) {
            readTensorFloats(b->paramTensor, &camHost[9], 1);
            camRec.fovSlot = st->ensureSlot(b->paramJs.get(), b->paramTensor);
        }
    } else {
        const auto& eye = graph->cameraEye();
        const auto& vm = graph->viewMatrix();
        // Forward in world is -row2 of viewMatrix; up is row1 of viewMatrix
        camHost[0] = eye.x; camHost[1] = eye.y; camHost[2] = eye.z;
        camHost[3] = eye.x - vm.at(2, 0); camHost[4] = eye.y - vm.at(2, 1); camHost[5] = eye.z - vm.at(2, 2);
        camHost[6] = vm.at(1, 0); camHost[7] = vm.at(1, 1); camHost[8] = vm.at(1, 2);
        camHost[9] = graph->cameraFovY();
    }

    // 4. Allocate intermediate GPU tensors on the tape and record SceneGraph assembly backward op!
    const int Vtot = static_cast<int>(worldVertsHost.size() / 3);
    const int Ltot = static_cast<int>(lightsHost.size() / 7);
    brotensor::Tensor* vertsT = nullptr;
    brotensor::Tensor* pbrT = nullptr;
    brotensor::Tensor* lightT = nullptr;
    brotensor::Tensor* camT = nullptr;
    Value vertsJs = st->allocArenaOutput(dev, Vtot, 3, brotensor::Dtype::FP32, vertsT);
    Value pbrJs = st->allocArenaOutput(dev, Vtot, 6, brotensor::Dtype::FP32, pbrT);
    Value lightJs = st->allocArenaOutput(dev, Ltot, 7, brotensor::Dtype::FP32, lightT);
    Value camJs = st->allocArenaOutput(dev, 1, 10, brotensor::Dtype::FP32, camT);
    vertsT->copy_from_host_raw(worldVertsHost.data(), worldVertsHost.size() * sizeof(float));
    pbrT->copy_from_host_raw(pbrHost.data(), pbrHost.size() * sizeof(float));
    lightT->copy_from_host_raw(lightsHost.data(), lightsHost.size() * sizeof(float));
    camT->copy_from_host_raw(camHost, sizeof(camHost));

    const int sVerts = st->ensureSlot(vertsJs, vertsT, true);
    const int sPbr = st->ensureSlot(pbrJs, pbrT, true);
    const int sLight = st->ensureSlot(lightJs, lightT, true);
    const int sCam = st->ensureSlot(camJs, camT, true);

    brotensor::Tensor* ptMatsT = nullptr;
    brotensor::Tensor* ptLightT = nullptr;
    Value ptMatsJs = ev::undefined(), ptLightJs = ev::undefined();
    int sPtMats = -1, sPtLight = -1;
    if (mode == "pathtrace") {
        ptMatsJs = st->allocArenaOutput(dev, static_cast<int>(meshRecs.size()), 6, brotensor::Dtype::FP32, ptMatsT);
        ptMatsT->copy_from_host_raw(ptMatsHost.data(), ptMatsHost.size() * sizeof(float));
        sPtMats = st->ensureSlot(ptMatsJs, ptMatsT, true);
        float ptL[6] = {lightsHost[0] * 3.0f, lightsHost[1] * 3.0f, lightsHost[2] * 3.0f,
                        lightsHost[3] * 8.0f, lightsHost[4] * 8.0f, lightsHost[5] * 8.0f};
        ptLightJs = st->allocArenaOutput(dev, 1, 6, brotensor::Dtype::FP32, ptLightT);
        ptLightT->copy_from_host_raw(ptL, sizeof(ptL));
        sPtLight = st->ensureSlot(ptLightJs, ptLightT, true);
    }

    // Record the SceneGraph -> GPU tensors backward bridge BEFORE the GPU renderer op so
    // reverse-mode sweep runs GPU renderer backward FIRST, then pulls grads into live bindings!
    if (st->recording) {
        TapeOp bridgeOp;
        bridgeOp.kind = OpKind::CustomBackward;
        bridgeOp.outSlot = sVerts;
        auto mRecsPtr = std::make_shared<std::vector<MeshRenderRec>>(std::move(meshRecs));
        auto lRecsPtr = std::make_shared<std::vector<LightRenderRec>>(std::move(lightRecs));
        auto cRecPtr = std::make_shared<CamRenderRec>(std::move(camRec));
        bridgeOp.customBackward = [mRecsPtr, lRecsPtr, cRecPtr, dev, sVerts, sPbr, sLight, sCam, sPtMats, sPtLight, mode](
                                      DiffTapeState& tape, const TapeOp&, std::string*) -> bool {
            // Pull world vertex gradients back through hierarchical TRS chains!
            if (tape.slots[sVerts].hasGrad) {
                std::vector<float> dV = tape.slots[sVerts].grad.to_host_vector();
                for (const auto& rec : *mRecsPtr) {
                    M4 dWorld{};
                    for (int vi = 0; vi < rec.vertCount; ++vi) {
                        const int gi = (rec.vertOffset + vi) * 3;
                        const float gx = dV[gi + 0], gy = dV[gi + 1], gz = dV[gi + 2];
                        const float lx = rec.localVerts[vi * 3 + 0];
                        const float ly = rec.localVerts[vi * 3 + 1];
                        const float lz = rec.localVerts[vi * 3 + 2];
                        dWorld[0] += gx * lx; dWorld[1] += gx * ly; dWorld[2] += gx * lz; dWorld[3] += gx;
                        dWorld[4] += gy * lx; dWorld[5] += gy * ly; dWorld[6] += gy * lz; dWorld[7] += gy;
                        dWorld[8] += gz * lx; dWorld[9] += gz * ly; dWorld[10] += gz * lz; dWorld[11] += gz;
                    }
                    backpropWorldMatToChain(tape, rec.chain, dWorld, dev);
                    if (rec.skinned && rec.skinPaletteSlot >= 0 && tape.slots[rec.skinPaletteSlot].requiresGrad) {
                        std::vector<float> dLocal(static_cast<size_t>(rec.vertCount * 3));
                        for (int vi = 0; vi < rec.vertCount; ++vi) {
                            const int gi = (rec.vertOffset + vi) * 3;
                            const float gx = dV[gi + 0], gy = dV[gi + 1], gz = dV[gi + 2];
                            dLocal[vi * 3 + 0] = rec.worldMat[0] * gx + rec.worldMat[4] * gy + rec.worldMat[8] * gz;
                            dLocal[vi * 3 + 1] = rec.worldMat[1] * gx + rec.worldMat[5] * gy + rec.worldMat[9] * gz;
                            dLocal[vi * 3 + 2] = rec.worldMat[2] * gx + rec.worldMat[6] * gy + rec.worldMat[10] * gz;
                        }
                        std::vector<float> dPal;
                        backpropLbsSkinningPalette(rec.bindVerts, rec.skinJoints, rec.skinWeights, dLocal, rec.skinBoneCount, dPal);
                        tape.accumulateGrad(rec.skinPaletteSlot, brotensor::Tensor::from_host_on(dev, dPal.data(), rec.skinBoneCount, 16));
                    }
                }
            }
            // Pull PBR material gradients back to MeshNode bindings
            if (mode != "pathtrace" && tape.slots[sPbr].hasGrad) {
                std::vector<float> dP = tape.slots[sPbr].grad.to_host_vector();
                for (const auto& rec : *mRecsPtr) {
                    float da[3] = {}, dr = 0, dm = 0, de = 0;
                    for (int vi = 0; vi < rec.vertCount; ++vi) {
                        const int gi = (rec.vertOffset + vi) * 6;
                        da[0] += dP[gi + 0]; da[1] += dP[gi + 1]; da[2] += dP[gi + 2];
                        dr += dP[gi + 3]; dm += dP[gi + 4]; de += dP[gi + 5];
                    }
                    if (rec.albedoSlot >= 0 && tape.slots[rec.albedoSlot].requiresGrad)
                        tape.accumulateGrad(rec.albedoSlot, brotensor::Tensor::from_host_on(dev, da, 1, 3));
                    if (rec.roughSlot >= 0 && tape.slots[rec.roughSlot].requiresGrad)
                        tape.accumulateGrad(rec.roughSlot, brotensor::Tensor::from_host_on(dev, &dr, 1, 1));
                    if (rec.metalSlot >= 0 && tape.slots[rec.metalSlot].requiresGrad)
                        tape.accumulateGrad(rec.metalSlot, brotensor::Tensor::from_host_on(dev, &dm, 1, 1));
                    if (rec.emissSlot >= 0 && tape.slots[rec.emissSlot].requiresGrad)
                        tape.accumulateGrad(rec.emissSlot, brotensor::Tensor::from_host_on(dev, &de, 1, 1));
                }
            } else if (mode == "pathtrace" && sPtMats >= 0 && tape.slots[sPtMats].hasGrad) {
                std::vector<float> dM = tape.slots[sPtMats].grad.to_host_vector();
                for (size_t mi = 0; mi < mRecsPtr->size(); ++mi) {
                    const auto& rec = (*mRecsPtr)[mi];
                    if (rec.albedoSlot >= 0 && tape.slots[rec.albedoSlot].requiresGrad) {
                        float da[3] = {dM[mi * 6 + 0], dM[mi * 6 + 1], dM[mi * 6 + 2]};
                        tape.accumulateGrad(rec.albedoSlot, brotensor::Tensor::from_host_on(dev, da, 1, 3));
                    }
                }
            }
            // Pull light gradients back to LightNode bindings
            if (mode != "pathtrace" && tape.slots[sLight].hasGrad) {
                std::vector<float> dL = tape.slots[sLight].grad.to_host_vector();
                for (const auto& lr : *lRecsPtr) {
                    const int lb = lr.lightIdx * 7;
                    if (lr.dirSlot >= 0 && tape.slots[lr.dirSlot].requiresGrad) {
                        float dd[3] = {-dL[lb + 0], -dL[lb + 1], -dL[lb + 2]};
                        tape.accumulateGrad(lr.dirSlot, brotensor::Tensor::from_host_on(dev, dd, 1, 3));
                    }
                    if (lr.colorSlot >= 0 && tape.slots[lr.colorSlot].requiresGrad) {
                        float dc[3] = {dL[lb + 3] * lr.intensity, dL[lb + 4] * lr.intensity, dL[lb + 5] * lr.intensity};
                        tape.accumulateGrad(lr.colorSlot, brotensor::Tensor::from_host_on(dev, dc, 1, 3));
                    }
                    if (lr.intensitySlot >= 0 && tape.slots[lr.intensitySlot].requiresGrad) {
                        float di = dL[lb + 3] * lr.color[0] + dL[lb + 4] * lr.color[1] + dL[lb + 5] * lr.color[2];
                        tape.accumulateGrad(lr.intensitySlot, brotensor::Tensor::from_host_on(dev, &di, 1, 1));
                    }
                }
            } else if (mode == "pathtrace" && sPtLight >= 0 && tape.slots[sPtLight].hasGrad && !lRecsPtr->empty()) {
                std::vector<float> dL = tape.slots[sPtLight].grad.to_host_vector();
                const auto& lr = (*lRecsPtr)[0];
                if (lr.intensitySlot >= 0 && tape.slots[lr.intensitySlot].requiresGrad) {
                    float di = 8.0f * (dL[3] * lr.color[0] + dL[4] * lr.color[1] + dL[5] * lr.color[2]);
                    tape.accumulateGrad(lr.intensitySlot, brotensor::Tensor::from_host_on(dev, &di, 1, 1));
                }
            }
            // Pull camera gradients back to CameraNode transform & fov bindings
            if (cRecPtr->fromCamNode && tape.slots[sCam].hasGrad) {
                std::vector<float> dC = tape.slots[sCam].grad.to_host_vector();
                M4 dCamWorld{};
                // eye = cWorld[:,3], look = cWorld[:,3] - cWorld[:,2], up = cWorld[:,1]
                dCamWorld[3] = dC[0] + dC[3];
                dCamWorld[7] = dC[1] + dC[4];
                dCamWorld[11] = dC[2] + dC[5];
                dCamWorld[2] = -dC[3];
                dCamWorld[6] = -dC[4];
                dCamWorld[10] = -dC[5];
                dCamWorld[1] = dC[6];
                dCamWorld[5] = dC[7];
                dCamWorld[9] = dC[8];
                backpropWorldMatToChain(tape, cRecPtr->chain, dCamWorld, dev);
                if (cRecPtr->fovSlot >= 0 && tape.slots[cRecPtr->fovSlot].requiresGrad) {
                    float df = dC[9];
                    tape.accumulateGrad(cRecPtr->fovSlot, brotensor::Tensor::from_host_on(dev, &df, 1, 1));
                }
            }
            return true;
        };
        st->ops.push_back(std::move(bridgeOp));
    }

    Value uvsJs = ev::undefined();
    brotensor::Tensor* uvsT = nullptr;
    if (boundTexT && !uvsHost.empty()) {
        uvsJs = st->allocArenaOutput(dev, Vtot, 2, brotensor::Dtype::FP32, uvsT);
        uvsT->copy_from_host_raw(uvsHost.data(), uvsHost.size() * sizeof(float));
    }

    ev::Persistent meshOutJs(
        (mode == "pathtrace")
            ? executeGpuPathTrace(*st, ev::undefined(), nullptr, vertsJs, vertsT, indicesHost, triMatHost,
                                  ptMatsJs, ptMatsT, ptLightJs, ptLightT, camJs, camT,
                                  W, H, spp, maxBounces, seed, 0.12f)
            : executeGpuMeshRasterize(*st, vertsJs, vertsT, indicesHost, pbrJs, pbrT, lightJs, lightT,
                                      camJs, camT, uvsJs, uvsT, boundTexJs, boundTexT, texW, texH,
                                      W, H, sigma, gamma, zRef, bg));

    if (!splatNodes.empty()) {
        ev::Persistent splatOutJs(renderSceneSplat(true));
        auto* mT = brotensor::api::getTensorFromHandle(meshOutJs.get());
        auto* sT = brotensor::api::getTensorFromHandle(splatOutJs.get());
        if (mT && sT) {
            return compositeSplatsOverImage(*st, meshOutJs.get(), mT, splatOutJs.get(), sT, dev);
        }
    }
    return meshOutJs.get();
}

}  // namespace

void registerDiffTapeSceneMethods(ev::ObjectBuilder& b) {
    b.def("bindSceneNode", 2, js_tapeBindSceneNode);
    b.def("renderScene", 1, js_tapeRenderScene);
    registerDiffTapeSplatFitMethods(b);
}

}  // namespace bro::bronze_host::diff_tape_detail
