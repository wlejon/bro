#pragma once

#include "scene/custom_shader.h"
#include "scene/scene_node.h"
#include "scene/nodes/shared_geometry.h"
#include "scene/nodes/shared_texels.h"
#include "scene/world/shade_map.h"
#include "scene/world/shadow_plan.h"
#include <bromath/aabb.h>
#include <bromesh/mesh_data.h>
#include <bromesh/analysis/bvh.h>
#include "scene/texture_source.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bro::scene {

class SkinnedMeshNode;

/// A renderable 3D mesh node: bromesh::MeshData plus a PBR material. The node
/// holds CPU data only; the scene renderer keeps the GPU copies keyed by node
/// id and refreshes them when geometryGeneration() or a texture slot's
/// generation moves (scene/texture_source.h).
class MeshNode : public SceneNode {
public:
    explicit MeshNode(const std::string& name = "");
    ~MeshNode() override;

    MeshNode(const MeshNode&) = delete;
    MeshNode& operator=(const MeshNode&) = delete;

    Type type() const override { return Type::Mesh; }

    /// Downcast hook: non-null when this node is a SkinnedMeshNode. Skinned
    /// meshes deliberately keep Type::Mesh so every Mesh-typed walk (shadow
    /// gather, bounds, raycast, material setters) treats them uniformly; the
    /// renderer routes them to the skinned program via this hook instead of
    /// a separate Type.
    virtual SkinnedMeshNode* asSkinnedMesh() { return nullptr; }

    // --- Draw mode ---

    /// What primitive the index buffer encodes. Triangles is the default
    /// and matches every existing call site. Lines reinterprets `indices` as
    /// pairs of endpoint indices. Lines lack normals/UVs/
    /// tangents, so switching to Lines also flips the node to unlit and
    /// disables shadow casting (lines can't sensibly shadow anything).
    enum class DrawMode { Triangles, Lines };

    void setDrawMode(DrawMode m);
    DrawMode drawMode() const { return drawMode_; }

    /// Line width in pixels for line-mode draws. Honoured where the device
    /// has wideLines (clamped to its range); 1 elsewhere, MoltenVK included.
    /// Ignored when drawMode == Triangles.
    void setLineWidth(float w) { lineWidth_ = (w > 0.0f) ? w : 1.0f; }
    float lineWidth() const { return lineWidth_; }

    // --- Mesh data ---

    /// Set mesh geometry. Uploads to GPU on next render and invalidates the
    /// cached BVH (rebuilt lazily on the next raycast).
    void setMesh(const bromesh::MeshData& mesh);
    void setMesh(bromesh::MeshData&& mesh);
    /// Draw `geometry`, which other nodes may draw too (SharedGeometry): no
    /// copy, its tangents, bounds and GPU buffers made once for all of them.
    /// setMesh replaces it with a mesh of the node's own.
    void setGeometry(std::shared_ptr<const SharedGeometry> geometry);
    const std::shared_ptr<const SharedGeometry>& geometry() const { return geometry_; }
    const bromesh::MeshData& mesh() const { return geometry_ ? geometry_->mesh : mesh_; }

    /// Local-space AABB of the current mesh. Cached; updated in setMesh.
    /// Returns an empty box for empty meshes, or the explicit bounds when an
    /// external GPU vertex buffer is bound.
    const bromath::AABB3& localBounds() const { return externalBounds_ ? *externalBounds_ : bounds_; }

    /// Bind a GPU ComputeBuffer (KernelBuffer) of 64-byte PackedVertex records
    /// ([pos.xyz, normal.xyz, uv.xy, color.rgba, tangent.xyzw], 16 floats/vertex)
    /// directly as the node's live vertex buffer (zero CPU readback / upload).
    /// Pass nullptr to revert to the static MeshData vertex buffer.
    /// `anew`: the surface is made over again each frame (polygonised from a
    /// field), so vertex i is not the one it was last frame: temporal
    /// antialiasing then takes its motion from the node and its vertex hook
    /// alone, not from the buffer as it was.
    void setExternalVertexBuffer(std::shared_ptr<render::ComputeBuffer> buffer,
                                 std::optional<bromath::AABB3> bounds = std::nullopt, bool anew = false);
    bool externalVerticesAnew() const { return externalAnew_; }
    const std::shared_ptr<render::ComputeBuffer>& externalVertexBuffer() const { return externalVertices_; }

    /// Lazily-built, cached BVH over the current mesh. Built on first call
    /// after setMesh and reused until the next setMesh. Used by scene.raycast
    /// to avoid O(N) ray-triangle tests on dense meshes (terrain chunks etc.).
    const bromesh::MeshBVH& bvh() const;

    /// The mesh, its local bounds and its BVH as the node stands now: a
    /// skinned node's as its palette poses it (made on the CPU when first
    /// asked for, and kept until the pose changes), any other's as they are.
    /// What bro.eye measures; the frame itself culls by nodeWorldBounds.
    virtual const bromesh::MeshData& posedMesh() const { return mesh(); }
    virtual bromath::AABB3 posedBounds() const { return localBounds(); }
    virtual const bromesh::MeshBVH& posedBvh() const { return bvh(); }
    /// Moves when a skinned node's pose changes.
    virtual uint64_t poseGeneration() const { return 0; }

