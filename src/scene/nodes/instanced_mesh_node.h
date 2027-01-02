#pragma once

#include "scene/custom_shader.h"
#include "scene/nodes/instance_blocks.h"
#include "scene/nodes/instance_cells.h"
#include "scene/nodes/lod_reach.h"
#include "scene/nodes/mesh_node.h"
#include "scene/scene_node.h"
#include "scene/world/shade_map.h"
#include <bromath/aabb.h>
#include <bromesh/mesh_data.h>
#include <bromesh/analysis/bbox.h>
#include <bromesh/analysis/bvh.h>
#include "scene/texture_source.h"

#include <vector>
#include <cstdint>
#include <optional>

namespace bro::scene {

/// Renders many copies of one mesh in a single instanced draw.
/// One mesh + one material is shared across all instances; per-instance state is a
/// 4x3 affine model transform plus an RGBA color tint, packed as 16 floats:
///
///   [m00 m01 m02 tx]
///   [m10 m11 m12 ty]
///   [m20 m21 m22 tz]
///   [r   g   b   a ]
///
/// The instance color is multiplied with the material baseColor in the fragment
/// shader. The alpha channel is reserved for future per-instance atlas indexing.
class InstancedMeshNode : public SceneNode {
public:
    explicit InstancedMeshNode(const std::string& name = "");
    ~InstancedMeshNode() override = default;

    InstancedMeshNode(const InstancedMeshNode&) = delete;
    InstancedMeshNode& operator=(const InstancedMeshNode&) = delete;

    Type type() const override { return Type::InstancedMesh; }

    // --- Mesh ---

    void setMesh(const bromesh::MeshData& mesh);
    void setMesh(bromesh::MeshData&& mesh);
    const bromesh::MeshData& mesh() const { return mesh_; }
    const bromath::AABB3& localBounds() const { return bounds_; }

    // --- Per-LOD meshes & specialized shaders ---
    // Each LOD level owns its own mesh, distance band [minDistance, maxDistance],
    // optional crossfade share, shadow flags, and optional per-LOD CustomShaderState
    // (either a distinct .bk module or the node's module specialized with different
    // @knob values). When lods_ is non-empty, SceneMeshDrawer::prepareLods emits one
    // MeshDraw per LOD sharing the node's instance buffer and (user or auto-computed)
    // GPU cull spheres.
    struct LodLevel {
        bromesh::MeshData mesh;
        bromath::AABB3 bounds;
        uint64_t geometryGeneration = 0;
        float minDistance = 0.0f;
        float maxDistance = 0.0f;   // 0 = unbounded far distance
        float fade = 0.0f;          // 0..1 optional fade share
        bool castsShadow = true;
        bool shadowOnly = false;
        std::unique_ptr<CustomShaderState> customShader;
        mutable bromesh::MeshBVH bvh;
        mutable bool bvhDirty = true;
    };

    void setLodMeshes(std::vector<LodLevel>&& lods);
    void clearLodMeshes();
    bool hasLods() const { return !lods_.empty(); }
    size_t lodCount() const { return lods_.size(); }
    const std::vector<LodLevel>& lods() const { return lods_; }
    std::vector<LodLevel>& lodsMut() { return lods_; }
    const bromath::AABB3& effectiveLocalBounds() const { return hasLods() ? lodUnionBounds_ : bounds_; }
    uint64_t lodUnionGeneration() const { return lodUnionGeneration_; }
    const bromesh::MeshBVH& lod0Bvh() const;

    // --- Instances ---

    /// Set the per-instance buffer directly. `data` must point at exactly
    /// `count * 16` floats in the canonical layout. Bytes are copied; the
    /// caller's buffer can be freed immediately after this returns.
    void setInstances(const float* data, size_t count);

    /// Convenience: build the instance buffer from a 9-floats-per-instance
    /// (px py pz, qx qy qz qw, scale, variantIndex) array. variantIndex is
    /// packed into color.a (0..255 → 0..1); RGB defaults to white. Color
    /// can be overridden per-instance later via updateInstance().
    void setInstancesFromPosQuatScale(const float* data, size_t count);

    /// Draw the first `count` rows. Rows past the count keep what they held
    /// (a count grown back within them shows them again, nothing re-sent to
    /// the GPU); rows never held are identity, white.
    void setInstanceCount(size_t count);

    /// Draw `count` rows out of a kernel's buffer (the canonical layout, 64
    /// bytes a row), read on the GPU each frame: instances a kernel lays
    /// down, nothing of them on the CPU (instanceData() is empty, a raycast
    /// meets none, and the node's bounds are cullBounds(), without which it
    /// is never culled and casts nothing). The same buffer and count again
    /// is an edit: its rows were rewritten. setInstances goes back to rows
    /// given; null leaves no instances.
    void setInstanceRows(std::shared_ptr<render::ComputeBuffer> buffer, size_t count);
    const std::shared_ptr<render::ComputeBuffer>& instanceRowsBuffer() const { return rowsBuffer_; }

    /// Replace one instance's 16-float record in place.
    void updateInstance(size_t i, const float* data16);

    /// Room for `count` rows, so growing to them moves none.
    void reserveInstances(size_t count) { instanceData_.reserve(count * 16); }
    size_t instanceCount() const { return instanceCount_; }

