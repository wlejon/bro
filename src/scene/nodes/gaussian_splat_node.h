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

/// Renders a 3D Gaussian Splat cloud (bromesh::GaussianSplatCloud) with EWA
/// splatting: each splat's 3D covariance is projected to a screen-space 2D
/// conic in the vertex shader and evaluated as an anisotropic Gaussian in the
/// fragment shader. One instanced quad per splat.
///
/// Transparency is order-dependent, so splats are depth-sorted back-to-front
/// on the CPU each time the camera moves enough, and view-dependent color is
/// evaluated from the spherical-harmonic coefficients on the same pass. It
/// draws with its own pipeline (distinct from the mesh/instanced ones) in a
/// dedicated splat pass (pass_gaussian_splat) with depth-test on,
/// depth-write off, and premultiplied-over blending.
struct SplatProxyOptions {
    int resolution = 64;
    float isoLevel = 0.20f;
    bool marchingCubes = false;
    float minOpacity = 0.02f;
    float paddingCells = 2.0f;
};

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
    /// Sorted back-to-front on the GPU in PassGaussianSplatSort (zero CPU resort).
    void setExternalSplatBuffer(std::shared_ptr<render::ComputeBuffer> buffer, size_t count,
                                std::optional<bromath::AABB3> bounds = std::nullopt,
                                float maxSigma = 1.0f);
    void clearExternalSplatBuffer();
    const std::shared_ptr<render::ComputeBuffer>& externalSplatBuffer() const { return externalSplatBuffer_; }
    size_t externalSplatCount() const { return externalSplatCount_; }

    /// Largest per-axis std-dev across all splats (node-local units — splat
    /// centers/scales live in cloud space and are taken through the node's
    /// world matrix by the splat pipeline). Culling pads the center bounds by
    /// a multiple of this to cover the 3-sigma quads the vertex shader emits;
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


    const std::vector<float>& instanceData() const { return instanceData_; }
    bool needsResort(const float* view16, const float eye[3],
                     const bromath::Mat4& model) const;
    void resort(const float* view16, const float eye[3],
                const bromath::Mat4& model);

private:
    void refreshBounds();

    bromesh::GaussianSplatCloud cloud_;
    std::shared_ptr<render::ComputeBuffer> externalSplatBuffer_;
    size_t externalSplatCount_ = 0;
    bromath::AABB3 bounds_{};
    float maxSigma_ = 0.0f;
    bool cloudDirty_ = false;

    // Per-splat instance record uploaded in sorted order:
    //   center.xyz (3) | scale.xyz (3) | quat.xyzw (4) | rgba (4) = 14 floats.
    static constexpr int kInstFloats = 14;
    std::vector<float> instanceData_;
    std::vector<uint32_t> order_;   // splat indices, back-to-front
    std::vector<float> depthKey_;   // scratch: view-space depth per splat

    // Camera + node-transform state at last sort, to skip re-sorting when the
    // view and the node are static.
    float lastEye_[3] = {0, 0, 0};
    float lastFwd_[3] = {0, 0, 0};
    float lastModel_[16] = {0};
    bool sorted_ = false;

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