    // --- Discrete LOD chain (Godot mesh-LOD analog) ---
    // A non-empty chain REPLACES the base mesh for rendering: each frame the
    // level whose maxDist first exceeds the camera distance draws (levels are
    // kept sorted by maxDist ascending; beyond the last maxDist the coarsest
    // level keeps drawing — pair with setVisibilityRange to cull entirely).
    // Distance is measured to the node's world origin, selected once per
    // frame by SceneGraph::updateVisibilityGates(), and shared by EVERY pass
    // — color and shadow draw the same selected level, so a caster can never
    // shadow with a different silhouette than it renders with.
    //
    // The base mesh (setMesh) stays the raycast/BVH source — set it to the
    // highest-detail level if the node must be pickable. Culling bounds are
    // the union of all levels (+ base mesh), so a level switch never pops.
    // A level is a mesh of the node's own or shared geometry (no copy, one
    // GPU copy for every node drawing it). A SkinnedMeshNode's levels are
    // skinned geometry (SharedGeometry::skin), each level's own skin over
    // the same bones; per-instance LOD for InstancedMeshNode is out of scope.

    struct LodLevel {
        bromesh::MeshData mesh;
        std::shared_ptr<const SharedGeometry> geometry;   // when set, drawn instead of `mesh`
        float maxDist = 0.0f;   // level draws while cameraDist < maxDist
    };

    /// Install (or, with an empty vector, clear) the LOD chain. Copies are
    /// taken by move; tangents are auto-generated per level like setMesh.
    void setLodMeshes(std::vector<LodLevel> levels);

    bool hasLodChain() const { return !lods_.empty(); }
    int lodCount() const { return static_cast<int>(lods_.size()); }

    /// Currently selected chain index (0 when the chain is empty).
    int selectedLod() const { return lodSelected_; }

    /// Per-frame selection from camera distance (SceneGraph's distance
    /// pass). Bumps the change generation on a switch so shadow pages
    /// holding the old level's silhouette are redrawn.
    void selectLodByDistance(float d);

    /// Active mesh: returns the selected LOD level's mesh if a LOD chain is
    /// present and non-empty, otherwise returns base mesh().
    const bromesh::MeshData& currentMesh() const {
        if (!lods_.empty() && lodSelected_ >= 0 && static_cast<size_t>(lodSelected_) < lods_.size()) {
            const LodEntry& e = lods_[static_cast<size_t>(lodSelected_)];
            const auto& lodMesh = e.geometry ? e.geometry->mesh : e.mesh;
            if (!lodMesh.empty()) return lodMesh;
        }
        return mesh();
    }

    /// The shared geometry currentMesh() is, or null when it is a mesh of the node's own.
    const SharedGeometry* currentGeometry() const { return currentGeometryRef().get(); }
    /// The same, held: the GPU copy lives while some node holds it.
    const std::shared_ptr<const SharedGeometry>& currentGeometryRef() const {
        static const std::shared_ptr<const SharedGeometry> none;
        if (!lods_.empty() && lodSelected_ >= 0 && static_cast<size_t>(lodSelected_) < lods_.size()) {
            const LodEntry& e = lods_[static_cast<size_t>(lodSelected_)];
            if (e.geometry && !e.geometry->mesh.empty()) return e.geometry;
            if (!e.mesh.empty()) return none;
        }
        return geometry_;
    }

    /// True when the node has geometry to draw: a non-empty base mesh or a LOD
    /// chain. Pass gathers use this instead of mesh().empty() so chain-only
    /// nodes aren't skipped.
    bool hasDrawableMesh() const { return !mesh().empty() || !lods_.empty(); }

    // --- Material ---

    void setColor(float r, float g, float b, float a = 1.0f) {
        if (a != color_[3] && alphaCutoff_ > 0.0f) bumpChangeGeneration();   // a cutout caster's cut
        color_[0] = r; color_[1] = g; color_[2] = b; color_[3] = a;
        emissiveColor_[0] = r; emissiveColor_[1] = g; emissiveColor_[2] = b;
    }
    const float* color() const { return color_; }

    /// Whether the current mesh (base or selected LOD level) has per-vertex colors.
    bool hasVertexColors() const { return hasVertexColors_; }

    /// Whether the per-vertex color stream tints the albedo. Tri-state:
    /// -1 (default) auto — the color buffer replaces the albedo iff the mesh
    /// has one, the historical behavior. 0 forces it off. 1 forces it on as a
    /// true tint: albedo = node colour × vertex colour, so a mesh can carry
    /// baked shading in its color buffer and still be recoloured by
    /// `node.color` at runtime. Forcing it off
    /// lets a mesh carry a color buffer purely for the wind-bend channel
    /// (vertex color R, read independently by the wind VS) without the
    /// remaining channels washing the albedo — so foliage sways from wind
    /// yet keeps its flat/material/textured colour instead of tinting red.
    void setVertexColorTint(bool b) { vertexColorTint_ = b ? 1 : 0; }
    bool vertexColorTintEnabled() const {
        const bool avail = hasVertexColors_ || (externalVertices_ != nullptr);
        return (vertexColorTint_ < 0) ? hasVertexColors_
                                      : (vertexColorTint_ != 0 && avail);
    }
    /// Shader mode: 0 no vertex colour, 1 replace the albedo, 2 multiply it.
    int vertexColorMode() const {
        if (!vertexColorTintEnabled()) return 0;
        return vertexColorTint_ > 0 ? 2 : 1;
    }