    /// Decompose instance `i` into its affine rows: `outRows` receives 12
    /// floats (m00 m01 m02 tx, m10 …). False when `i` is out of range.
    bool instanceRows(size_t i, float* outRows) const {
        if (i >= instanceCount_ || instanceData_.size() < (i + 1) * 16) return false;
        const float* rec = instanceData_.data() + i * 16;
        for (int k = 0; k < 12; ++k) outRows[k] = rec[k];
        return true;
    }

    /// Instance `i`'s whole 16-float record: the 12 affine rows, then the
    /// RGBA tint. False when `i` is out of range.
    bool instanceRecord(size_t i, float* out16) const {
        if (i >= instanceCount_ || instanceData_.size() < (i + 1) * 16) return false;
        const float* rec = instanceData_.data() + i * 16;
        for (int k = 0; k < 16; ++k) out16[k] = rec[k];
        return true;
    }

    const std::vector<float>& instanceData() const { return instanceData_; }
    /// Moves whenever the instance rows change (setInstances, updateInstance, ...).
    uint64_t instanceGeneration() const { return instanceGeneration_; }

    /// Moves whenever the mesh changes (the renderer re-uploads geometry).
    uint64_t geometryGeneration() const { return geometryGeneration_; }

    /// Lazily-built, cached BVH over the instance mesh — one BVH shared by every
    /// instance, since they all draw the same geometry. Mirrors MeshNode::bvh().
    const bromesh::MeshBVH& bvh() const;

    // --- Material (mirrors MeshNode) ---

    void setColor(float r, float g, float b, float a = 1.0f) {
        if (a != color_[3] && alphaCutoff_ > 0.0f) bumpChangeGeneration();   // a cutout caster's cut
        color_[0] = r; color_[1] = g; color_[2] = b; color_[3] = a;
        emissiveColor_[0] = r; emissiveColor_[1] = g; emissiveColor_[2] = b;
    }
    const float* color() const { return color_; }

    // Material textures: tightly packed RGBA8, copied. The renderer uploads
    // a slot when its generation moves (see texture_source.h).
    void setBaseColorTexture(int width, int height, const uint8_t* rgba);
    void clearBaseColorTexture();
    bool hasBaseColorTexture() const { return !baseColorTex_.empty(); }
    const NodeTexture& baseColorTexture() const { return baseColorTex_; }

    void setNormalTexture(int width, int height, const uint8_t* rgba);
    void clearNormalTexture();
    bool hasNormalTexture() const { return !normalTex_.empty(); }
    const NodeTexture& normalTexture() const { return normalTex_; }

    void setMetallicRoughnessTexture(int width, int height, const uint8_t* rgba);
    void clearMetallicRoughnessTexture();
    bool hasMetallicRoughnessTexture() const { return !mrTex_.empty(); }
    const NodeTexture& metallicRoughnessTexture() const { return mrTex_; }

    void setOcclusionTexture(int width, int height, const uint8_t* rgba);
    void clearOcclusionTexture();
    bool hasOcclusionTexture() const { return !aoTex_.empty(); }
    const NodeTexture& occlusionTexture() const { return aoTex_; }

    void setEmissiveTexture(int width, int height, const uint8_t* rgba);
    void clearEmissiveTexture();
    bool hasEmissiveTexture() const { return !emissiveTex_.empty(); }
    const NodeTexture& emissiveTexture() const { return emissiveTex_; }

    void setEmissive(float e) { emissive_ = e; }
    float emissive() const { return emissive_; }

    void setUnlit(bool u) { unlit_ = u; }
    bool unlit() const { return unlit_; }

    /// Unlit as the renderer applies it — a custom shader suppresses unlit;
    /// same contract as MeshNode::effectiveUnlit.
    bool effectiveUnlit() const { return unlit_ && !customShader_; }

    /// Alpha-test cutoff. > 0 enables `discard` for fragments whose final
    /// alpha is below the threshold (used for leaf cards and similar
    /// cutout textures). 0 disables the test. A caster casts its cut (its
    /// texture's alpha times its vertex and instance alphas, not a fragment
    /// hook's), so a change redraws its shadow pages when that alpha can
    /// fall below 1; an opaque one casts the same either way.
    void  setAlphaCutoff(float c) {
        if (c != alphaCutoff_ && cutCanDrop()) bumpChangeGeneration();
        alphaCutoff_ = c;
    }
    float alphaCutoff() const { return alphaCutoff_; }
    /// Whether the shadow's cutout alpha can be below 1 anywhere.
    bool cutCanDrop() const {
        if (hasBaseColorTexture() || hasVertexColors() || color_[3] < 1.0f) return true;
        if (instanceData_.size() < size_t(instanceCount_) * 16) return true;
        for (size_t i = 0; i < instanceCount_; ++i) {
            if (instanceData_[i * 16 + 15] < 1.0f) return true;
        }
        return false;
    }

    /// Alpha to coverage (MeshNode::setAlphaToCoverage).
    void setAlphaToCoverage(bool on) { alphaToCoverage_ = on; }
    bool alphaToCoverage() const { return alphaToCoverage_; }

    /// Disable back-face culling for this node. Required for double-sided
    /// foliage so the back face of a leaf card is also visible.
    void setDoubleSided(bool b) { doubleSided_ = b; }
    bool doubleSided() const { return doubleSided_; }

