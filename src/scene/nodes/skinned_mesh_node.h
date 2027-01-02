#pragma once

#include "scene/nodes/mesh_node.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace bro::scene {

class AnimationPlayer;
namespace creature { class CreatureRig; }

/// GPU-skinned mesh node. Extends MeshNode with per-vertex joint/weight
/// attribute streams (from bromesh::SkinData) and a bone matrix palette that
/// is applied in the vertex shader — positions, normals, and tangents are all
/// transformed by the weighted palette before the node's own model matrix, so
/// position/rotation/scale still compose on top exactly like MeshNode.
///
/// The palette holds FINAL skinning matrices, i.e. world(bone) * inverseBind
/// per bone — exactly what bromesh::computeSkinningMatrices produces (16
/// floats per bone, column-major). Driving an animation therefore never
/// re-uploads the mesh: evaluate → blend → computeSkinningMatrices →
/// setSkinningMatrices, and the vertex buffer stays put.
///
/// Keeps Type::Mesh (see MeshNode::asSkinnedMesh) so all Mesh-typed walks —
/// shadow caster gather, bounds, raycast (against the bind pose), material
/// paths — work unchanged. The renderer routes nodes with a ready skin to the
/// SKINNED shader variants; a node whose skin doesn't match the mesh (e.g.
/// after updateMesh with different topology) falls back to a static draw.
class SkinnedMeshNode : public MeshNode {
public:
    /// Bone cap = palette UBO size. The palette lives in a std140 uniform
    /// block of 256 mat4s = 16 KB, which is exactly Vulkan's guaranteed
    /// minimum maxUniformBufferRange — so the cap never depends on the
    /// driver. A float-texture palette could lift the cap but costs 4 texel
    /// fetches per matrix per vertex and burns a sampler unit in the depth-
    /// only shadow pass; 256 comfortably covers character rigs (humanoids
    /// run ~60-180 bones), so the UBO is the better trade.
    static constexpr int kMaxBones = 256;

    explicit SkinnedMeshNode(const std::string& name = "");
    ~SkinnedMeshNode() override;   // out of line: AnimationPlayer is incomplete here

    SkinnedMeshNode* asSkinnedMesh() override { return this; }

    // --- Skin data ---

    /// Set per-vertex joints/weights (copies boneWeights + boneIndices from
    /// the SkinData; inverseBindMatrices are NOT consumed here — they're
    /// already folded into the skinning matrices the palette receives).
    /// Resets the palette to identity (bind pose). Returns false (and clears
    /// the skin) when the data is malformed: no bones, missing/mismatched
    /// weight and index streams, or boneCount > kMaxBones.
    bool setSkin(const bromesh::SkinData& skin);

    /// Number of bones in the palette (0 when no skin is set).
    int boneCount() const { return boneCount_; }

    /// Conservative local-space AABB of the CURRENT pose: the union of the
    /// bind AABB transformed by every palette matrix. Every skinned vertex is
    /// a convex combination of per-bone images M_i * p with p inside the bind
    /// AABB, so the union always contains the posed geometry — frustum
    /// culling by this box can never pop an animated mesh, at the cost of
    /// overestimating for far-reaching bones. Falls back to the bind AABB
    /// when no palette is staged.
    bromath::AABB3 posedLocalBounds() const;

    const bromesh::MeshData& posedMesh() const override;
    /// Exact, unlike posedLocalBounds.
    bromath::AABB3 posedBounds() const override;
    const bromesh::MeshBVH& posedBvh() const override;
    uint64_t poseGeneration() const override { return poseGeneration_; }

    /// True when the node has a skin whose vertex count matches the current
    /// mesh — the condition for rendering through the skinned pipeline.
    /// Re-checked against the mesh on every call so updateMesh() with a
    /// mismatched mesh degrades to a static (bind-buffer) draw, not UB.
    bool skinReady() const {
        const auto& w = skinWeights();
        return boneCount_ > 0 && !w.empty() && w.size() / 4 == currentMesh().vertexCount();
    }

    /// Draw skinned `geometry` (SharedGeometry::skin), which other nodes may
    /// draw too: its bones become the node's, the palette the bind pose.
    /// False (and nothing changed) when the geometry has no skin.
    bool setSkinnedGeometry(std::shared_ptr<const SharedGeometry> geometry);

