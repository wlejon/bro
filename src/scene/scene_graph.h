#pragma once

#include "scene/graph_liveness.h"
#include "gfx/gpu.h"
#include "scene/nodes/shared_geometry.h"
#include "scene/scene_node.h"
#include "scene/scene_renderer.h"
#include "scene/scene_stillness.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

namespace bro::canvas { class CanvasScene; }
namespace bro::render { class SurfaceRenderer; }
namespace brogameagent { class World; }
namespace htmlayout::css { struct Stylesheet; }

namespace bro::scene {

// The node types the factory hands out and the graph keeps by pointer; their
// headers are included where a node is used, so a change to one does not
// rebuild every user of the graph.
class CameraNode;
class ShapeNode;
class SpriteNode;
class MeshNode;
class SkinnedMeshNode;
class InstancedMeshNode;
class GaussianSplatNode;
class HtmlNode;
class LightNode;
class ParticleNode;
class Particles3DNode;
class DecalNode;
class ReflectionProbeNode;
class VoxelWorldNode;
class AgentBinding;
class AIWorldTicker;
class Tween;
class ClipPlayer;

/// Per-canvas scene graph. Owns all nodes and manages update/render traversal.
/// Rendering lives in the SceneRenderer this graph owns; the render-config
/// API below forwards to it.
class SceneGraph {
public:
    SceneGraph();
    ~SceneGraph();

    /// The root node. All scene content is added as children of the root.
    SceneNode* root() { return root_.get(); }

    // --- Node factory (scene graph owns all nodes) ---

    SceneNode* createNode(const std::string& name = "");
    ShapeNode* createShape(const std::string& name = "");
    SpriteNode* createSprite(const std::string& name = "");
    MeshNode* createMesh(const std::string& name = "");
    SkinnedMeshNode* createSkinnedMesh(const std::string& name = "");
    InstancedMeshNode* createInstancedMesh(const std::string& name = "");
    GaussianSplatNode* createGaussianSplat(const std::string& name = "");
    HtmlNode* createHtml(const std::string& name = "");
    LightNode* createLight(const std::string& name = "");
    ParticleNode* createParticles(const std::string& name = "");
    Particles3DNode* createParticles3D(const std::string& name = "");
    CameraNode* createCamera(const std::string& name = "");
    DecalNode* createDecal(const std::string& name = "");
    class ReflectionProbeNode* createReflectionProbe(const std::string& name = "");
    class InteriorVolumeNode* createInteriorVolume(const std::string& name = "");
    VoxelWorldNode* createVoxelWorld(const std::string& name = "");

    /// Destroy a node and remove it from the tree. Also destroys children.
    void destroyNode(SceneNode* node);

    /// Shared geometry (SharedGeometry) under a handle of the graph's: made
    /// from `mesh` now, held until releaseGeometry (and after, while a node
    /// draws it), skinned with `skin` when given. Handles start at 1 and are
    /// never reused; 0 when the skin does not fit the mesh.
    uint32_t createGeometry(bromesh::MeshData&& mesh, const bromesh::SkinData* skin = nullptr);
    /// The geometry of handle `id`; null once released (or never made).
    std::shared_ptr<const SharedGeometry> geometry(uint32_t id) const;
    void releaseGeometry(uint32_t id) { geometries_.erase(id); }

    /// Find a node by ID.
    SceneNode* findById(uint32_t id) const;

    /// Resolve a node id to a live node, or nullptr once the node has been
    /// destroyed (directly, via an ancestor subtree destroy, or graph
    /// teardown). Unlike findById this also resolves the root node, which
    /// lives outside the id table. SceneNode ids come from a process-wide
    /// monotonic counter and are never reused, so a stale id can never alias
    /// a different node — this is the liveness check JS node wrappers resolve
    /// through on every call.
    SceneNode* resolveNode(uint32_t id) const;

    /// Shared liveness token for JS-side wrappers (SceneGraph / SceneNode /
    /// Tween). Wrappers hold only a weak_ptr and re-resolve on every call: a
    /// failed lock() or a null `graph` means this SceneGraph was destroyed
    /// (canvas detached and pruned, or engine teardown) and the wrapper must
    /// no-op instead of touching freed memory. Same pattern as
    /// OutputTextureSource below, kept separate so texture-handle and
    /// JS-wrapper lifetimes stay independently documented. Created in the
    /// constructor; `graph` is nulled first thing in ~SceneGraph.
    /// Defined in scene/graph_liveness.h so that headers which cannot include
    /// this one (tile_world.h, terrain_manager.h — both
    /// included by scene_graph.h's own dependents) can hold a weak_ptr to it.
    using LivenessToken = GraphLivenessToken;
    const std::shared_ptr<LivenessToken>& livenessToken() const { return liveToken_; }

    /// Find a node by name (first match).
    SceneNode* findByName(const std::string& name) const;

    // --- Tweens ---

    /// Create a property tween (owned by this graph, ticked from
    /// tickAnimations after node ticks). It persists until destroyTween —
    /// finished tweens can be restarted with start().
    Tween* createTween();

    /// Resolve a tween by id. Returns nullptr for unknown or destroyed ids.
    Tween* findTween(uint32_t id) const;

    /// Destroy a tween. Deferred-safe: callable from the tween's own
    /// callbacks (the entry is hidden immediately and erased after the
    /// current tick pass).
    void destroyTween(uint32_t id);

    // --- Animation-clip players ---