    /// Light through a double-sided surface from behind, 0..1 (MeshNode::subsurface).
    void setSubsurface(float s) { subsurface_ = s; }
    float subsurface() const { return subsurface_; }

    /// Shade map (see shade_map.h): same contract as MeshNode::setShadeMap.
    void setShadeMap(ShadeMapProvider p) { shadeMap_ = std::move(p); }
    void clearShadeMap() { shadeMap_ = nullptr; }
    const ShadeMapProvider* shadeMap() const {
        return shadeMap_ ? &shadeMap_ : nullptr;
    }

    // --- Static batching ---
    // Collapse ALL instances into ONE merged mesh drawn as a single instance.
    // An instanced draw carries a fixed ~7-9us of GPU time PER INSTANCE
    // on some drivers (measured + Nsight-confirmed), independent of the
    // instance's geometry — negligible for a big mesh drawn a few times, but
    // catastrophic for high counts of tiny (few-triangle) meshes (20000 quads =
    // ~150ms vs ~0.03ms merged). Static batch bakes each instance's transform
    // into vertices, its RGB tint into vertex colors, and its atlas cell into
    // UVs, then draws the merge as instanceCount=1 through the SAME shader, so
    // it renders pixel-identical while paying the per-instance cost exactly
    // once. Trade-off: merged geometry costs memory, and any instance/mesh
    // change forces an O(total-verts) CPU rebake on the next draw — only worth
    // it when instances rarely move and each mesh is small. Ignored while a
    // custom shader is set (camera-facing billboards can't bake a static
    // transform — they use a shader-side merge instead). Atlas baking assumes a
    // base-colour-only material (normal/MR/AO/emissive keep raw UVs in the
    // shader, so they'd mis-sample a baked atlas sub-rect).
    void setStaticBatch(bool b);
    bool staticBatch() const { return staticBatch_; }

    /// True when the NEXT draw renders as one merged instance: the flag is on,
    /// there is geometry to merge, and no custom shader overrides it. The
    /// renderer keys the atlas + vertex-colour-tint uniforms off this.
    bool renderingBatched() const {
        return staticBatch_ && !customShader_ && !rowsBuffer_ && instanceCount_ > 0 && !mesh_.empty();
    }
    /// Atlas grid the current draw samples: 1x1 when batched (the cell is baked
    /// into the merged UVs so the shader must NOT remap), else the authored grid.
    /// The merged geometry a batched draw renders (renderingBatched()),
    /// rebaked here when an instance, the mesh or the atlas changed since.
    const bromesh::MeshData& staticBatchMesh() const {
        if (batchDirty_) rebuildStaticBatch();
        return batchMesh_;
    }
    /// Changes whenever staticBatchMesh() is rebaked (GPU cache key).
    uint64_t staticBatchGeneration() const { return batchGeneration_; }
    int effectiveAtlasCols() const { return renderingBatched() ? 1 : atlasCols_; }
    int effectiveAtlasRows() const { return renderingBatched() ? 1 : atlasRows_; }
    /// Whether the draw applies per-vertex colour as albedo: a batched draw
    /// bakes the per-instance tint into vertex colours and always needs it on.
    bool useVertexColorForDraw() const {
        return renderingBatched() ? batchMesh_.hasColors() : vertexColorTintEnabled();
    }

    // --- GPU foliage scatter mode ---
    // Expand `segCount` branch segments into leaves entirely in the vertex
    // shader (vulkan/shaders/draw/mesh_main.bk mesh_scatter_vert), so the tens-of-thousands-of-leaves
    // scatter never touches the CPU and no per-leaf instance buffer is built or
    // uploaded — only the compact per-segment buffer is. The draw issues
    // `segCount * maxPerSeg` instances; slots past a segment's leaf count clip
    // to a degenerate triangle. `segData` is segCount*8 floats, 2 RGBA32F
    // texels per segment: [from.xyz, radius] then [dir.xyz, leafCount], with
    // dir = to - from and leafCount the CPU-precomputed integer leaf count.
    // Mirrors bromesh::placeLeavesOnBranches; obstacle avoidance / dedup are not
    // modelled (use the CPU path for those). Sets the node into scatter mode —
    // setInstances() and scatter are mutually exclusive. The draw issues one
    // leaf per copy of the mesh, several copies an instance
    // (scatterBatchMesh); `instSeg` (instCount entries) maps each leaf to its
    // segment index, so only the last instance has spare (degenerate) copies.
    //
    // Clump mode (`clumps`): the records are leaf clumps instead of segments,
    // [centre.xyz, radius] then [twig dir.xyz, 0], and each leaf sits in its
    // clump's shell as bromesh::placeLeavesInClumps places it (upBias,
    // tiltJitter, shell, baseScale, scaleJitter, seed; the others unused).
    struct ScatterParams {
        uint32_t seed = 0;
        float    upBias = 0.5f, tiltJitter = 0.3f, rollJitter = 0.2f;
        float    baseScale = 1.0f, scaleJitter = 0.2f, scaleByRadius = 0.0f;
        float    refRadius = 0.05f, densityFalloff = 0.0f;
        bool     clumps = false;
        float    shell = 0.4f;
    };
    void setScatterSegments(const float* segData, size_t segCount,
                            const float* instSeg, size_t instCount,
                            const ScatterParams& params,
                            const float boundsMin[3], const float boundsMax[3]);
    bool isScatter() const { return scatterMode_; }
    /// The geometry a scatter draw binds: `scatterCopies()` copies of mesh()
    /// end to end, so one instance draws that many leaves (leaf = instance *
    /// copies + vertex / mesh vertex count). A GPU pays a fixed front-end cost
    /// per instance, and a leaf card is a few dozen vertices: one instance
    /// per leaf made the scatter cost track its leaf count rather than its
    /// vertices. Rebuilt when the mesh changes (keyed by geometryGeneration()).
    const bromesh::MeshData& scatterBatchMesh() const;
    int scatterCopies() const { scatterBatchMesh(); return scatterCopies_; }
    size_t scatterSegCount() const { return scatterSegCount_; }
    size_t scatterInstanceCount() const { return scatterInstCount_; }
    const ScatterParams& scatterParams() const { return scatterParams_; }
    const std::vector<float>& scatterSegments() const { return scatterData_; }
    const std::vector<float>& scatterInstanceSegments() const { return scatterInstSeg_; }

