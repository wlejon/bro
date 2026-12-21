#pragma once

#include "bronze_host/host_diff_tape_internal.h"
#include "bronze_host/native_scene_internal.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/skinned_mesh_node.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace bro::bronze_host::diff_tape_detail {

using M4 = std::array<float, 16>; // row-major 4x4

struct TrsDeriv {
    M4 M;
    M4 dRx, dRy, dRz;
    std::array<float, 9> R; // row-major 3x3 rotation
};

M4 matMul(const M4& A, const M4& B);
M4 matIdent();
TrsDeriv buildTrs(const float pos[3], const float rot[3], const float scl[3]);
float inner4x4(const M4& A, const M4& B);
void matMulBwd(const M4& A, const M4& B, const M4& dC, M4& dA, M4& dB);

struct SceneExtraBindResult {
    bool handled = false;
    bool ok = false;
    Value paramJs = ev::undefined();
    std::string error;
};

SceneExtraBindResult bindSceneExtraProp(DiffTapeState& st, scene::SceneNode* node,
                                        std::weak_ptr<scene::SceneGraph::LivenessToken> tok,
                                        const std::string& prop, brotensor::Device dev);

void pushSplatRowsToNode(scene::GaussianSplatNode* node, const std::vector<float>& rows, int count);
void readSplatRowsFromNode(const scene::GaussianSplatNode* node, std::vector<float>& rows);

Value compositeSplatsOverImage(DiffTapeState& st, Value meshImgJs, brotensor::Tensor* meshImg,
                               Value splatImgJs, brotensor::Tensor* splatImg, brotensor::Device dev);

// Apply column-major LBS skinning palette `P` (B*16) to bind vertices `bindVerts` (V*3)
void applyLbsSkinningForward(const std::vector<float>& bindVerts,
                             const std::vector<uint16_t>& joints,
                             const std::vector<float>& weights,
                             const std::vector<float>& palette,
                             int boneCount,
                             std::vector<float>& outSkinnedVerts);

// Backprop local-space vertex gradients `dLocalVerts` (V*3) into column-major `dPalette` (B*16)
void backpropLbsSkinningPalette(const std::vector<float>& bindVerts,
                                const std::vector<uint16_t>& joints,
                                const std::vector<float>& weights,
                                const std::vector<float>& dLocalVerts,
                                int boneCount,
                                std::vector<float>& dPalette);

}  // namespace bro::bronze_host::diff_tape_detail