    /// Create a clip player (owned by this graph, ticked from tickAnimations
    /// after node ticks and tweens, in creation order — so among same-frame
    /// writers of one property, clip players are the last word).
    ClipPlayer* createClipPlayer();

    /// Resolve a clip player by id. nullptr for unknown or destroyed ids.
    ClipPlayer* findClipPlayer(uint32_t id) const;

    /// Destroy a clip player. Deferred-safe like destroyTween: callable from
    /// the player's own event/finished callbacks.
    void destroyClipPlayer(uint32_t id);

    // --- AI integration ---

    /// Attach a brogameagent::World driven at a fixed step by the engine loop.
    /// Caller retains ownership of the world (typically a JS-owned wrapper).
    /// `keepAlive` is an opaque token held for the duration of the attachment
    /// — the JS layer passes a holder that pins the world's JS wrapper so the
    /// raw pointer can't dangle if the app drops its own reference. Released
    /// on detachAIWorld() / ~SceneGraph (both run before JS runtime teardown).
    void attachAIWorld(brogameagent::World* world, float stepHz = 60.0f,
                       int maxStepsPerFrame = 8,
                       std::shared_ptr<void> keepAlive = {});
    void detachAIWorld();
    AIWorldTicker* aiTicker() const { return aiTicker_.get(); }

    /// Create or fetch an AgentBinding attached to a node. The binding lives
    /// in a side-map owned by the scene graph so scene_node.h stays AI-free.
    /// Returns nullptr if the node does not belong to this graph.
    AgentBinding* attachAgentBinding(SceneNode* node);
    AgentBinding* agentBinding(uint32_t nodeId) const;
    AgentBinding* agentBinding(SceneNode* node) const;
    void detachAgentBinding(SceneNode* node);

    /// Step the AI world ticker (if attached), then step every agent binding
    /// by dt, syncing agent.x/z/yaw into their scene nodes. Mirrors
    /// syncPhysics() in shape; called once per frame before JS runs.
    void syncAgents(float dt);

    // --- Rendering ---

    /// Set the canvas scene this graph renders into.
    void setCanvasScene(canvas::CanvasScene* scene) { canvasScene_ = scene, clearedLayer_ = nullptr; }
    canvas::CanvasScene* canvasScene() const { return canvasScene_; }

    /// Moving the graph to another canvas element, or parking it on none
    /// (nullptr): installed by the engine that owns the graph's registry
    /// entry (Engine::createSceneContext). Every GPU resource the nodes hold
    /// stays where it is; only the canvas binding changes. A parked graph is
    /// not rendered and is not reclaimed when its old canvas leaves the DOM.
    using CanvasRebinder = std::function<bool(void* canvasElement)>;
    void setCanvasRebinder(CanvasRebinder fn) { rebinder_ = std::move(fn); }
    bool rebindCanvas(void* canvasElement) { return rebinder_ ? rebinder_(canvasElement) : false; }
    bool parked() const { return parked_; }
    void setParked(bool p) { parked_ = p; }
    /// Park instead of being destroyed when the canvas leaves the DOM.
    bool keepAlive() const { return keepAlive_; }
    void setKeepAlive(bool k) { keepAlive_ = k; }

    /// Set canvas dimensions (the 3D render targets follow them).
    void setCanvasSize(int w, int h);
    int canvasWidth() const { return canvasWidth_; }
    int canvasHeight() const { return canvasHeight_; }

    /// Tick all node animations / particle simulation / etc. Called once per
    /// engine frame (before JS callbacks fire and before render()). Walks the
    /// node table and calls SceneNode::onTick(dt) on each entry, including the
    /// root and invisible nodes — invisible particles still need to expire.
    /// Headless drives this with the virtual-time step so screenshot tests
    /// of effects are deterministic.
    void tickAnimations(float dtSec);

    /// Update world matrices for any dirty nodes, then render all visible nodes.
    /// 3D nodes render through SceneRenderer's Vulkan passes; 2D nodes via CanvasScene.
    void render();
    /// render() for a frame whose pixels are read back at once (a script's
    /// captureFrame): it holds everything it draws, waiting for pipelines
    /// still building where a window's frames skip them (vk::pipeline_async::
    /// Hold), so a capture in a window is the one headless takes. Drawn again
    /// when it had more blended surface than there was room for.
    void renderForRead();
    /// The same after a render as before it only while the picture is
    /// (scene_stillness.h): what the compositor keys the scene's layer by.
    uint64_t pictureGeneration() const { return stillness_.generation(); }

    /// Returns true if any MeshNodes were rendered this frame.
    bool hasMeshContent() const { return renderer_.hasMeshContent(); }

    /// Read RGBA8 pixels from the post-tonemap LDR target. Used by offscreen
    /// capture (artstation defineScene): renders 3D content with alpha=0 in
    /// uncovered regions, so the readback is suitable for compositing into a
    /// 2D canvas cell via putImageData. Pixels are returned in top-down row
    /// order (matches CSS / ImageData), unlike GL's bottom-up native layout.
    /// Returns empty vector if the tonemap FBO hasn't been populated yet
    /// (e.g. no render() with 3D content has run). Must be called on the GL
    /// thread.
    std::vector<uint8_t> readTonemapPixelsRGBA(int& outW, int& outH) {
        return renderer_.readTonemapPixelsRGBA(outW, outH);
    }

    bool copyTonemapToBuffer(render::ComputeBuffer& dst, int& outW, int& outH, std::string* err = nullptr) {
        return renderer_.copyTonemapToBuffer(dst, outW, outH, err);
    }