    // --- GPU procedural branch-tube mode ---
    // Synthesise tapered tube (stem) geometry entirely in the vertex shader
    // (vulkan/shaders/draw/mesh_main.bk mesh_tube_vert) from a compact per-segment storage buffer, so
    // a growing skeleton re-uploads only the segment records — never a re-baked
    // multi-MB merged mesh. `segData` is segCount*8 floats, 2 RGBA32F texels per
    // segment: [from.xyz, radiusFrom] then [to.xyz, radiusTo]. Each segment
    // draws `sides` quads (a capless tube wall); the draw issues
    // segCount*sides*6 vertices with NO vertex or instance attributes (the VS
    // reads the vertex index + the segment records). Mutually exclusive with
    // mesh instances and with scatter mode. Casts shadows through
    // shadow/shadow.bk's shadow_tube_vert and receives them like any lit mesh.
    //
    // `tangents` (optional, segCount*6 floats: the bark's direction at
    // `from`, then at `to`) mitres the joints: each end ring lies in the
    // plane across that direction rather than across the segment, so where a
    // limb bends from one segment into the next both rings are the same
    // ellipse and the bark closes. Stored as a third record per segment,
    // [oct(tangentFrom), oct(tangentTo)] (octahedral unit vectors).
    void setTubeSegments(const float* segData, size_t segCount, int sides,
                         float radiusScale,
                         const float boundsMin[3], const float boundsMax[3],
                         const float* tangents = nullptr);
    bool isTube() const { return tubeMode_; }
    size_t tubeSegCount() const { return tubeSegCount_; }
    int tubeSides() const { return tubeSides_; }
    float tubeRadiusScale() const { return tubeRadiusScale_; }
    /// Records per segment: 3 with mitred joints, else 2.
    int tubeRecordStride() const { return tubeJoints_ ? 3 : 2; }
    const std::vector<float>& tubeSegments() const { return tubeData_; }
    /// Vertices a full tube draw issues (segCount * sides * 6).
    size_t tubeVertexCount() const { return tubeSegCount_ * (size_t)tubeSides_ * 6; }

    void setMetallic(float m) { metallic_ = m; }
    float metallic() const { return metallic_; }

    void setRoughness(float r) { roughness_ = r; }
    float roughness() const { return roughness_; }

    void setEmissiveColor(float r, float g, float b) {
        emissiveColor_[0] = r; emissiveColor_[1] = g; emissiveColor_[2] = b;
    }
    const float* emissiveColor() const { return emissiveColor_; }

    void setDepthBias(float factor, float units) {
        depthBiasFactor_ = factor; depthBiasUnits_ = units;
    }
    float depthBiasFactor() const { return depthBiasFactor_; }
    float depthBiasUnits() const { return depthBiasUnits_; }

    void setNearClipDist(float d) { nearClipDist_ = d; }
    /// Whether it is seen through where it stands in the view kept clear
    /// (scene.setClearView).
    void setClears(bool c) { clears_ = c; }
    bool clears() const { return clears_; }
    float nearClipDist() const { return nearClipDist_; }
    /// As MeshNode::setFadeOutDist.
    void setFadeOutDist(float d) { fadeOutDist_ = d > 0.0f ? d : 0.0f; }
    float fadeOutDist() const { return fadeOutDist_; }
    /// As MeshNode::setFadeInDist.
    void setFadeInDist(float d) { fadeInDist_ = d > 0.0f ? d : 0.0f; }
    float fadeInDist() const { return fadeInDist_; }

    void setCastsShadow(bool b) { castsShadow_ = b; }
    bool castsShadow() const { return castsShadow_; }
    /// Casts its shadow and draws nothing else (MeshNode::setShadowOnly).
    void setShadowOnly(bool b) { shadowOnly_ = b; }
    bool shadowOnly() const { return shadowOnly_; }
    void setProbed(bool b) { probed_ = b; }
    bool probed() const { return probed_; }   // (MeshNode::probed)
    /// Which part of its sun shadow it casts (MeshNode::setShadowRange).
    void setShadowRange(ShadowRange r) { shadowRange_ = r; }
    ShadowRange shadowRange() const { return shadowRange_; }