    /// RGBA8 baseColor texture (tightly packed, top-left origin). Pass
    /// width=0 / height=0 / data=nullptr to clear. Takes a copy; the caller's
    /// buffer can be freed immediately after.
    void setBaseColorTexture(int width, int height, const uint8_t* rgba);
    void clearBaseColorTexture();
    /// True when the base colour samples a texture: owned pixels or a linked
    /// scene (setExternalSceneProvider).
    bool hasBaseColorTexture() const {
        return externalSceneProvider_ != nullptr || !baseColorTex_.empty();
    }
    const NodeTexture& baseColorTexture() const { return baseColorTex_; }

    /// Live-linked external baseColor: another scene's rendered output
    /// (scene-as-texture). The provider is asked at draw time every frame
    /// and returns the source graph, or null once it is gone, in which case
    /// the mesh draws its plain base colour. Per-draw resolution is what
    /// makes the link live: the source's output image is recreated on
    /// resize and render-scale changes and the new one is picked up on the
    /// next frame with no re-wiring. Mutually exclusive with owned pixels —
    /// setting either clears the other.
    using ExternalSceneProvider = std::function<SceneGraph*()>;
    void setExternalSceneProvider(ExternalSceneProvider provider) {
        externalSceneProvider_ = std::move(provider);
        if (externalSceneProvider_) baseColorTex_.clear();
    }
    bool hasExternalBaseColorTexture() const { return externalSceneProvider_ != nullptr; }
    SceneGraph* externalSceneGraph() const {
        return externalSceneProvider_ ? externalSceneProvider_() : nullptr;
    }

    /// Tangent-space normal map (RGBA8, .xyz sampled).
    void setNormalTexture(int width, int height, const uint8_t* rgba);
    void clearNormalTexture();
    bool hasNormalTexture() const { return !normalTex_.empty(); }
    const NodeTexture& normalTexture() const { return normalTex_; }

    /// Metallic-roughness texture (glTF packing: G = roughness, B = metallic).
    /// R and A are unused. Scalar metallic/roughness multiply with the sample.
    void setMetallicRoughnessTexture(int width, int height, const uint8_t* rgba);
    void clearMetallicRoughnessTexture();
    bool hasMetallicRoughnessTexture() const { return !mrTex_.empty(); }
    const NodeTexture& metallicRoughnessTexture() const { return mrTex_; }

    /// Ambient-occlusion map (R channel used). Modulates ambient/IBL only.
    void setOcclusionTexture(int width, int height, const uint8_t* rgba);
    void clearOcclusionTexture();
    bool hasOcclusionTexture() const { return !aoTex_.empty(); }
    const NodeTexture& occlusionTexture() const { return aoTex_; }

    /// Emissive map (RGB). Multiplied by the scalar `emissive` and the
    /// `emissiveColor` tint — set intensity=1 and color to the glTF
    /// emissiveFactor to match glTF's `emissiveTexture * emissiveFactor`.
    void setEmissiveTexture(int width, int height, const uint8_t* rgba);
    void clearEmissiveTexture();
    bool hasEmissiveTexture() const { return !emissiveTex_.empty(); }
    const NodeTexture& emissiveTexture() const { return emissiveTex_; }

    void setEmissive(float e) { emissive_ = e; }
    float emissive() const { return emissive_; }

    /// Unlit mode: skip lighting (no light loop, no ambient, no PBR BRDF).
    /// Output is the base colour as is, no emissive (fog/nearClip still apply).
    /// Used for overlay meshes that shouldn't receive scene lighting — e.g.
    /// editor gizmo handles — so their appearance is independent of the
    /// lighting rig the app has set up.
    void setUnlit(bool u) { unlit_ = u; }
    bool unlit() const { return unlit_; }

    /// The unlit flag as the renderer applies it: a custom shader suppresses
    /// unlit (its early-return would skip the fragment hook, and unlit
    /// meshes draw post-tonemap where the hook's PBR inputs don't exist).
    /// Every pass — color routing, uUnlit upload, shadow caster gather —
    /// keys off this so they can never disagree.
    bool effectiveUnlit() const { return unlit_ && !customShader_; }

    // --- PBR material ---
    // baseColor is the existing color_[4] (RGB used as linear albedo, A as
    // mesh transparency). metallic/roughness follow the glTF convention:
    //   metallic 0 = dielectric (plastic/wood/skin), 1 = metal.
    //   roughness 0 = mirror, 1 = fully diffuse.
    // emissiveColor is a separate linear-RGB tint multiplied by the scalar
    // `emissive` intensity; set both to get self-lit surfaces.

    void setMetallic(float m) { metallic_ = m; }
    float metallic() const { return metallic_; }

    void setRoughness(float r) { roughness_ = r; }
    float roughness() const { return roughness_; }

    void setEmissiveColor(float r, float g, float b) {
        emissiveColor_[0] = r; emissiveColor_[1] = g; emissiveColor_[2] = b;
    }
    const float* emissiveColor() const { return emissiveColor_; }