    bool exportGBufferToBuffers(const GBufferExportOutputs& outs, int& outW, int& outH, std::string* err = nullptr) {
        return renderer_.exportGBufferToBuffers(outs, outW, outH, err);
    }

    /// Shared liveness token for scene-as-texture consumers (a mesh in
    /// another scene sampling this scene's output). A consumer keeps a
    /// weak_ptr to this token and resolves it at draw time: a failed lock()
    /// or a null `graph` means this SceneGraph is gone and the consumer must
    /// stop sampling (MeshNode falls back to its plain base color).
    /// Deliberately weak so a handle can never extend the source scene's
    /// lifetime. Created lazily on first request; invalidated in ~SceneGraph.
    struct OutputTextureSource { SceneGraph* graph = nullptr; };
    std::shared_ptr<OutputTextureSource> outputTextureSource();

    /// Callback invoked after render() with the 3D layer the element
    /// composites: the renderer's output image, or an empty one when no 3D
    /// content was drawn. The image is only valid until the next render().
    using LayerCallback = std::function<void(const render::LayerImage& layer)>;
    void setLayerCallback(LayerCallback cb) { layerCb_ = std::move(cb); }

    /// Gizmo overlay provider. Invoked during render() after the mesh +
    /// billboard passes, into the scene's own target. Returns a list
    /// of externally-owned MeshNodes (not part of this graph's node table)
    /// to draw as screen-overlay gizmo handles. Drawn with depth-test
    /// disabled so handles always win the depth test — matches DCC tool
    /// convention (handles remain grabbable even when inside geometry).
    using GizmoProvider = std::function<std::vector<MeshNode*>(SceneGraph*)>;
    void setGizmoProvider(GizmoProvider cb) { gizmoProvider_ = std::move(cb); }
    bool hasGizmoProvider() const { return static_cast<bool>(gizmoProvider_); }
    /// The provider's handles for this frame (empty without a provider).
    std::vector<MeshNode*> gizmoMeshes() {
        return gizmoProvider_ ? gizmoProvider_(this) : std::vector<MeshNode*>{};
    }

    // --- Camera ---

    /// Set a full 3D camera (perspective projection + lookAt view).
    /// Call with fovY in radians, aspect ratio, near/far clip, eye position, look-at target.
    void setCamera(float fovY, float aspect, float nearZ, float farZ,
                   const bromath::Vec3& eye, const bromath::Vec3& target, const bromath::Vec3& up = {0, 1, 0});

    /// Set a full 3D camera using explicit FOV in degrees.
    void setCameraDegrees(float fovDeg, float aspect, float nearZ, float farZ,
                          const bromath::Vec3& eye, const bromath::Vec3& target, const bromath::Vec3& up = {0, 1, 0}) {
        setCamera(fovDeg * (3.14159265358979323846f / 180.0f), aspect, nearZ, farZ, eye, target, up);
    }

    /// Set a full 3D camera using explicit FOV in radians.
    void setCameraRadians(float fovRad, float aspect, float nearZ, float farZ,
                          const bromath::Vec3& eye, const bromath::Vec3& target, const bromath::Vec3& up = {0, 1, 0}) {
        setCamera(fovRad, aspect, nearZ, farZ, eye, target, up);
    }

    /// When true, setCanvasSize() rebuilds the projection matrix using the
    /// new canvas aspect ratio (and the stored fovY/near/far). Use this when
    /// the caller wants the camera aspect to track the viewport; pin an
    /// explicit aspect in setCamera() and leave this false for fixed-aspect
    /// / cinematic cameras.
    void setCameraAspectFollowsCanvas(bool on) { cameraAspectFollowsCanvas_ = on; }

    /// Set a 3D camera from a quaternion orientation (no lookAt — avoids precision loss).
    /// The quaternion represents the camera's world-space orientation.
    void setCameraQuat(float fovY, float aspect, float nearZ, float farZ,
                       const bromath::Vec3& eye, const bromath::Quat& orientation);

    /// Turn the camera set last to look along `dir` (any length) from its eye.
    /// Unlike a target, a direction keeps its precision however far the eye is
    /// from the origin.
    void aimCamera(const bromath::Vec3& dir, const bromath::Vec3& up = {0, 1, 0});

    /// Set an orthographic camera.
    void setCameraOrtho(float left, float right, float bottom, float top,
                        float nearZ, float farZ,
                        const bromath::Vec3& eye, const bromath::Vec3& target, const bromath::Vec3& up = {0, 1, 0});

    // --- Camera nodes (see camera_node.h for the full contract) ---

    /// Activate a camera node: while active, the view/projection are derived
    /// from its world transform + projection params every tick (after
    /// animations/tweens) and at the top of render(). Precedence is
    /// last-call-wins: any imperative setCamera*() call deactivates the
    /// node. Pass nullptr to deactivate explicitly (the last derived view
    /// is kept until the next camera call). A camera from another graph is
    /// ignored.
    void setActiveCamera(CameraNode* cam);

    /// The active camera node, or nullptr when the imperative view is in
    /// effect (or the active node was destroyed).
    CameraNode* activeCamera() const;

    /// Direct matrix access (for MeshNode rendering).
    const bromath::Mat4& viewMatrix() const { return viewMatrix_; }
    const bromath::Mat4& projectionMatrix() const { return projectionMatrix_; }

    /// Camera eye position (for lighting calculations).
    const bromath::Vec3& cameraEye() const { return cameraEye_; }