    void setFleeting(bool b) { fleeting_ = b; }
    bool fleeting() const { return fleeting_; }   // (MeshNode::fleeting)
    void setRestless(bool b) { restless_ = b; }
    bool restless() const { return restless_; }   // (MeshNode::restless)
    /// Instance i is the same thing from one setInstances to the next (a bird
    /// of a flock, not the i-th nearest tile): temporal antialiasing follows
    /// each by its matrix and colour record from where the last render had it.
    /// Rows a kernel writes are followed from one buffer to the next: it
    /// writes two by turns.
    void setFollowInstances(bool b) { followInstances_ = b; }
    bool followInstances() const { return followInstances_; }

    void setReceivesShadow(bool b) { receivesShadow_ = b; }
    bool receivesShadow() const { return receivesShadow_; }

    /// Atlas grid for the baseColor texture. (cols, rows) = (1, 1) means no
    /// atlas — the texture is sampled normally. With cols > 1 or rows > 1 the
    /// texture is treated as a cols x rows grid of cells, and each instance
    /// samples the cell selected by variantIndex packed into color.a by
    /// setInstancesFromPosQuatScale().
    void setAtlasGrid(int cols, int rows) {
        atlasCols_ = cols < 1 ? 1 : cols;
        atlasRows_ = rows < 1 ? 1 : rows;
        batchDirty_ = true;   // the batch bakes the atlas cell into its UVs
        if (alphaCutoff_ > 0.0f) bumpChangeGeneration();   // and a cutout caster casts the cell's alpha
    }
    int atlasCols() const { return atlasCols_; }
    int atlasRows() const { return atlasRows_; }

    // --- Custom shader ---
    // Same surface as MeshNode (see custom_shader.h). The renderer compiles
    // the INSTANCED program variant — the vertex hook runs in mesh-local
    // space, before the per-instance transform, so a displacement applies
    // identically to every instance in its own frame. The shadow pass runs
    // the same hook before the instance rows, so the shadow moves with it.

    void setCustomShaderModule(std::string module, std::string file,
                               std::vector<std::pair<std::string, std::string>> modules = {},
                               bool hasVertex = false,
                               std::vector<std::pair<std::string, double>> knobs = {}) {
        customShader_ = CustomShaderState::makeModule(std::move(module), std::move(file),
                                                      std::move(modules), std::move(knobs));
        if (hasVertex) customShader_->hasVertex = true;
        bumpChangeGeneration();
    }
    void clearCustomShader() {
        customShader_.reset();
        bumpChangeGeneration();
    }
    bool hasCustomShader() const { return customShader_ != nullptr; }
    const CustomShaderState* customShader() const { return customShader_.get(); }
    CustomShaderState* customShaderMut() { return customShader_.get(); }
    void setCustomShaderKnobs(std::vector<std::pair<std::string, double>> knobs) {
        if (customShader_) {
            customShader_->setKnobs(std::move(knobs));
            bumpChangeGeneration();
        }
    }
    void bumpCustomShaderReloadGen() {
        if (customShader_) {
            customShader_->bumpReloadGen();
            bumpChangeGeneration();
        }
    }
    /// Its shadow pages are redrawn only when the value changed and fn
    /// vertex, which places the shadow, reads it. (An edit in place,
    /// editGeneration(): the node stays in the cached depth.)
    void setCustomShaderUniform(const std::string& name, int comps,
                                const float* vals) {
        bool bumpEdit = false;
        if (customShader_ && customShader_->setUniform(name, comps, vals) && customShader_->hasVertexPos &&
            customShader_->vertexReads(name)) {
            bumpEdit = true;
        }
        for (auto& lod : lods_) {
            if (lod.customShader && lod.customShader->setUniform(name, comps, vals) &&
                lod.customShader->hasVertexPos && lod.customShader->vertexReads(name)) {
                bumpEdit = true;
            }
        }
        if (bumpEdit) bumpEditGeneration();
    }
    /// A vertex hook that places its vertices from its bound state alone
    /// (uniforms, buffers, textures, the vertex and instance index: no clock,
    /// camera or wind, and no buffer a kernel rewrites without binding it
    /// again) casts a still shadow: its cached pages are redrawn when a
    /// binding changes, not every frame.
    void setHookStill(bool v) {
        if (v != hookStill_) { hookStill_ = v; bumpChangeGeneration(); }
    }
    bool hookStill() const { return hookStill_; }
    void setCustomShaderBuffer(const std::string& name, std::shared_ptr<render::ComputeBuffer> buffer) {
        bindCustomShaderBuffer(userBuffers_, name, std::move(buffer));
        bumpEditGeneration();
    }
    const std::vector<CustomShaderBuffer>& customShaderBuffers() const { return userBuffers_; }

    /// The instance count, read on the GPU each frame: u32 `word` of `buffer`
    /// (what a kernel wrote before the frame), clamped to instanceCount();
    /// instances 0..n-1 of the rows draw, in every pass. Null: instanceCount().
    /// Not for a static batch (its merged mesh draws whole).
    void setInstanceCountBuffer(std::shared_ptr<render::ComputeBuffer> buffer, uint32_t word) {
        countBuffer_ = std::move(buffer);
        countWord_ = word;
        bumpChangeGeneration();
    }
    const std::shared_ptr<render::ComputeBuffer>& instanceCountBuffer() const { return countBuffer_; }
    uint32_t instanceCountWord() const { return countWord_; }

