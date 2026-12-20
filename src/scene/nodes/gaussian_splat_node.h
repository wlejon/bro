#pragma once

#include "scene/scene_node.h"
#include <bromath/aabb.h>
#include <bromesh/analysis/bvh.h>
#include <bromesh/gaussian_splat.h>
#include <bromesh/mesh_data.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace bro::render {
class ComputeBuffer;
class VulkanCompute;
}

namespace bro::scene {

struct SplatProxyOptions {
    int resolution = 64;
    float isoLevel = 0.20f;
    bool marchingCubes = false;
    float minOpacity = 0.02f;
    float paddingCells = 2.0f;
};

/// A 3D Gaussian splat cloud: one held here (bromesh::GaussianSplatCloud, as
/// a trained .ply gives it) or rows in a GPU buffer. Drawn by
/// vulkan/draw/pass_gaussian_splat, which projects, colours and sorts the
/// splats on the GPU; the node hands it the cloud as rows and harmonics.
class GaussianSplatNode : public SceneNode {
public:
    explicit GaussianSplatNode(const std::string& name = "");
    ~GaussianSplatNode() override;

    GaussianSplatNode(const GaussianSplatNode&) = delete;
    GaussianSplatNode& operator=(const GaussianSplatNode&) = delete;

    Type type() const override { return Type::GaussianSplat; }

    // --- Cloud ---
    void setCloud(const bromesh::GaussianSplatCloud& cloud);
    void setCloud(bromesh::GaussianSplatCloud&& cloud);
    const bromesh::GaussianSplatCloud& cloud() const { return cloud_; }
    size_t splatCount() const { return externalSplatBuffer_ ? externalSplatCount_ : cloud_.count(); }
    const bromath::AABB3& localBounds() const { return bounds_; }

    /// Bind an external GPU ComputeBuffer storing `count` splats in canonical
    /// 16-float (64-byte) `(N, 16)` layout:
    ///   [0..3]: center.xyz, opacity
    ///   [4..7]: scale.xyz, 0
    ///   [8..11]: quat.xyzw
    ///   [12..15]: color.rgb, 0
    void setExternalSplatBuffer(std::shared_ptr<render::ComputeBuffer> buffer, size_t count,
                                std::optional<bromath::AABB3> bounds = std::nullopt,
                                float maxSigma = 1.0f);
    void clearExternalSplatBuffer();
    const std::shared_ptr<render::ComputeBuffer>& externalSplatBuffer() const { return externalSplatBuffer_; }
    size_t externalSplatCount() const { return externalSplatCount_; }

    /// Largest per-axis std-dev across all splats (node-local units — splat
    /// centers/scales live in cloud space and are taken through the node's
    /// world matrix by the splat pipeline). Culling pads the center bounds by
    /// a multiple of this to cover the 3-sigma quads the splat pass draws;
    /// transforming the padded box by the world matrix scales the pad along
    /// with the sigmas.
    float maxSigma() const { return maxSigma_; }

    // --- Solid watertight proxy mesh (for hardware RT, shadows, Box3D, acoustics, NavMesh) ---
    using SplatProxyOptions = bro::scene::SplatProxyOptions;

    /// Evaluate the anisotropic 3D Gaussian density + RGB field (on GPU via
    /// `gaussian_splat_density.bk` when `externalSplatBuffer_` and `compute` are
    /// present, else on CPU) and extract a closed vertex-colored `MeshData`.
    bromesh::MeshData extractProxyMesh(render::VulkanCompute* compute,
                                       const SplatProxyOptions& opts = {}) const;
    void setProxyMesh(bromesh::MeshData&& mesh);
    void clearProxyMesh();
    const bromesh::MeshData& proxyMesh() const { return proxyMesh_; }
    const bromath::AABB3& proxyBounds() const { return proxyBounds_; }
    const bromesh::MeshBVH& proxyBvh() const;
    uint64_t proxyMeshGeneration() const { return proxyMeshGen_; }
    void setRaytraceProxy(bool enabled);
    bool raytraceProxy() const { return raytraceProxy_; }
    void setCastsShadow(bool enabled) { castsShadow_ = enabled; }
    bool castsShadow() const { return castsShadow_; }

    // --- What the splat pass uploads ---
    static constexpr size_t kRowFloats = 16;
    /// Moves when the splats drawn are others: a cloud set, a buffer bound or
    /// let go. (Not when a bound buffer is written.)
    uint64_t sourceGeneration() const { return sourceGeneration_; }
    /// The held cloud in the buffer layout above, kRowFloats a splat, its
    /// colour the one that does not change with the view.
    void writeRows(float* out) const;
    /// The colour that does (draw/gaussian_splat_project.bk): how many
    /// spherical-harmonic coefficients past the first (0: none, and none for a
    /// bound buffer), and harmonicWords() words a splat, the largest of its
    /// values and each as a byte of it.
    uint32_t harmonicCoefficients() const;
    uint32_t harmonicWords() const;
    void writeHarmonics(uint32_t* out) const;

private:
    void refreshBounds();

    bromesh::GaussianSplatCloud cloud_;
    std::shared_ptr<render::ComputeBuffer> externalSplatBuffer_;
    size_t externalSplatCount_ = 0;
    bromath::AABB3 bounds_{};
    float maxSigma_ = 0.0f;
    uint64_t sourceGeneration_ = 1;

    // Cached solid proxy mesh + BVH for RT / shadows / CPU raycast / physics / NavMesh.
    bromesh::MeshData proxyMesh_;
    bromath::AABB3 proxyBounds_{};
    mutable std::unique_ptr<bromesh::MeshBVH> proxyBvh_;
    mutable bool proxyBvhDirty_ = false;
    uint64_t proxyMeshGen_ = 1;
    bool raytraceProxy_ = false;
    bool castsShadow_ = true;
};

} // namespace bro::scene