    /// Where the scene's origin lies in a larger world, in f64. A world kept
    /// about the camera for precision (moved under a camera held at the
    /// origin, a planet's say) gives it each frame, so what the renderer
    /// keeps over frames (the volumes' history) follows the camera's true
    /// motion: the eye's motion between renders is its own plus the
    /// origin's. Nothing else reads it.
    void setCameraOrigin(const std::array<double, 3>& origin);
    const std::array<double, 3>& cameraOrigin() const { return cameraOrigin_; }
    /// Rebase all f64-anchored nodes (`node->hasOrigin()`) against `cameraOrigin_`
    /// without bumping their `changeGeneration()`. A walk of every node, so
    /// only when there is something to do: the camera origin moved, or a
    /// node's origin was set or cleared (SceneNode::originEdits), since the
    /// last.
    void rebaseOrigins() const;

    /// False for an orthographic camera. Anything deriving world-units-per-
    /// pixel has to branch on this: under perspective that quantity depends on
    /// distance to the camera, under ortho it is fixed by the projection's
    /// half-height and distance does not enter into it.
    bool cameraIsPerspective() const { return cameraIsPerspective_; }
    float cameraNearZ() const { return cameraNearZ_; }
    float cameraFarZ() const { return cameraFarZ_; }
    /// The vertical field of view as the app set it; viewFovY() as drawn
    /// (through the viewer's field of view, quality_override.h).
    float cameraFovY() const { return cameraBaseFovY_; }
    float viewFovY() const { return cameraFovY_; }

    /// Unproject canvas-local pixel coordinates to a world-space ray.
    /// `localX` / `localY` are in pixels relative to the canvas (top-left
    /// origin). Returns true on success; false if the camera has not been
    /// initialised. Uses the current perspective projection's tan(fovY/2)
    /// and view matrix orientation to build the ray, so it works for both
    /// setCamera() and setCameraQuat() code paths.
    bool unprojectLocal(float localX, float localY,
                        bromath::Vec3& outOrigin, bromath::Vec3& outDir) const;

    /// The inverse of unprojectLocal: project a world point to canvas-local
    /// pixels (top-left origin, same space unprojectLocal takes). `outDepth`
    /// is the view-space distance along the camera forward axis; a point at
    /// or behind the camera plane has outDepth <= 0 and its x/y are
    /// meaningless. Returns false if the camera has not been initialised.
    bool projectLocal(const bromath::Vec3& world,
                      float& outX, float& outY, float& outDepth) const;

    /// Pick the front-most HtmlNode under a canvas-local point. On hit,
    /// writes the HtmlNode pointer and the point in its document's CSS px
    /// (what its hit test and its events take). Returns false if no node is
    /// hit, the camera is uninitialised, or there are no HtmlNodes in the graph.
    struct HtmlNodePick {
        HtmlNode* node = nullptr;
        float localPxX = 0.0f;
        float localPxY = 0.0f;
        float distance = 0.0f;
    };
    bool pickHtmlNode(float canvasLocalX, float canvasLocalY,
                      HtmlNodePick& out) const;
    /// Every HtmlNode under a canvas-local point, front first: the screen
    /// nodes where the last render placed them (nearest anchor first; they
    /// are drawn over everything), then the world billboards the ray crosses,
    /// nearest first. The input router walks this list so a transparent part
    /// of a front node can pass the click to one behind it (or the canvas).
    void pickHtmlNodes(float canvasLocalX, float canvasLocalY,
                       std::vector<HtmlNodePick>& out) const;

    /// A screen HtmlNode as the last render placed it: its raster at
    /// canvas-local CSS px (x, y) top-left, w x h CSS px, `depth` its anchor's
    /// distance along the view. Far first: the compositor draws them in this
    /// order over the scene's image.
    struct ScreenHtml {
        HtmlNode* node = nullptr;
        gfx::TextureRef image;
        float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
        float depth = 0.0f;
        float alpha = 1.0f;
    };
    const std::vector<ScreenHtml>& screenHtml() const { return screenHtml_; }

    /// CSS every HtmlNode of the scene adopts, parsed once (the page's UI
    /// classes for its HUD). Empty clears it.
    void setHtmlStyle(const std::string& css);

    // --- Render settings (forwarded to the SceneRenderer) ---

    /// Set distance fog parameters. start/end in world units, color is RGB [0,1].
    void setFog(float start, float end, float r, float g, float b) {
        renderer_.setFog(start, end, r, g, b);
    }

    /// Exponential-squared + height fog (overrides the linear ramp while
    /// density > 0). See SceneRenderer::setFogExp.
    void setFogExp(float density, float heightFalloff, float startDistance) {
        renderer_.setFogExp(density, heightFalloff, startDistance);
    }

    /// Analytic atmosphere: replaces the cubemap sky and the flat fog colour
    /// with a scattering model that stays valid from the ground to orbit.
    void setAtmosphere(const AtmosphereParams& a) { renderer_.setAtmosphere(a); }
    const AtmosphereParams& atmosphere() const { return renderer_.atmosphere(); }

    /// Additive starfield over the sky: invisible by day, stars above the air.
    void setStarfield(const StarfieldParams& s) { renderer_.setStarfield(s); }
    const StarfieldParams& starfield() const { return renderer_.starfield(); }