    /// Each instance's sphere, node space (centre, radius: four floats an
    /// instance, in row order), read on the GPU: the camera and every shadow
    /// view draw only the instances whose sphere reaches them (a frame's
    /// first pass compacts each view's rows), so a crowd whose vertex hook
    /// places its instances casts and draws only what each view holds. A
    /// hook's instance_index is the instance's own index all the same. Null:
    /// every instance draws in every view.
    ///
    /// `maxDistance` (m, 0: none) also culls an instance whose sphere lies
    /// wholly past it from the eye, in every view, a shadow page drawn
    /// included (that page keeps what it was drawn with); `fade` (0-1) is the
    /// share of maxDistance over which instances drop out, each at its own
    /// hashed distance in [maxDistance (1 - fade), maxDistance], so a set
    /// thins rather than ending at a line. `minDistance` (m, 0: none) culls
    /// an instance whose sphere lies wholly nearer than it, in every view: a
    /// coarse level of detail drawn from its fadeInDist out skips the
    /// instances its fade would cut whole.
    ///
    /// The same buffer bound again with the same distances (its spheres
    /// rewritten) is an edit, as a shader buffer bound again is: a still
    /// caster's cached shadow is redrawn in place, not dropped for the
    /// overlays.
    void setInstanceCullSpheres(std::shared_ptr<render::ComputeBuffer> buffer, float maxDistance = 0.0f,
                                float fade = 0.0f, float minDistance = 0.0f) {
        maxDistance = maxDistance > 0.0f ? maxDistance : 0.0f;
        fade = fade < 0.0f ? 0.0f : fade > 1.0f ? 1.0f : fade;
        minDistance = minDistance > 0.0f ? minDistance : 0.0f;
        const bool same = buffer && buffer == cullSpheres_ && maxDistance == cullMaxDistance_ && fade == cullFade_ &&
                          minDistance == cullMinDistance_;
        cullSpheres_ = std::move(buffer);
        cullMaxDistance_ = maxDistance;
        cullFade_ = fade;
        cullMinDistance_ = minDistance;
        if (same) bumpEditGeneration();
        else bumpChangeGeneration();
    }
    /// Instances whose sphere is narrower on the camera's screen than this
    /// many pixels are thinned (0: none): a share of them is drawn, each
    /// grown to that width, so together they cover what they all would. One
    /// comes and goes growing from nothing, the same ones at every level of
    /// detail. For culled rows; shadows are cast by every one of them.
    void setThinPixels(float pixels) { thinPixels_ = pixels > 0.0f ? pixels : 0.0f; }
    float thinPixels() const { return thinPixels_; }

    /// Where the rows lie, a box a block of them (instance_blocks.h): a view
    /// culls only the rows of the blocks it reaches, and none of a node it
    /// reaches no block of. For culled rows (setInstanceCullSpheres or a LOD
    /// chain's own spheres), whose spheres the boxes must hold. Set again, it
    /// is an edit, as the rows set again are. Null: the rows are one block.
    void setInstanceBlocks(std::unique_ptr<const InstanceBlocks> blocks) {
        blocks_ = std::move(blocks);
        bumpEditGeneration();
    }
    const InstanceBlocks* instanceBlocks() const { return blocks_.get(); }
    /// Which levels hold a row, kept from render to render (the drawer's).
    LodReach& lodReach() { return lodReach_; }

    const std::shared_ptr<render::ComputeBuffer>& instanceCullSpheres() const { return cullSpheres_; }
    float instanceCullMaxDistance() const { return cullMaxDistance_; }
    float instanceCullFade() const { return cullFade_; }
    float instanceCullMinDistance() const { return cullMinDistance_; }