    /// Polygon offset (forwarded to glPolygonOffset before drawing this mesh).
    /// Negative `units` pulls the surface forward in the depth buffer, useful
    /// for layering co-located meshes (e.g. high-detail LOD meshes that should
    /// always win the depth test against lower-detail backdrops).
    /// Set both to 0 to disable.
    void setDepthBias(float factor, float units) {
        depthBiasFactor_ = factor;
        depthBiasUnits_ = units;
    }
    float depthBiasFactor() const { return depthBiasFactor_; }
    float depthBiasUnits() const { return depthBiasUnits_; }

    /// Near clip distance — fragments closer than this are discarded.
    /// Used to hide coarse LOD terrain where finer LODs are loaded.
    void setNearClipDist(float d) { nearClipDist_ = d; }
    /// Whether it is seen through where it stands in the view kept clear
    /// (scene.setClearView).
    void setClears(bool c) { clears_ = c; }
    bool clears() const { return clears_; }
    float nearClipDist() const { return nearClipDist_; }
    /// Drawn out to fadeOutDist and dithered out by 1.35x it, with the
    /// dither a voxeldag region's minDist dithers in with (0: no fade; a
    /// nearClipDist takes precedence).
    void setFadeOutDist(float d) { fadeOutDist_ = d > 0.0f ? d : 0.0f; }
    float fadeOutDist() const { return fadeOutDist_; }
    /// Dithered in over [fadeInDist, 1.35x it] with the same dither, so a
    /// mesh with fadeOutDist d and one with fadeInDist d share every pixel
    /// of the band: one level of detail hands over to the next with neither
    /// a gap nor an overlap (0: none). Both fades are kept to whole metres
    /// below 4096 when both are set.
    void setFadeInDist(float d) { fadeInDist_ = d > 0.0f ? d : 0.0f; }
    float fadeInDist() const { return fadeInDist_; }

    /// Whether this mesh writes into the shadow pages. Default true. Set false
    /// for meshes that should illuminate with shadows but not cast their own
    /// (billboards, transparent geometry, debug markers).
    void setCastsShadow(bool b) { castsShadow_ = b; }
    bool castsShadow() const { return castsShadow_; }
    /// Casts its shadow and draws nothing else: a shadow proxy for what
    /// draws itself another way (an impostor, a raymarched volume).
    void setShadowOnly(bool b) { shadowOnly_ = b; }
    bool shadowOnly() const { return shadowOnly_; }
    /// Which part of its sun shadow it casts (ShadowRange): All, Near (the
    /// swaying map alone: its coming and going redraws no cached page) or
    /// Far (the cached pages past the sway level alone).
    void setShadowRange(ShadowRange r) { shadowRange_ = r; }
    ShadowRange shadowRange() const { return shadowRange_; }
    /// Whether rays (bounce light, reflections, scene raycasts on the GPU) meet it: All; None, for a
    /// fine mesh another stands in for; or Only, for that stand-in, which no camera draws.
    enum class Rays : uint8_t { All, None, Only };
    void setRays(Rays r) { rays_ = r; }
    Rays rays() const { return rays_; }

    /// Whether reflection probes take it in (default true). A probe keeps
    /// what it was shown: what moves on is left out, or its reflection stays.
    void setProbed(bool b) { probed_ = b; }
    bool probed() const { return probed_; }

    /// Whether light contributions to this mesh are shadow-attenuated. Default
    /// true. Set false for geometry that should stay fully lit regardless of
    /// occluders (self-lit props, UI billboards in the 3D world).
    void setFleeting(bool b) { fleeting_ = b; }
    /// Blended, and somewhere else each frame (rain, spray): under temporal
    /// antialiasing it is drawn over the gathered frame, which would average
    /// it away.
    bool fleeting() const { return fleeting_; }
    /// Blended, and its look changing faster than it moves (running water,
    /// a flame): temporal antialiasing gathers it over two or three renders,
    /// where a dozen would smear it.
    void setRestless(bool b) { restless_ = b; }
    bool restless() const { return restless_; }
    /// Lit as flesh: where its surface's subsurface says (a hook's, or the
    /// node's), light comes on past the terminator reddened, as through skin,
    /// and through what is thin when lit from behind (an ear against the sun).
    void setFlesh(bool b) { flesh_ = b; }
    bool flesh() const { return flesh_; }
    /// Whether a drawn scene's brush (DrawnLook::brush) lays its colours in
    /// strokes, as it does unless told not to: a face is finer than a stroke.
    void setBrushed(bool b) { brushed_ = b; }
    bool brushed() const { return brushed_; }

    void setReceivesShadow(bool b) { receivesShadow_ = b; }
    bool receivesShadow() const { return receivesShadow_; }

    /// Disable backface culling for this mesh (leaves, paper, fabric — anything
    /// alpha-cut where you want to see both sides). Defaults to false.
    void setTwoSided(bool b) { twoSided_ = b; }
    bool twoSided() const { return twoSided_; }

    /// Front-face culling (VK_CULL_MODE_FRONT_BIT) for inverted-hull outlines
    /// (e.g. VRM MToon outlines). Ignored when twoSided is true.
    void setFrontCull(bool b) { frontCull_ = b; }
    bool frontCull() const { return frontCull_; }