    /// Tone mapping mode applied when composing the HDR scene target to the
    /// caller-facing LDR texture. ACES matches modern filmic defaults;
    /// Reinhard is a cheaper fallback; Linear is raw clamp to 0-1; AgX
    /// bleaches a bright colour toward white as film does, its hue kept.
    using ToneMap = SceneRenderer::ToneMap;

    /// Configure the tone curve. `gamma` is the post-tonemap output gamma;
    /// pass 1.0 to leave linear output (default 2.2 for sRGB). The exposure
    /// before it is setExposure's. `white` (K) is the light shown as white,
    /// 0 for D65; `night` (0 to 1) how far the dim parts are seen as by the rods.
    void setToneMap(ToneMap mode, float gamma = 2.2f, float white = 0.0f, float night = 0.0f) {
        renderer_.setToneMap(mode, gamma, white, night);
    }
    ToneMap toneMap() const { return renderer_.toneMap(); }
    /// The exposure in EV (scene/exposure.h): fixed, or metered with eye adaptation.
    void setExposure(const ExposureSettings& e) { renderer_.setExposure(e); }
    const ExposureSettings& exposure() const { return renderer_.exposureSettings(); }

    /// Ambient fill added to every fragment after per-light contributions.
    /// Used as the flat fallback when IBL is disabled (IBL replaces it with
    /// split-sum env lighting when enabled). RGB in linear 0-1.
    void setAmbient(float r, float g, float b, bool withSky = false) { renderer_.setAmbient(r, g, b, withSky); }
    /// The ground's albedo lighting the lower hemisphere — see
    /// SceneRenderer::setGroundBounce.
    void setGroundBounce(float r, float g, float b) { renderer_.setGroundBounce(r, g, b); }

    /// Screen-space tilt-shift depth-of-field, applied after tonemap on the
    /// LDR result. A horizontal band stays sharp; the scene blurs toward the
    /// top and bottom edges, the cue that reads as "miniature". Off by default
    /// (enabled=false leaves the pipeline untouched).
    ///   enabled      — toggle the whole pass.
    ///   focusCenter  — band center in [0,1] vertical screen space (0.5 = mid).
    ///   focusWidth   — half-height of the fully-sharp band (UV units).
    ///   feather      — blur ramp distance past the band edge (UV units).
    ///   strength     — blur radius multiplier (texels at half-res).
    ///   saturation   — chroma boost for the toy look (1.0 = unchanged).
    ///   contrast     — contrast boost (1.0 = unchanged).
    void setTiltShift(bool enabled, float focusCenter, float focusWidth,
                      float feather, float strength, float saturation,
                      float contrast) {
        renderer_.setTiltShift(enabled, focusCenter, focusWidth, feather,
                               strength, saturation, contrast);
    }
    bool tiltShiftEnabled() const { return renderer_.tiltShiftEnabled(); }

    /// HDR bloom: bright areas (luminance above `threshold`) bleed a soft glow,
    /// added back in HDR before tonemap so highlights bloom filmically. Off by
    /// default (intensity 0 leaves the tonemap pass unchanged).
    ///   enabled   — toggle the bright-pass + blur.
    ///   threshold — luminance above which a fragment contributes (HDR, ~1.0+).
    ///   intensity — additive scale of the blurred bloom in HDR.
    ///   strength  — blur radius multiplier (texels at half-res).
    void setBloom(bool enabled, float threshold, float intensity, float strength) {
        renderer_.setBloom(enabled, threshold, intensity, strength);
    }
    bool bloomEnabled() const { return renderer_.bloomEnabled(); }

    /// Screen-space ambient occlusion, multiplied into the lit HDR image
    /// before tonemap. See SceneRenderer::setSSAO for parameter semantics.
    void setSSAO(bool enabled, float radius, float intensity, float bias) {
        renderer_.setSSAO(enabled, radius, intensity, bias);
    }
    bool ssaoEnabled() const { return renderer_.ssaoEnabled(); }

    /// The bounce light. See SceneRenderer::setBounce.
    void setBounce(float intensity, float voxel) { renderer_.setBounce(intensity, voxel); }
    void setBounceFrame(uint32_t nodeId) { renderer_.setBounceFrame(nodeId); }
    uint32_t bounceFrameNodeId() const { return renderer_.bounceFrameNodeId(); }
    SceneNode* bounceFrameNode() const {
        const uint32_t id = renderer_.bounceFrameNodeId();
        return id ? findById(id) : nullptr;
    }
    float bounceIntensity() const { return renderer_.bounceIntensity(); }
    float bounceVoxel() const { return renderer_.bounceVoxel(); }

    /// Screen-space reflections on opaque surfaces, composited over the IBL
    /// specular before the blended passes. See SceneRenderer::setSSR for
    /// parameter semantics.
    void setSSR(bool enabled, float maxDistance, int steps, float thickness,
                float intensity, float edgeFade) {
        renderer_.setSSR(enabled, maxDistance, steps, thickness, intensity,
                         edgeFade);
    }
    bool ssrEnabled() const { return renderer_.ssrEnabled(); }

    /// Depth-based depth-of-field on the HDR image before bloom + tonemap.
    /// See SceneRenderer::setDepthOfField for parameter semantics.
    void setDepthOfField(bool enabled, float focusDistance, float focusRange,
                         float maxBlur) {
        renderer_.setDepthOfField(enabled, focusDistance, focusRange, maxBlur);
    }
    bool depthOfFieldEnabled() const { return renderer_.depthOfFieldEnabled(); }