    using UserTexture = MeshNode::UserTexture;
    bool setCustomShaderTexture(const std::string& name, int width, int height, const float* data,
                                bool mipmap = false, bool repeat = false, bool clampT = false, int channels = 1) {
        bool changed = false;
        const bool ok = MeshNode::setUserTexture(userTextures_, name, width, height, data, mipmap, repeat, clampT, channels, changed);
        if (changed) bumpChangeGeneration();
        return ok;
    }
    bool updateCustomShaderTexture(const std::string& name, int x, int y, int width, int height, const float* data) {
        bool changed = false;
        const bool ok = MeshNode::updateUserTexture(userTextures_, name, x, y, width, height, data, changed);
        if (changed) bumpChangeGeneration();
        return ok;
    }
    bool setCustomShaderTextureArray(const std::string& name, int width, int height, int layers, int channels,
                                     bool mipmap = false, bool repeat = false, bool clampT = false, bool volume = false) {
        bool changed = false;
        const bool ok = MeshNode::setUserTextureArray(userTextures_, name, width, height, layers, channels, mipmap, repeat, clampT, volume, changed);
        if (changed) bumpChangeGeneration();
        return ok;
    }
    bool setCustomShaderTextureEncoding(const std::string& name, UserTexture::Encoding encoding) {
        bool changed = false;
        const bool ok = MeshNode::setUserTextureEncoding(userTextures_, name, encoding, changed);
        if (changed) bumpChangeGeneration();
        return ok;
    }
    bool setCustomShaderTextureArrayLayer(const std::string& name, int layer, const float* data) {
        bool changed = false;
        const bool ok = MeshNode::setUserTextureArrayLayer(userTextures_, name, layer, data, changed);
        if (changed) bumpChangeGeneration();
        return ok;
    }
    bool setCustomShaderTextureBuffer(const std::string& name, int width, int height, int layers, int channels,
                                      std::shared_ptr<render::ComputeBuffer> source, bool repeat, bool volume = false,
                                      UserTexture::Encoding encoding = UserTexture::Encoding::Float32, int atlas = 1,
                                      bool mipmap = false) {
        bool changed = false;
        const bool ok = MeshNode::setUserTextureBuffer(userTextures_, name, width, height, layers, channels, std::move(source), repeat, volume, encoding, atlas, mipmap, changed);
        if (changed) bumpChangeGeneration();
        return ok;
    }
    bool setCustomShaderTextureBytes(const std::string& name, std::shared_ptr<const SharedTexels> texels) {
        bool changed = false;
        const bool ok = MeshNode::setUserTextureBytes(userTextures_, name, std::move(texels), changed);
        if (changed) bumpChangeGeneration();
        return ok;
    }
    void clearCustomShaderTexture(const std::string& name) { setCustomShaderTexture(name, 0, 0, nullptr); }
    const std::vector<UserTexture>& customShaderTextures() const { return userTextures_; }
    std::vector<UserTexture>& customShaderTextures() { return userTextures_; }

    // --- Vegetation (wind sway) ---
    // Per-instance or per-segment records that bend the node in the scene's
    // wind field (scene/world/wind_field.h; layout in docs/vegetation-api.js
    // "Vegetation records", vulkan/shaders/common/vegetation.bk): 16 floats an
    // instance, (root.xyz, height) (crown.xyz, crownRadius) (anchor.xyz,
    // weight) (axis, twig, limb, trunk); or, for a scatter or tube node, 16
    // floats a segment, (root.xyz, height) (crown.xyz, crownRadius)
    // (weightFrom, weightTo, 0, 0) (0, twig, limb, trunk). Records that do
    // not match the node's instances / segments are kept but not drawn.
    void setVegetation(const float* data, size_t floats);
    const std::vector<float>& vegetation() const { return vegetation_; }
    bool hasVegetation() const;
    /// The tallest record's height (node space): how far the sway can reach.
    float vegetationHeight() const { return vegetationHeight_; }

    // --- Culling margin ---
    // Extra world-space padding added to the whole-node culling bounds —
    // same contract as MeshNode::setCullMargin (vertex displacement doesn't
    // grow bounds automatically).
    void setCullMargin(float m) { cullMargin_ = m < 0.0f ? 0.0f : m; }
    float cullMargin() const { return cullMargin_; }

    /// Where the node draws, in node space, when a vertex hook places its
    /// vertices (a crowd skinned from a kernel's poses, anywhere on its
    /// field): replaces the instances' bounds for culling, the shadow views'
    /// included (cullMargin still pads it). nullopt: the instances' bounds.
    void setCullBounds(std::optional<bromath::AABB3> box) {
        cullBounds_ = box;
        instanceBoundsDirty_ = true;
        bumpChangeGeneration();
    }
    const std::optional<bromath::AABB3>& cullBounds() const { return cullBounds_; }

    /// Compute the world-space AABB enclosing every instance's transformed
    /// local mesh bounds. Used by shadow frustum fitting. Returns false if
    /// there are no instances or the mesh is empty.
    bool computeWorldInstanceBounds(float outMin[3], float outMax[3]) const;
    /// Each instance's world box, grown by `pad`, when there are no more
    /// than `most` and the instances' transforms say where they are (no cull
    /// bounds, no rows on the GPU, no segments); else `out` is left empty.
    void worldInstanceBoxes(float pad, size_t most, std::vector<bromath::AABB3>& out) const;
    /// Whether `view` (of the world's space) may hold any instance, each where
    /// its own transform says; true where that does not say where it draws
    /// (rows on the GPU, cull bounds, segments, sway, a vertex hook not said to
    /// be still). `render`: which render asks (InstanceCells::meet).
    bool instancesMeet(const bromath::Frustum& view, uint32_t render) const;

    bool hasVertexColors() const { return hasVertexColors_; }

    /// Whether the per-vertex color stream tints albedo. See
    /// MeshNode::setVertexColorTint — forcing it off keeps a color buffer
    /// as the wind-bend channel only, so instanced foliage sways without
    /// the bend gradient washing its material colour.
    void setVertexColorTint(bool b) { vertexColorTint_ = b ? 1 : 0; }
    bool vertexColorTintEnabled() const {
        return (vertexColorTint_ < 0) ? hasVertexColors_
                                      : (vertexColorTint_ != 0 && hasVertexColors_);
    }

private:
    // Rebake batchMesh_ from mesh_ + instanceData_ (static-batch path). Clears
    // batchDirty_ and bumps batchGeneration_.
    void rebuildStaticBatch() const;
    void instancesChanged();