    /// The skinned geometry whose skin the current level draws with, or null
    /// when the node's own streams (setSkin) skin it.
    const SharedGeometry* skinSource() const {
        const SharedGeometry* g = currentGeometry();
        return g && g->skinned() ? g : nullptr;
    }

    // --- Palette ---

    /// Upload skinning matrices: `mats` is count * 16 floats, column-major
    /// 4x4, laid out exactly like bromesh::computeSkinningMatrices output
    /// (world(bone) * inverseBind(bone)). Copies min(count, boneCount) — the
    /// GPU upload happens on the next render. Returns the number of matrices
    /// staged. Callable every frame from the JS thread; cheap memcpy.
    ///
    /// With `glideSec` above zero the node goes to that pose from the one it
    /// shows now over so many seconds of the scene's time, matrix by matrix
    /// in a straight line: whoever poses many bodies can pose each a few
    /// times a second and have it move every frame. The first pose a node is
    /// given is taken at once.
    int setSkinningMatrices(const float* mats, size_t count, float glideSec = 0.0f);
    /// Whether the node is still on its way to the pose it was last given.
    bool gliding() const { return glideOver_ > 0.0f; }
    const std::vector<float>& skinWeights() const {
        const SharedGeometry* s = skinSource();
        return s ? s->skin.weights : weights_;
    }
    const std::vector<uint16_t>& skinJoints() const {
        const SharedGeometry* s = skinSource();
        return s ? s->skin.joints : joints_;
    }
    const std::vector<float>& skinPalette() const { return palette_; }

    /// Moves when the joint/weight streams change (the renderer re-uploads
    /// its skin attribute buffer). The palette is per-frame data and has no
    /// generation: the renderer writes it into the frame's arena every draw.
    uint64_t skinGeneration() const { return skinGeneration_; }

    // --- Animation player ---

    /// Lazily-created skeletal animation player (setSkeleton/addClip/play —
    /// see AnimationPlayer). While it's active it stages the palette every
    /// tick; before the first play() (and after stop()) manual
    /// setSkinningMatrices keeps full control.
    AnimationPlayer& ensurePlayer();
    AnimationPlayer* player() const { return player_.get(); }

    // --- Creature rig ---

    /// The procedural rig that poses this node (creature/creature_rig.h), or
    /// null. While one is set it stages the palette each step; the animation
    /// player is not ticked.
    void setCreature(std::unique_ptr<creature::CreatureRig> rig);
    creature::CreatureRig* creature() const { return creature_.get(); }
    /// Whether the scene's tick steps the rig (else the app steps it).
    void setCreatureAutoStep(bool on) { creatureAuto_ = on; }
    bool creatureAutoStep() const { return creatureAuto_; }

    /// Ticks the creature rig (when it steps with the scene) or the animation
    /// player (SceneGraph::tickAnimations — windowed frame loop and headless
    /// virtual time).
    void onTick(float dtSec) override;

private:
    // CPU-side skin streams (4 per vertex each). Joints stored as u16 —
    // kMaxBones is 256 so the narrowing is always lossless.
    std::vector<float>    weights_;
    std::vector<uint16_t> joints_;
    int  boneCount_ = 0;
    uint64_t skinGeneration_ = nextResourceGeneration();

    // Palette (boneCount_ * 16 floats).
    std::vector<float> palette_;
    uint64_t poseGeneration_ = 1;
    bool everPosed_ = false;

    // The way to the pose last given (setSkinningMatrices with a glide).
    void glide(float dtSec);
    std::vector<float> glideFrom_, glideTo_;
    float glideAt_ = 0.0f, glideOver_ = 0.0f;  // seconds; glideOver_ 0: there

    mutable bromath::AABB3 posedBounds_;
    mutable uint64_t posedBoundsPose_ = 0, posedBoundsGeometry_ = 0;

    // The mesh as the palette poses it, for whoever measures it on the CPU.
    struct Posed;
    const Posed* posed() const;
    mutable std::unique_ptr<Posed> posed_;

    std::unique_ptr<AnimationPlayer> player_;
    std::unique_ptr<creature::CreatureRig> creature_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    bool creatureAuto_ = true;
};

} // namespace bro::scene