    /// 3D color-grading LUT applied after tonemapping. See
    /// SceneRenderer::loadColorLUT for the strip-image contract.
    bool loadColorLUT(const std::string& path, int size, float amount) {
        return renderer_.loadColorLUT(path, size, amount);
    }
    void clearColorLUT() { renderer_.clearColorLUT(); }
    bool hasColorLUT() const { return renderer_.hasColorLUT(); }

    /// FXAA on the final LDR image (always the last post pass). Complements
    /// MSAA — see SceneRenderer::setFXAA.
    void setFXAA(bool enabled) { renderer_.setFXAA(enabled); }
    bool fxaaEnabled() const { return renderer_.fxaaEnabled(); }

    /// Dither the 8-bit result (on by default) — see SceneRenderer::setDither.
    void setDither(bool enabled) { renderer_.setDither(enabled); }
    bool ditherEnabled() const { return renderer_.ditherEnabled(); }

    /// The frame's GPU target (ms) the world service fills under — see
    /// SceneRenderer::setFrameTargetMs.
    void setFrameTarget(float ms) { renderer_.setFrameTargetMs(ms); }
    float frameTarget() const { return renderer_.frameTargetMs(); }

    /// Wind sway parameters consumed by the mesh vertex shader. Per-vertex
    /// `windBend` (vertex color R, 0..1) modulates the global displacement
    /// `windDir * sin(windTime*windFreq + dot(pos.xz, k)) * strength * bend`.
    void setWind(float dirX, float dirY, float dirZ,
                 float strength, float frequency) {
        renderer_.setWind(dirX, dirY, dirZ, strength, frequency);
    }
    /// Advance the wind clock by `dt` seconds. Engine drives this with the
    /// frame's virtual delta so offline renders stay deterministic.
    void advanceWindTime(float dt) { renderer_.advanceWindTime(dt); }
    void resetWindTime() { renderer_.resetWindTime(); }
    float windTime() const { return renderer_.windTime(); }
    /// The wind field vegetation bends with (scene/world/wind_field.h): speed,
    /// gusts travelling downwind and a drifting direction around setWind's.
    void setWindField(const WindFieldParams& p) { renderer_.setWindField(p); }
    const WindFieldParams& windFieldParams() const { return renderer_.windFieldParams(); }
    WindFieldState windField() const { return renderer_.windField(); }
    /// How wet what is lit is, 0 to 1 (SceneRenderer::setWetness).
    void setWetness(float amount) { renderer_.setWetness(amount); }
    float wetness() const { return renderer_.wetness(); }
    /// The drawn look (SceneRenderer::setDrawn).
    void setDrawn(const DrawnLook& look) { renderer_.setDrawn(look); }
    const DrawnLook& drawn() const { return renderer_.drawn(); }
    void setClearView(const ClearView& view) { renderer_.setClearView(view); }
    /// The snow that lies on what is lit (SceneRenderer::setSnow).
    void setSnow(float cover, float rise) { renderer_.setSnow(cover, rise); }
    const float* windDirection() const { return renderer_.windDir(); }
    float windStrength() const { return renderer_.windStrength(); }
    float windFrequency() const { return renderer_.windFrequency(); }

    // --- Shadow mapping ---

    /// The receivers' filter: `pcfTaps` is 1 (single sample), 3 (3x3 PCF,
    /// default) or 5. The shadows themselves are cached pages sized to the
    /// screen (world/shadow_pages.h), with nothing to tune.
    /// `contactPixels`: the sun's contact shadows' march, in pixels (0: none).
    void setShadowQuality(int pcfTaps, float contactPixels) { renderer_.setShadowQuality(pcfTaps, contactPixels); }
    int shadowPCFTaps() const { return renderer_.shadowPCFTaps(); }

    /// Editor affordance: when true, every LightNode renders a small
    /// kind-specific marker billboard at its world position (visible in
    /// the 3D scene, depth-tested against geometry). Also makes lights
    /// pickable via `raycast()`: hits return the LightNode as `hit.node`.
    void setShowLightIcons(bool on) { renderer_.setShowLightIcons(on); }
    bool showLightIcons() const { return renderer_.showLightIcons(); }

    // --- Frustum culling ---

    /// Toggle frustum culling for the forward + shadow passes (default on).
    /// Culling is strictly conservative — output pixels are identical either
    /// way — so this exists for debugging and regression bisecting.
    void setFrustumCulling(bool on) { renderer_.setFrustumCulling(on); }
    bool frustumCulling() const { return renderer_.frustumCullingEnabled(); }

    /// Per-category drawn/culled counters from the most recent render().
    const CullStats& cullStats() const { return renderer_.cullStats(); }

    // --- Render-target quality ---

    /// Internal render-resolution scale (clamped 0.25-2.0, default 1.0).
    /// Multiplies the 3D render-target sizes (HDR scene target + tonemap +
    /// bloom + tilt-shift chains); the compositor samples the result at the
    /// CSS element box, so layout, picking and camera aspect are unaffected.
    /// <1 trades sharpness for fill-rate, >1 supersamples.
    void  setRenderScale(float s) { renderer_.setRenderScale(s); }
    float renderScale() const { return renderer_.renderScale(); }
    void  setDeviceScale(float s) { renderer_.setDeviceScale(s); }