    bromesh::MeshData mesh_;
    std::vector<LodLevel> lods_;
    bromath::AABB3 lodUnionBounds_;
    uint64_t lodUnionGeneration_ = nextResourceGeneration();
    std::vector<float> vegetation_;
    float vegetationHeight_ = 0.0f;
    uint64_t geometryGeneration_ = nextResourceGeneration();
    bromath::AABB3 bounds_;

    // Cached BVH over mesh_, invalidated by setMesh. Covers the instance mesh
    // in its own local space; instance transforms are applied to the ray.
    mutable bromesh::MeshBVH bvh_;
    mutable bool bvhDirty_ = true;

    std::vector<float> instanceData_;
    uint64_t instanceGeneration_ = 1;
    size_t instanceCount_ = 0;
    std::shared_ptr<render::ComputeBuffer> rowsBuffer_;    // setInstanceRows
    std::shared_ptr<render::ComputeBuffer> countBuffer_;   // setInstanceCountBuffer
    uint32_t countWord_ = 0;
    std::shared_ptr<render::ComputeBuffer> cullSpheres_;   // setInstanceCullSpheres
    std::unique_ptr<const InstanceBlocks> blocks_;          // setInstanceBlocks
    LodReach lodReach_;
    mutable InstanceCells cells_;                           // instancesMeet
    float cullMaxDistance_ = 0.0f;                          // its maxDistance (0: none)
    float cullFade_ = 0.0f;                                 // and fade
    float thinPixels_ = 0.0f;                               // setThinPixels
    float cullMinDistance_ = 0.0f;                          // its minDistance (0: none)
    std::optional<bromath::AABB3> cullBounds_;              // setCullBounds
    bool hookStill_ = false;                                // setHookStill

    // Static batching: mesh_ + instanceData_ merged into one draw. batchMesh_
    // is the baked geometry drawn (instead of mesh_) when renderingBatched().
    // Baked lazily on the render path, hence mutable.
    bool staticBatch_ = false;
    mutable bool batchDirty_ = true;
    mutable bromesh::MeshData batchMesh_;
    mutable uint64_t batchGeneration_ = 0;

    // Node-space union of instance-transformed mesh bounds, rebuilt lazily by
    // computeWorldInstanceBounds when the mesh or instances change. Cached
    // because frustum culling queries the bounds every frame and the rebuild
    // is O(instances).
    mutable bromath::AABB3 instanceBoundsCache_;
    mutable bool instanceBoundsDirty_ = true;

    // Scatter mode (see setScatterSegments): the packed segment records.
    bool scatterMode_ = false;
    std::vector<float> scatterData_;     // segCount*8 floats (2 RGBA32F texels)
    std::vector<float> scatterInstSeg_;  // instCount floats (leaf → segment idx)
    size_t scatterSegCount_ = 0;
    size_t scatterInstCount_ = 0;
    mutable bromesh::MeshData scatterBatch_;      // scatterBatchMesh()
    mutable uint64_t scatterBatchGeneration_ = 0;
    mutable int scatterCopies_ = 1;
    ScatterParams scatterParams_;
    bromath::AABB3 scatterBounds_;

    // Procedural branch-tube mode (see setTubeSegments): the packed segment
    // records.
    bool tubeMode_ = false;
    std::vector<float> tubeData_;   // segCount*8 (or *12 with joints) floats
    bool   tubeJoints_ = false;
    size_t tubeSegCount_ = 0;
    int    tubeSides_ = 6;
    float  tubeRadiusScale_ = 1.0f;
    bromath::AABB3 tubeBounds_;
    NodeTexture baseColorTex_;
    NodeTexture normalTex_;
    NodeTexture mrTex_;
    NodeTexture aoTex_;
    NodeTexture emissiveTex_;

    // Material
    bool hasVertexColors_ = false;
    // Albedo vertex-color tint: -1 auto, 0 forced off, 1 forced on.
    int  vertexColorTint_ = -1;
    float color_[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float emissive_ = 0.0f;
    float emissiveColor_[3] = {1.0f, 1.0f, 1.0f};
    float metallic_ = 0.0f;
    float roughness_ = 0.7f;
    bool  unlit_ = false;
    float alphaCutoff_ = 0.0f;
    bool  doubleSided_ = false;
    float subsurface_ = 0.0f;

    float depthBiasFactor_ = 0.0f;
    float depthBiasUnits_ = 0.0f;
    float nearClipDist_ = 0.0f;
    bool clears_ = true;
    float fadeOutDist_ = 0.0f;
    float fadeInDist_ = 0.0f;

    bool castsShadow_ = true;
    bool shadowOnly_ = false;
    bool probed_ = true;
    ShadowRange shadowRange_ = ShadowRange::All;
    bool alphaToCoverage_ = false;
    bool receivesShadow_ = true;
    bool fleeting_ = false;
    bool restless_ = false;
    bool followInstances_ = false;

    int atlasCols_ = 1;
    int atlasRows_ = 1;

    // Custom shader chunks + user-uniform values (null = default pipeline).
    std::unique_ptr<CustomShaderState> customShader_;
    std::vector<UserTexture> userTextures_;
    std::vector<CustomShaderBuffer> userBuffers_;
    float cullMargin_ = 0.0f;
    ShadeMapProvider shadeMap_;
};

} // namespace bro::scene