    /// A volume (scene.createVolume): not a surface but a medium over the
    /// whole view, its custom module's `volume` marching each pixel's ray up
    /// to the opaque depth (draw/volume_main.bk). Its mesh is never drawn; it
    /// casts no shadow and is never culled.
    void setVolume(bool b) {
        volume_ = b;
        if (b) castsShadow_ = false;
    }
    bool isVolume() const { return volume_; }

    /// Subsurface / wrap-lighting amount [0,1]. When > 0 AND twoSided is on,
    /// the shader adds a cheap leaf-translucency term that lights the back
    /// of the surface relative to the dominant directional light.
    void setSubsurface(float s) { subsurface_ = s; }
    float subsurface() const { return subsurface_; }

    /// A coat of hair over a skinned mesh: within `maxDist` m of the camera,
    /// at its finest level of detail, the mesh is drawn again `shells` times,
    /// each a little farther out (to `length` m), cut to the hairs (`density`
    /// a metre each way, over its uv in metres) that reach it (mesh.bk's
    /// coats), gathered, where it is long, into locks `clump` m across (0:
    /// none). The shells cast no shadow and are not in the ray world.
    struct Coat {
        float length = 0.0f;
        int shells = 0;
        float density = 300.0f;
        float maxDist = 12.0f;
        float clump = 0.0f;
    };
    void setCoat(const Coat& c) { coat_ = c; }
    const Coat& coat() const { return coat_; }
    bool hasCoat() const { return coat_.length > 0.0f && coat_.shells > 0; }

    /// Alpha cutoff threshold. 0 (default) disables. When >0, fragments with
    /// baseAlpha (texture.a * uColor.a, or vColor.a) below this threshold
    /// are discarded — for cut-out leaves/petals using straight-alpha textures.
    /// A caster casts its cut (its texture's alpha times its vertex alpha,
    /// not a fragment hook's), so a change redraws its shadow pages when
    /// that alpha can fall below 1; an opaque one casts the same either way.
    void setAlphaCutoff(float c) {
        if (c != alphaCutoff_ && (hasBaseColorTexture() || hasVertexColors() || color_[3] < 1.0f))
            bumpChangeGeneration();
        alphaCutoff_ = c;
    }
    float alphaCutoff() const { return alphaCutoff_; }

    /// Alpha to coverage: under MSAA the surface's alpha (its texture's, or
    /// a fragment hook's `alpha`) is the share of a pixel's samples it
    /// covers, in place of the cutoff's all-or-nothing test, so what is
    /// partly there resolves as a blend with what is behind it, as a
    /// sub-pixel leaf does. Its shadow still cuts at alphaCutoff.
    void setAlphaToCoverage(bool on) { alphaToCoverage_ = on; }
    bool alphaToCoverage() const { return alphaToCoverage_; }

    /// Wind sway opt-in [0,1]. The mesh VS multiplies the per-vertex bend
    /// (sourced from vertex color R, 0..1) by this scalar before applying
    /// the global wind delta. Defaults to 0 (no sway) so terrain and other
    /// vertex-coloured meshes don't ripple. Flora meshes set this to 1.
    void setWindMask(float m) { windMask_ = m; }
    float windMask() const { return windMask_; }
    /// A mesh carrying MeshData::vegetation bends in the scene's wind field
    /// (docs/vegetation-api.js "Vegetation records"); this is its tallest record's
    /// height (node space), how far the sway can reach.
    float vegetationHeight() const { return vegetationHeight_; }

    // --- Shade map ---
    // A per-cell scalar sampled after lighting (see shade_map.h). Set by a
    // TileWorld on the nodes it owns; the provider resolves the texture and
    // the grid mapping per draw (the lighting set's shade-map binding).
    void setShadeMap(ShadeMapProvider p) { shadeMap_ = std::move(p); }
    void clearShadeMap() { shadeMap_ = nullptr; }
    const ShadeMapProvider* shadeMap() const {
        return shadeMap_ ? &shadeMap_ : nullptr;
    }

    // --- Custom shader ---
    // See custom_shader.h for the shared state struct (same surface exists
    // on InstancedMeshNode). Works on static AND skinned meshes — the
    // renderer picks the SKINNED program variant for a ready skin.

    /// Install a brokernel hook module (scene_vk_kernel_hook.h). Replaces any
    /// previous shader; uniform values reset. Bumps the change generation: a
    /// vertex hook changes the shadow silhouette, and clearing one must
    /// invalidate tiles that still hold the displaced depth.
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

    /// Set (or update) a numeric user-uniform value on this node. No-op
    /// without a custom shader installed. Its shadow pages are redrawn only
    /// when the value changed and fn vertex, which places the shadow, reads
    /// it: a fragment-only uniform changes no silhouette. (An edit in place,
    /// editGeneration(): the node stays in the cached depth.)
    void setCustomShaderUniform(const std::string& name, int comps,
                                const float* vals) {
        if (customShader_ && customShader_->setUniform(name, comps, vals) && customShader_->hasVertexPos &&
            customShader_->vertexReads(name)) {
            bumpEditGeneration();
        }
    }

    /// Bind a GPU buffer to a `buffer` declaration of the custom shader (null
    /// unbinds). Bumps the edit generation: a vertex chunk reading it may
    /// change the shadow silhouette, so binding again after rewriting the
    /// buffer redraws the cached shadow pages its bounds touch, the node
    /// still in them.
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