    /// MSAA sample count for the HDR 3D passes (0/1 = off; clamped to the
    /// device's supported sample counts at allocation). Multisampled color + depth
    /// resolve into the single-sampled targets before tonemap, so the post
    /// stack, unlit overlay and soft particles are unaffected.
    void setMSAA(int samples) { renderer_.setMSAA(samples); }
    int  msaa() const { return renderer_.msaaSamples(); }
    /// Temporal antialiasing and upsampling: SceneRenderer::setTemporalAA.
    void setTemporalAA(bool on, float scale, float sharpness) { renderer_.setTemporalAA(on, scale, sharpness); }

    // --- IBL environment ---

    /// Load an HDR equirectangular image (.hdr) and convert it to a 512²
    /// cubemap that backs both skybox rendering and IBL precompute
    /// (irradiance + prefilter, added in later passes). Returns true on
    /// success; on failure the previous environment is kept. Pass an empty
    /// path to clear. Main thread only (JS bindings already satisfy this).
    bool loadEnvironment(const std::string& hdrPath) {
        return renderer_.loadEnvironment(hdrPath);
    }
    /// SceneRenderer::setEnvironmentPixels: the panorama from memory.
    bool setEnvironmentPixels(const float* pixels, int width, int height, int channels, const std::string& name,
                              std::string& err) {
        return renderer_.setEnvironmentPixels(pixels, width, height, channels, name, err);
    }
    void clearEnvironment() { renderer_.clearEnvironment(); }
    bool hasEnvironment() const { return renderer_.hasEnvironment(); }
    const std::string& environmentPath() const { return renderer_.environmentPath(); }

    /// Multiplier applied to all IBL contributions (skybox + irradiance +
    /// prefilter). 1.0 = neutral. Tune independently of sun intensity.
    void  setEnvironmentIntensity(float i) { renderer_.setEnvironmentIntensity(i); }
    float environmentIntensity() const { return renderer_.environmentIntensity(); }

    /// Y-axis rotation of the environment in radians. Useful for aligning
    /// the visible sun in the HDR with the engine's directional sun light.
    void  setEnvironmentRotation(float r) { renderer_.setEnvironmentRotation(r); }
    float environmentRotation() const { return renderer_.environmentRotation(); }

    // --- Custom mesh shaders ---

    bool compileVolumeModule(const std::string& module, const std::string& file,
                             const std::vector<std::pair<std::string, std::string>>& modules, std::string& errOut,
                             const std::vector<std::pair<std::string, double>>& knobs = {}) {
        return renderer_.compileVolumeModule(module, file, modules, errOut, knobs);
    }
    bool compileShaderModule(SceneRenderer::CustomShaderTarget target, const std::string& module,
                             const std::string& file, const std::vector<std::pair<std::string, std::string>>& modules,
                             bool& hasVertexOut, std::string& errOut,
                             const std::vector<std::pair<std::string, double>>& knobs = {}) {
        return renderer_.compileShaderModule(target, module, file, modules, hasVertexOut, errOut, knobs);
    }
    void reloadShaders(const std::vector<std::pair<std::string, std::string>>& sources = {}) {
        renderer_.reloadShaders(sources);
    }
    bool shaderStats(uint32_t nodeId, NodeShaderStats& out) { return renderer_.shaderStats(nodeId, out); }
    std::vector<SceneNodeProbeResult> probe(int x, int y) { return renderer_.probe(x, y); }
    std::vector<SceneNodeProfileResult> profileShaders(int frames) { return renderer_.profileShaders(frames); }

    // --- Legacy 2D camera (sets ortho projection + top-down view) ---
    void setCameraPosition(float x, float y);
    void setCameraZoom(float z);
    float cameraX() const { return cameraX_; }
    float cameraY() const { return cameraY_; }
    float cameraZoom() const { return cameraZoom_; }

    /// Iterate all HtmlNodes and run dirty layout/paint/upload. Runs on
    /// the main thread before scene render so the detached Documents stay
    /// serialized with JS mutations. `deviceScale`: the display's device
    /// pixels per CSS px, which screen nodes raster at.
    void materializeHtmlNodes(render::SurfaceRenderer* renderer, float deviceScale);

    /// True if any HtmlNode's DOM subtree is dirty. Read on main thread to
    /// force a frame when only scene-graph HTML content has changed.
    bool hasPendingHtmlWork() const;

    SceneRenderer& renderer() { return renderer_; }
    const SceneRenderer& renderer() const { return renderer_; }

    /// Every node the graph owns, by id (the root excluded).
    const std::unordered_map<uint32_t, std::unique_ptr<SceneNode>>& nodes() const { return nodes_; }

private:
    // The shadow planner reads the camera intrinsics directly.
    friend class SceneRenderer;

    void collectDestroyList(SceneNode* node, std::vector<uint32_t>& ids);

    /// Derive view/projection + cached intrinsics from the active camera
    /// node's world matrix. No-op when no camera node is active; a stale id
    /// (node destroyed) deactivates and keeps the last derived view. Called
    /// from tickAnimations (so the audio listener + JS see the fresh view),
    /// setActiveCamera, and the top of render().
    void applyActiveCamera();

    /// Once-per-frame camera-distance pass: updates every node's
    /// visibility-range gate (SceneNode::updateRangeGate) and every mesh
    /// LOD-chain selection (MeshNode::selectLodByDistance) from the distance
    /// between cameraEye_ and the node's world origin. One sqrt per
    /// participating node, no allocations. Called from render() after
    /// applyActiveCamera(), before the 3D passes.
    void updateVisibilityGates();