    // --- Custom-shader sampler uniforms ---
    // Single-channel float (R32F) textures a user fragment/vertex chunk can
    // sample, e.g. a terrain heightfield raymarched by a sky-dome shader.
    //
    // A node binds at most kMaxUserTextures of them: the custom-shader
    // descriptor set's sampler bindings (scene/vulkan/draw/scene_vk_custom_shader.h),
    // sized so the mesh pipeline stays inside the 16 samplers per stage
    // Apple GPUs allow alongside the material and lighting sets.
    static constexpr int kMaxUserTextures = 8;
    static int maxUserTextures() { return kMaxUserTextures; }

    /// One user sampler slot. `data` is the slot's full CPU image (kept so
    /// the renderer can always rebuild its GPU copy); `generation` moves on
    /// every reallocation or full write, and the queued sub-rect / slice
    /// writes are the partial updates since, which the renderer applies to
    /// the GPU copy it already holds and then drains.
    struct UserTexture {
        /// A staged sub-rectangle write. Also already applied to `data`.
        struct SubUpdate {
            std::vector<float> data;
            int x = 0, y = 0, w = 0, h = 0;
        };

        std::string name;            // carries the `u_` prefix
        std::vector<float> data;     // full image: w x h x channels (x layers)
        int w = 0;
        int h = 0;
        int channels = 1;
        uint64_t generation = 0;     // see nextResourceGeneration()
        // Generate a mip chain and use trilinear minification. Off by default:
        // a heightfield raymarcher wants the level-0 samples it staged, and
        // the chain costs both memory and a per-upload generate pass.
        bool mipmap = false;
        // Repeat instead of clamp-to-edge. Off by default: a slot is usually
        // a window onto the world with no meaning outside its extent, where
        // repeating would wrap the far edge into view. A slot that is a
        // TILE — one periodic patch sampled at arbitrary coordinates — needs
        // the opposite, and cannot get it from a fract() in the shader: that
        // leaves a texel-wide seam at the wrap which every mip level widens.
        bool repeat = false;
        // Repeat in S but CLAMP in T. An equirectangular chart is periodic in
        // longitude and emphatically not in latitude: wrapping T blends the
        // north pole row into the south pole row across the half texel past
        // v = 0, which puts the wrong hemisphere's elevation within a few km of
        // each pole. Clamping there is not an approximation — the pole rows are
        // single-valued, so the clamped value is the correct one.
        bool clampT = false;
        // Array slots (setCustomShaderTextureArray): > 0 makes the slot a 2D
        // array of `layers` slices, each w x h, bound to a sampler2DArray.
        // One binding however many slices.
        int layers = 0;
        // With `layers`: the slices are the z of a 3D texture, bound to a
        // sampler3D and filtered across them by the hardware, instead of
        // the slices of an array. No mip chain.
        bool volume = false;
        // A staged whole-slice write. Also already applied to `data`, whose
        // slices not yet written read as zero.
        struct SliceUpdate {
            int layer = 0;
            std::vector<float> data;
        };
        std::vector<SliceUpdate> sliceUpdates;
        std::vector<SubUpdate> subUpdates;
        // A slot filled on the GPU (setCustomShaderTextureBuffer): its texels
        // are this buffer's, copied into the image every frame the node
        // draws, so it follows what kernels write there; `data` stays empty.
        // A buffer whose writer marks the layers it rewrites
        // (ComputeBuffer::markLayers, as a tile cache's layer pools are)
        // has only those layers copied.
        std::shared_ptr<render::ComputeBuffer> source;
        // A slot given its whole picture as bytes
        // (setCustomShaderTextureBytes), shared by every slot given the same;
        // `data` stays empty, and a sub-rect written to it takes it out of
        // the sharing.
        std::shared_ptr<const SharedTexels> texels;
        // How a buffer slot's channels are stored: 32-bit floats, normalized
        // 8- or 16-bit unsigned integers, or half floats. The shader reads
        // floats whichever it is.
        enum class Encoding { Float32, Unorm8, Unorm16, Float16 };
        Encoding encoding = Encoding::Float32;
        // A buffer array slot's parts packed atlas x atlas a layer: the
        // buffer's `layers` parts of w x h, part i in layer i / atlas^2 at
        // cell i % atlas^2 (row-major), so a buffer of more parts than a GPU
        // has array layers still binds. The image is w * atlas x h * atlas.
        int atlas = 1;
    };
    /// Bytes of one channel of `e`.
    static int encodingBytes(UserTexture::Encoding e) {
        return e == UserTexture::Encoding::Float32 ? 4 : e == UserTexture::Encoding::Unorm8 ? 1 : 2;
    }

    /// Stage a float texture for the named user sampler.
    /// `data` must hold width*height*channels floats; pass data=nullptr (or a zero
    /// extent) to release the slot. `mipmap` opts the slot into a generated
    /// mip chain with trilinear minification, which is what a
    /// shader sampling textureLod() at a FRACTIONAL level needs — without it
    /// there is no second level to blend toward.
    /// Returns false only when a NEW name would exceed maxUserTextures() —
    /// existing names always succeed. The renderer uploads it before the
    /// next draw.
    bool setCustomShaderTexture(const std::string& name, int width, int height,
                                const float* data, bool mipmap = false,
                                bool repeat = false, bool clampT = false,
                                int channels = 1);