    std::unique_ptr<SceneNode> root_;
    std::unordered_map<uint32_t, std::unique_ptr<SceneNode>> nodes_;
    /// Takes a node just made into nodes_, and into the lists below if it is
    /// of their types: a frame walks those and not all there is.
    void keep(std::unique_ptr<SceneNode> node);
    std::vector<SceneNode*> pictures_;   // the html nodes and sprites, oldest first
    std::vector<uint32_t> ticking_;      // what has an onTick of its own, oldest first
    std::unordered_map<uint32_t, std::shared_ptr<const SharedGeometry>> geometries_;
    uint32_t nextGeometry_ = 1;

    // AI integration. aiWorldPin_ keeps the attached world's JS wrapper alive
    // for the duration of the attachment (see attachAIWorld).
    std::unique_ptr<AIWorldTicker> aiTicker_;
    std::shared_ptr<void> aiWorldPin_;
    std::unordered_map<uint32_t, std::unique_ptr<AgentBinding>> agentBindings_;

    // Tweens (ticked from tickAnimations; destroyed entries are swept there)
    std::unordered_map<uint32_t, std::unique_ptr<Tween>> tweens_;
    uint32_t nextTweenId_ = 1;

    // Animation-clip players (ticked after tweens; same deferred-destroy
    // sweep). idScratch_ is reused every frame so the snapshot allocates
    // only when the player count grows.
    std::unordered_map<uint32_t, std::unique_ptr<ClipPlayer>> clipPlayers_;
    uint32_t nextClipPlayerId_ = 1;
    std::vector<uint32_t> clipPlayerIdScratch_;
    std::vector<uint32_t> nodeIdScratch_;
    std::vector<uint32_t> tweenIdScratch_;

    canvas::CanvasScene* canvasScene_ = nullptr;
    canvas::CanvasScene* clearedLayer_ = nullptr;   // the canvas whose 2D layer is known to be empty
    std::vector<SceneNode*> flatScratch_;           // the 2D nodes one render draws
    CanvasRebinder rebinder_;
    bool parked_ = false;
    bool keepAlive_ = false;

    // 3D camera matrices
    bromath::Mat4 viewMatrix_;
    bromath::Mat4 projectionMatrix_;
    bromath::Vec3 cameraEye_;
    std::array<double, 3> cameraOrigin_{0.0, 0.0, 0.0};
    // What the last rebaseOrigins walk rebased for: the origin and the edit count.
    mutable std::array<double, 3> rebasedOrigin_{0.0, 0.0, 0.0};
    mutable uint64_t rebasedEdits_ = UINT64_MAX;

    // Cached camera intrinsics — needed by the shadow planner (which walks
    // the view-frustum corners). Set by every setCamera*() entry point.
    float cameraNearZ_ = 0.1f;
    float cameraFarZ_  = 100.0f;
    float cameraFovY_  = 1.0f;       // as drawn: the app's, through the viewer's field of view
    float cameraBaseFovY_ = 1.0f;    // as the app set it
    float cameraAspect_ = 1.0f;
    static float viewFov(float appFov);
    bool  cameraIsPerspective_ = true;
    // Orthographic half-extents, kept for the same reason as the intrinsics
    // above: so a projection built through the imperative setCameraOrtho path
    // can be rebuilt without the caller.
    float cameraOrthoL_ = -1.0f, cameraOrthoR_ = 1.0f;
    float cameraOrthoB_ = -1.0f, cameraOrthoT_ = 1.0f;
    // When the caller didn't pin an explicit aspect (e.g. omitted `aspect`
    // in scene.setCamera), the projection matrix must stay in lock-step with
    // canvas dimensions — otherwise resizing the window squishes content
    // because the targets grow while the projection stays baked at the old
    // aspect. setCanvasSize() rebuilds the projection when this is true.
    bool  cameraAspectFollowsCanvas_ = false;

    // Active camera node by id (0 = none; ids are never reused, so a stale
    // id can only read as "destroyed"). See setActiveCamera/applyActiveCamera.
    uint32_t activeCameraId_ = 0;

    // Legacy 2D camera state (drives the CanvasScene 2D path)
    float cameraX_ = 0, cameraY_ = 0;
    float cameraZoom_ = 1.0f;

    // Canvas size (the 3D targets follow it)
    int canvasWidth_ = 0, canvasHeight_ = 0;

    LayerCallback layerCb_;
    GizmoProvider gizmoProvider_;

    // Screen HtmlNodes as this frame's render placed them (scene_graph_html.cpp),
    // and the stylesheet every HtmlNode adopts.
    void placeScreenHtml();
    std::vector<ScreenHtml> screenHtml_;
    std::shared_ptr<const htmlayout::css::Stylesheet> htmlSheet_;
    uint64_t htmlSheetGeneration_ = 0;

    // Whether the render just drawn may show something new (scene_graph_still.cpp).
    void noteStillness();
    SceneStillness stillness_;
    uint64_t reachedAtRender_ = 0;

    // Scene-as-texture liveness token (lazily created; see
    // outputTextureSource()). Consumers hold weak_ptrs only.
    std::shared_ptr<OutputTextureSource> outputTexSource_;

    // JS-wrapper liveness token (created in the constructor; see
    // livenessToken()). Wrappers hold weak_ptrs only.
    std::shared_ptr<LivenessToken> liveToken_;

    // The 3D renderer and its GPU state. The renderer
    // never touches graph state in its destructor, so member order is not
    // load-bearing; it lives last simply to keep the hot node/camera state
    // at stable offsets.
    SceneRenderer renderer_{*this};
};

} // namespace bro::scene