    /// Stage a sub-rectangle write into an EXISTING slot, avoiding the
    /// reallocation (and mip-chain rebuild from scratch) a full re-upload
    /// costs. `data` must hold width*height floats laid out row-major for the
    /// sub-rect alone. Returns false — logging, never writing partially or
    /// out of bounds — when the slot is unknown, has no dimensions yet, or
    /// the rect falls outside them.
    bool updateCustomShaderTexture(const std::string& name, int x, int y,
                                   int width, int height, const float* data);
    /// Stage (or, with a zero extent or layers <= 0, release) an ARRAY
    /// sampler slot: `layers` slices of width x height x channels floats,
    /// read in the shader hook through a texture array of the same name. Allocation
    /// alone — the slices start as zeros; fill them with
    /// setCustomShaderTextureArrayLayer. Calling this again with the same
    /// shape keeps the GPU storage and every slice already written; a new shape
    /// reallocates and zeroes. `repeat` repeats in S, and in T too unless
    /// `clampT`. A mipmapped slot regenerates the chain of each written slice.
    /// `volume`: the slices are the z of a 3D texture read through a
    /// sampler3D (`repeat` in z too, and its mips halve z too). Same budget rule as
    /// setCustomShaderTexture: false only when a NEW name would exceed
    /// maxUserTextures().
    bool setCustomShaderTextureArray(const std::string& name, int width,
                                     int height, int layers, int channels,
                                     bool mipmap = false, bool repeat = false,
                                     bool clampT = false, bool volume = false);

    /// How an existing data slot (setCustomShaderTexture / ...Array) keeps
    /// its texels on the GPU: the floats staged are converted to `encoding`
    /// at upload (clamped to 0..1 for the unorm ones), a quarter or half the
    /// bytes a fetch reads. Set after the slot is made (a new shape resets it
    /// to Float32). False, logged, for an unknown slot or a buffer slot.
    bool setCustomShaderTextureEncoding(const std::string& name, UserTexture::Encoding encoding);

    /// Stage one whole slice of an existing array slot: width*height*channels
    /// floats at the slot's shape. Refused (false, logged) for an unknown or
    /// non-array slot or a layer out of range.
    bool setCustomShaderTextureArrayLayer(const std::string& name, int layer,
                                          const float* data);

    /// Bind a GPU buffer as the named slot's texels: width x height (x
    /// layers, read through a sampler2DArray, when layers > 0) of `channels`
    /// floats a texel, row-major, slice after slice, from the buffer's start.
    /// The renderer copies the buffer into the slot's image every frame the
    /// node draws, after the frame's kernel work, so the shader samples what
    /// was last written there with hardware filtering and the slot's
    /// addressing (`repeat` in both directions). A null buffer or zero extent
    /// releases the slot. False when a new name would exceed
    /// maxUserTextures(), `channels` is not 1, 2 or 4, or the buffer is
    /// smaller than the texels. `volume`: the layers are a 3D texture's z,
    /// read through a sampler3D. `encoding`: how each channel is stored
    /// (UserTexture::Encoding). `atlas` > 1 packs atlas x atlas of the
    /// layers into each layer of the image (UserTexture::atlas; not with
    /// `volume`). `mipmap`: the copy is followed by its mip chain, sampled
    /// trilinearly (not with an atlas). Slots given the same
    /// buffer the same way, of one node or of many, read one image.
    bool setCustomShaderTextureBuffer(const std::string& name, int width, int height, int layers,
                                      int channels, std::shared_ptr<render::ComputeBuffer> source,
                                      bool repeat, bool volume = false,
                                      UserTexture::Encoding encoding = UserTexture::Encoding::Float32,
                                      int atlas = 1, bool mipmap = false);

    /// Give the named slot its whole picture as bytes (Encoding::Unorm8),
    /// those and their GPU image shared with every slot given the same
    /// (shareTexels). False when a new name would exceed maxUserTextures().
    bool setCustomShaderTextureBytes(const std::string& name, std::shared_ptr<const SharedTexels> texels);

    /// Release the named slot; the name no longer counts against the budget.
    void clearCustomShaderTexture(const std::string& name);

    static bool setUserTexture(std::vector<UserTexture>& slots, const std::string& name, int width,
                               int height, const float* data, bool mipmap, bool repeat, bool clampT,
                               int channels, bool& changed);
    static bool updateUserTexture(std::vector<UserTexture>& slots, const std::string& name, int x,
                                  int y, int width, int height, const float* data, bool& changed);
    static bool setUserTextureArray(std::vector<UserTexture>& slots, const std::string& name,
                                    int width, int height, int layers, int channels, bool mipmap,
                                    bool repeat, bool clampT, bool volume, bool& changed);
    static bool setUserTextureArrayLayer(std::vector<UserTexture>& slots, const std::string& name,
                                         int layer, const float* data, bool& changed);
    static bool setUserTextureEncoding(std::vector<UserTexture>& slots, const std::string& name,
                                       UserTexture::Encoding encoding, bool& changed);
    static bool setUserTextureBytes(std::vector<UserTexture>& slots, const std::string& name,
                                    std::shared_ptr<const SharedTexels> texels, bool& changed);
    static bool setUserTextureBuffer(std::vector<UserTexture>& slots, const std::string& name,
                                     int width, int height, int layers, int channels,
                                     std::shared_ptr<render::ComputeBuffer> source, bool repeat,
                                     bool volume, UserTexture::Encoding encoding, int atlas,
                                     bool mipmap, bool& changed);
    const std::vector<UserTexture>& customShaderTextures() const {
        return userTextures_;
    }
    std::vector<UserTexture>& customShaderTextures() {
        return userTextures_;
    }

    // --- Culling margin ---
    // Extra world-space padding (in units) added to this node's frustum- and
    // shadow-culling bounds. A custom vertex shader that displaces geometry
    // beyond the mesh's AABB can otherwise be culled while still visible —
    // set this to the maximum displacement (Godot's extra_cull_margin has
    // the same contract). 0 by default.
    void setCullMargin(float m) { cullMargin_ = m < 0.0f ? 0.0f : m; }
    float cullMargin() const { return cullMargin_; }

    // --- Renderer hooks ---

    /// Moves whenever the drawable geometry changes (setMesh, setLodMeshes);
    /// the renderer re-uploads vertex/index buffers when it does.
    uint64_t geometryGeneration() const { return geometryGeneration_; }

private:
    // Recompute bounds_ from the base mesh + every LOD level (union), so
    // culling stays valid across level switches.
    void recomputeBounds();

    bromesh::MeshData mesh_;
    std::shared_ptr<const SharedGeometry> geometry_;   // set: drawn in place of mesh_
    uint64_t geometryGeneration_ = nextResourceGeneration();

    // Cached bounds + BVH. Both are invalidated (bvhDirty_ = true, bounds_
    // recomputed) on every setMesh call. The BVH covers the BASE mesh only;
    // bounds_ additionally unions the LOD chain.
    bromath::AABB3 bounds_;
    mutable bromesh::MeshBVH bvh_;
    mutable bool bvhDirty_ = true;

    // LOD chain (sorted by maxDist ascending). The renderer keeps one GPU
    // copy per level, all under geometryGeneration_.
    struct LodEntry {
        bromesh::MeshData mesh;
        std::shared_ptr<const SharedGeometry> geometry;
        float maxDist = 0.0f;
        bool hasColors = false;
    };
    std::vector<LodEntry> lods_;
    int lodSelected_ = 0;

    // Material textures and the linked-scene base colour (setExternalSceneProvider).
    NodeTexture baseColorTex_;
    NodeTexture normalTex_;
    NodeTexture mrTex_;
    NodeTexture aoTex_;
    NodeTexture emissiveTex_;
    ExternalSceneProvider externalSceneProvider_;

    // Material
    bool hasVertexColors_ = false;
    // Albedo vertex-color tint: -1 auto (tint iff color buffer present),
    // 0 forced off, 1 forced on. See setVertexColorTint.
    int  vertexColorTint_ = -1;
    float color_[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    float emissive_ = 0.0f;
    float emissiveColor_[3] = {1.0f, 1.0f, 1.0f};
    float metallic_ = 0.0f;
    float roughness_ = 0.7f;
    bool  unlit_ = false;

    // Polygon offset (per-mesh depth bias for layered LOD meshes)
    float depthBiasFactor_ = 0.0f;
    float depthBiasUnits_ = 0.0f;

    // Near clip distance — discard fragments closer than this (for LOD overlap)
    float nearClipDist_ = 0.0f;
    bool clears_ = true;
    float fadeOutDist_ = 0.0f;
    float fadeInDist_ = 0.0f;

    bool castsShadow_ = true;
    bool shadowOnly_ = false;
    bool probed_ = true;       // setProbed
    ShadowRange shadowRange_ = ShadowRange::All;
    Rays rays_ = Rays::All;
    bool alphaToCoverage_ = false;
    bool receivesShadow_ = true;
    bool fleeting_ = false;
    bool restless_ = false;
    bool flesh_ = false;
    bool brushed_ = true;
    bool twoSided_ = false;
    bool frontCull_ = false;
    bool volume_ = false;
    float subsurface_ = 0.0f;
    Coat coat_;
    float alphaCutoff_ = 0.0f;
    float windMask_ = 0.0f;
    float vegetationHeight_ = 0.0f;

    DrawMode drawMode_ = DrawMode::Triangles;
    float lineWidth_ = 1.0f;

    // Custom shader chunks + user-uniform values (null = default pipeline).
    // Heap-allocated so the common shaderless mesh pays one pointer.
    std::unique_ptr<CustomShaderState> customShader_;
    // User sampler slots (see setCustomShaderTexture). Deliberately NOT part
    // of CustomShaderState: setShader() replaces that state wholesale, and the
    // textures outlive a shader swap.
    std::vector<UserTexture> userTextures_;
    std::vector<CustomShaderBuffer> userBuffers_;
    bool hookStill_ = false;   // setHookStill
    float cullMargin_ = 0.0f;
    ShadeMapProvider shadeMap_;
    std::shared_ptr<render::ComputeBuffer> externalVertices_;
    std::optional<bromath::AABB3> externalBounds_;
    bool externalAnew_ = false;
};

} // namespace bro::scene
