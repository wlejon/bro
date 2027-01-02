#include "scene/scene_renderer.h"
#include "scene/nodes/gaussian_splat_node.h"
#include "scene/nodes/instanced_mesh_node.h"
#include "scene/nodes/particles3d_node.h"
#include "scene/nodes/decal_node.h"
#include "scene/nodes/voxel_world_node.h"
#include "scene/nodes/reflection_probe_node.h"
#include "scene/nodes/interior_volume_node.h"
#include "scene/depth_policy.h"
#include "scene/scene_graph.h"
#include "scene/nodes/skinned_mesh_node.h"
#include "scene/vulkan/frame/scene_cpu_stalls.h"
#include "scene/vulkan/frame/scene_vk_bridge.h"
#include "scene/vulkan/draw/scene_vk_custom_shader.h"
#include "scene/vulkan/draw/scene_vk_kernel_hook.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/shadow/scene_caster_drawer.h"
#include "scene/vulkan/frame/scene_shader_sets.h"
#include "scene/world/world_service.h"
#include "render/vulkan_context.h"
#include "util/log.h"

#include "broimage/decode.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <vector>

namespace bro::scene {

using bromath::Vec3;

void SceneRenderer::prewarmBuiltinShaders() {
    vk::SceneMeshDrawer::prewarmStages();
    vk::SceneCasterDrawer::prewarmStages();
}

void SceneRenderer::waitForBuiltinShaders() {
    vk::waitForKernelStageCompiles();
}

SceneRenderer::SceneRenderer(SceneGraph& graph) : graph_(graph) {
    // Fallback sun for scenes with no LightNode (see render3D). Configured
    // once; render3D only reads it.
    implicitSun_.setKind(LightNode::Kind::Directional);
    implicitSun_.setDirection(bromath::vnorm(Vec3(-0.3f, -1.0f, -0.5f)));
    implicitSun_.setColor(1.0f, 0.98f, 0.95f);
    implicitSun_.setIntensity(3.0f);
    // BRO_SCENE_BOUNCE=0: a scene starts with the bounce light off (setBounce
    // turns it on). tests/run_tests.sh sets it: the bounce relights its
    // voxels every frame whatever the canvas's size, most of a small test
    // scene's frame, and on Lavapipe's CPU most of the suite's time.
    if (const char* e = std::getenv("BRO_SCENE_BOUNCE"); e && e[0] == '0' && e[1] == '\0') bounceIntensity_ = 0.0f;
}

SceneRenderer::~SceneRenderer() = default;

int SceneRenderer::targetWidth() const {
    const int w = static_cast<int>(graph_.canvasWidth() * renderScale() * deviceScale_ + 0.5f);
    return w < 1 ? 1 : w;
}

int SceneRenderer::targetHeight() const {
    const int h = static_cast<int>(graph_.canvasHeight() * renderScale() * deviceScale_ + 0.5f);
    return h < 1 ? 1 : h;
}

float SceneRenderer::vegetationReach(float height, const bromath::Mat4& world) const {
    if (windFieldCalm(windField())) return 0.0f;
    // The node's vertical scale takes the record's height into the world.
    const float sy = std::sqrt(world.data[4] * world.data[4] + world.data[5] * world.data[5] +
                               world.data[6] * world.data[6]);
    return windSwayReach(windField_, height * sy);
}

// Conservative world-space bounds per cullable node type. The contract is
// strict — the box must contain everything the node can rasterize this frame,
// so culling can never pop visible content: skinned meshes use palette-posed
// bounds, wind sway pads by its max displacement, splats pad by the 3-sigma
// quad extent the splat shader emits.
std::optional<bromath::AABB3> SceneRenderer::nodeWorldBounds(SceneNode* n, bool margin) const {
    bromath::AABB3 out;
    switch (n->type()) {
    case SceneNode::Type::Mesh: {
        auto* m = static_cast<MeshNode*>(n);
        if (!m->hasDrawableMesh()) return std::nullopt;
        bromath::AABB3 local = m->localBounds();
        auto* sm = m->asSkinnedMesh();
        if (sm && sm->skinReady()) local = sm->posedLocalBounds();
        out = bromath::atransform(local, m->worldMatrix());
        // Wind sway displaces vertices in world space by at most
        // |windDir| * strength * windMask (per-vertex bend <= 1). cullMargin
        // is the user's promise about custom-vertex-shader displacement —
        // the engine can't infer it from the hook's code (see setCullMargin).
        // Vegetation sways in the wind field instead, by at most its reach.
        const float cm = margin ? m->cullMargin() : 0.0f;
        const float pad = m->vegetationHeight() > 0.0f
                              ? vegetationReach(m->vegetationHeight(), m->worldMatrix()) + cm
                              : m->windMask() * windStrength_ *
                                        bromath::vlen(Vec3{windDir_[0], windDir_[1], windDir_[2]}) +
                                    cm;
        if (pad > 0.0f) {
            out.min = out.min - Vec3{pad, pad, pad};
            out.max = out.max + Vec3{pad, pad, pad};
        }
        return out;
    }
    case SceneNode::Type::InstancedMesh: {
        auto* m = static_cast<InstancedMeshNode*>(n);
        float lo[3], hi[3];
        if (const std::optional<bromath::AABB3>& cb = m->cullBounds();
            cb && !m->isScatter() && !m->isTube()) {
            // What a vertex hook places, as the node says (setCullBounds): the
            // instances' own union (O(instances), rebuilt at every write to
            // them) is not computed at all.
            if (m->instanceCount() == 0) return std::nullopt;
            const bromath::AABB3 w = bromath::atransform(*cb, m->worldMatrix());
            lo[0] = w.min.x; lo[1] = w.min.y; lo[2] = w.min.z;
            hi[0] = w.max.x; hi[1] = w.max.y; hi[2] = w.max.z;
        } else {
            if (!m->computeWorldInstanceBounds(lo, hi)) return std::nullopt;
            if (cb) {
                const bromath::AABB3 w = bromath::atransform(*cb, m->worldMatrix());
                lo[0] = w.min.x; lo[1] = w.min.y; lo[2] = w.min.z;
                hi[0] = w.max.x; hi[1] = w.max.y; hi[2] = w.max.z;
            }
        }
        const float pad = (margin ? m->cullMargin() : 0.0f) +
                          (m->hasVegetation() ? vegetationReach(m->vegetationHeight(), m->worldMatrix()) : 0.0f);
        out.min = {lo[0] - pad, lo[1] - pad, lo[2] - pad};
        out.max = {hi[0] + pad, hi[1] + pad, hi[2] + pad};
        return out;
    }
    case SceneNode::Type::GaussianSplat: {
        auto* s = static_cast<GaussianSplatNode*>(n);
        if (s->splatCount() == 0) return std::nullopt;
        // Pad the local centre bounds by the quad extent — kSigma = 3 in the
        // splat VS, plus half a sigma of headroom for the low-pass screen
        // dilation — then take the padded box through the node's world
        // matrix; atransform scales the pad by the node's uniform scale,
        // matching the shader's sigma scaling.
        const float pad = 3.5f * s->maxSigma();
        bromath::AABB3 local = s->localBounds();
        local.min = local.min - Vec3{pad, pad, pad};
        local.max = local.max + Vec3{pad, pad, pad};
        return bromath::atransform(local, s->worldMatrix());
    }
    case SceneNode::Type::Particles3D:
        if (static_cast<Particles3DNode*>(n)->worldBounds(out)) return out;
        return std::nullopt;
    case SceneNode::Type::Decal: {
        // The decal volume is exactly the unit box in local space (node
        // scale IS the size), so the world AABB is that box through the
        // world matrix; the fragment shader discards outside it.
        bromath::AABB3 local;
        local.min = Vec3{-0.5f, -0.5f, -0.5f};
        local.max = Vec3{0.5f, 0.5f, 0.5f};
        return bromath::atransform(local, n->worldMatrix());
    }
    case SceneNode::Type::VoxelWorld: {
        return static_cast<const VoxelWorldNode*>(n)->worldBounds();
    }
    default:
        return std::nullopt;
    }
}

bool SceneRenderer::cameraCulled(SceneNode* n) const {
    if (!cullingActive_) return false;
    auto bounds = nodeWorldBounds(n);
    if (!bounds) return false;
    return !bromath::fintersects(cameraFrustum_, *bounds);
}

int SceneRenderer::collectLights(std::vector<LightNode*>& out, std::vector<LightNode*>& outLocal,
                                 bool& hasExplicitLight) const {
    out.clear();
    outLocal.clear();
    hasExplicitLight = false;
    const SceneNode* root = graph_.root();
    const Vec3 eye = graph_.cameraEye();
    bool hasPendingProbe = false;
    for (auto& [id, node] : graph_.nodes()) {
        if (node->renderVisible() && node->type() == SceneNode::Type::ReflectionProbe &&
            static_cast<const ReflectionProbeNode*>(node.get())->captureRequested()) {
            hasPendingProbe = true;
            break;
        }
    }

    struct LocalCand {
        LightNode* node;
        float distSq;
    };
    std::vector<LocalCand> local;

    for (auto& [id, node] : graph_.nodes()) {
        if (!node->renderVisible() || node->type() != SceneNode::Type::Light) continue;
        const SceneNode* p = node.get();
        bool visibleInTree = true;
        while (p && p->parent()) {
            p = p->parent();
            if (!p->renderVisible()) { visibleInTree = false; break; }
        }
        if (!visibleInTree || p != root) continue;

        auto* l = static_cast<LightNode*>(node.get());
        hasExplicitLight = true;

        const bool isLocalNonShadow = !l->castsShadow() &&
                                      l->kind() != LightNode::Kind::Directional &&
                                      l->range() > 0.0f;
        if (isLocalNonShadow) {
            const bromath::Vec3& c = l->color();
            if (l->intensity() <= 0.0f || std::max(c.x, std::max(c.y, c.z)) <= 0.0f) continue;
            const auto& m = l->worldMatrix();
            const Vec3 pos{m.at(0, 3), m.at(1, 3), m.at(2, 3)};
            if (cullingActive_ && !hasPendingProbe &&
                !bromath::fintersects(cameraFrustum_, bromath::Sphere{pos, l->range()})) {
                continue;
            }
            const Vec3 d = pos - eye;
            local.push_back({l, d.x * d.x + d.y * d.y + d.z * d.z});
        } else {
            if (out.size() < 32) out.push_back(l);
        }
    }

    // Sort local lights nearest-first and cap at 1024 (kSceneMaxLocalLights).
    std::sort(local.begin(), local.end(), [](const LocalCand& a, const LocalCand& b) {
        return a.distSq < b.distSq;
    });
    const size_t localCap = std::min<size_t>(local.size(), 1024);
    outLocal.reserve(localCap);
    for (size_t i = 0; i < localCap; ++i) outLocal.push_back(local[i].node);

    // The lit first, each side in the order met.
    const auto lit = [](const LightNode* l) {
        const bromath::Vec3& c = l->color();
        return l->intensity() > 0.0f && std::max(c.x, std::max(c.y, c.z)) > 0.0f;
    };
    const auto dark = std::stable_partition(out.begin(), out.end(), lit);
    return static_cast<int>(dark - out.begin());
}

void SceneRenderer::resolveBounceFrame(const std::array<double, 3>& sceneOrigin,
                                       double outAnchor[3], float outRT[3][3]) const {
    outAnchor[0] = outAnchor[1] = outAnchor[2] = 0.0;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) outRT[r][c] = (r == c) ? 1.0f : 0.0f;
    if (bounceFrameNodeId_ == 0) return;
    SceneNode* n = graph_.findById(bounceFrameNodeId_);
    if (!n) return;
    graph_.rebaseOrigins();
    float basis[3][3];
    n->worldTransformD(sceneOrigin, outAnchor, basis);
    // Extract orthonormal columns (c0, c1, c2) via Gram-Schmidt so any scale on
    // the node never skews the bounce voxel grid. Rows of R^T are c0, c1, c2.
    bromath::Vec3 c0{basis[0][0], basis[1][0], basis[2][0]};
    bromath::Vec3 c1{basis[0][1], basis[1][1], basis[2][1]};
    const float l0 = bromath::vlen(c0);
    if (l0 < 1e-6f) return;
    c0 = c0 * (1.0f / l0);
    c1 = c1 - c0 * bromath::vdot(c0, c1);
    const float l1 = bromath::vlen(c1);
    if (l1 < 1e-6f) return;
    c1 = c1 * (1.0f / l1);
    const bromath::Vec3 c2 = bromath::vcross(c0, c1);
    outRT[0][0] = c0.x; outRT[0][1] = c0.y; outRT[0][2] = c0.z;
    outRT[1][0] = c1.x; outRT[1][1] = c1.y; outRT[1][2] = c1.z;
    outRT[2][0] = c2.x; outRT[2][1] = c2.y; outRT[2][2] = c2.z;
}

void SceneRenderer::collectInteriorVolumes(std::vector<const InteriorVolumeNode*>& out) const {
    out.clear();
    const SceneNode* root = graph_.root();
    const bromath::Vec3 eye = graph_.cameraEye_;
    struct Entry {
        const InteriorVolumeNode* node;
        float volume;
    };
    std::vector<Entry> entries;
    for (auto& [id, node] : graph_.nodes()) {
        if (!node->renderVisible() || node->type() != SceneNode::Type::InteriorVolume) continue;
        const SceneNode* p = node.get();
        bool visibleInTree = true;
        while (p && p->parent()) {
            p = p->parent();
            if (!p->renderVisible()) { visibleInTree = false; break; }
        }
        if (!visibleInTree || p != root) continue;
        const auto* v = static_cast<const InteriorVolumeNode*>(node.get());
        const auto& m = v->worldMatrix();
        auto colLen = [&](int c) {
            return std::sqrt(m.at(0, c) * m.at(0, c) + m.at(1, c) * m.at(1, c) + m.at(2, c) * m.at(2, c));
        };
        const float sx = colLen(0), sy = colLen(1), sz = colLen(2);
        const bromath::Vec3 center{m.at(0, 3), m.at(1, 3), m.at(2, 3)};
        const float radius = 0.5f * std::sqrt(sx * sx + sy * sy + sz * sz) + v->blendDistance();
        const float dx = center.x - eye.x, dy = center.y - eye.y, dz = center.z - eye.z;
        const bool nearEye = (dx * dx + dy * dy + dz * dz) <= (radius + 2.0f) * (radius + 2.0f);
        if (!nearEye && cullingActive_) {
            const bromath::Vec3 ext{radius, radius, radius};
            const bromath::AABB3 box{center - ext, center + ext};
            if (!bromath::fintersects(cameraFrustum_, box)) continue;
        }
        entries.push_back({v, sx * sy * sz});
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.node->priority() != b.node->priority()) return a.node->priority() > b.node->priority();
        if (a.volume != b.volume) return a.volume < b.volume;
        return a.node->id() < b.node->id();
    });
    const size_t cap = std::min<size_t>(entries.size(), static_cast<size_t>(vk::kSceneMaxInteriorVolumes));
    out.reserve(cap);
    for (size_t i = 0; i < cap; ++i) out.push_back(entries[i].node);
}

double SceneRenderer::takeGpuMs(bool wait) {
    return vkBridge_ ? vkBridge_->takeGpuMs(wait) : -1.0;
}

double SceneRenderer::latestGpuMs() {
    return vkBridge_ ? vkBridge_->latestGpuMs() : -1.0;
}

bool SceneRenderer::blendedOverflowed() const { return vkBridge_ && vkBridge_->layersOverflowed(); }

bool SceneRenderer::lastRenderOverflowed() { return vkBridge_ && vkBridge_->lastRenderOverflowed(); }

bool SceneRenderer::timeGpuPasses(bool on) { return vk::SceneGpuTimer::timePasses(on); }

void SceneRenderer::countDraws() { vk::SceneDrawStats::enable(); }

bool SceneRenderer::drawCounts(std::vector<DrawCount>& out) {
    std::vector<vk::SceneDrawStats::Draw> draws;
    if (!vkBridge_ || !vkBridge_->drawCounts(draws)) return false;
    for (const auto& d : draws) out.push_back({d.nodeId, d.level, d.triangles, d.instances, d.translucent});
    return true;
}

// What a frame asks for (the shadow pages its depths name, the exposure's meter) is learnt on the GPU and
// read back this many frames later: until then a view that has just been drawn whole only seems finished.
namespace { constexpr int kReadBack = 4; }

void SceneRenderer::pendingWork(std::vector<std::string>& out) const {
    if (const int building = vk::pipeline_async::inFlight(); building > 0)
        out.push_back("pipelines: " + std::to_string(building) + " building");
    // (What the newest frame did not draw for them, built since or not: a
    // frame that waits for nothing ends it.)
    else if (cullStats_.pipelineSkips > 0)
        out.push_back("pipelines: " + std::to_string(cullStats_.pipelineSkips) + " draws skipped last frame");
    else if (hasMeshContent_ && wholeFrames_ < kReadBack)
        out.push_back("view: drawn " + std::to_string(wholeFrames_) + " times, what it asks for is not known yet");
    if (blendedOverflowed()) out.push_back("blended surfaces: more than there was room for");
    const CullStats& s = cullStats_;
    // (The world service and the shadow pages run under budgets that may
    // leave work queued for good; their queues count only where what waits
    // is seen: the world service's jobs by the largest error left, over a
    // pixel.)
    // (By kind, so what waits is named.)
    for (const CullStats::WorldKindQueue& q : s.worldKindQueued) {
        if (q.worstError <= 1.0f) continue;
        char buf[160];
        std::snprintf(buf, sizeof buf, "world service: %d %s jobs queued, the worst %.1f px off", q.queued,
                      q.name.c_str(), q.worstError);
        out.push_back(buf);
    }
    // (A tenth of a stop: what the eye does not see change.)
    if (hasMeshContent_ && exposure_.mode == ExposureSettings::Mode::Auto &&
        std::fabs(s.exposureEv - s.meteredEv) > 0.1f) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "exposure: %.2f EV from its meter", s.exposureEv - s.meteredEv);
        out.push_back(buf);
    }
    for (const auto& [kind, count] : pageWork_)
        if (count > 0) out.push_back(kind + ": " + std::to_string(count));
}

void SceneRenderer::setPageWork(const std::string& kind, int count) {
    for (auto& w : pageWork_)
        if (w.first == kind) { w.second = count; return; }
    if (count > 0) pageWork_.emplace_back(kind, count);
}

void SceneRenderer::settleAll(bool on) { WorldService::settleAll(on); }

void SceneRenderer::setAsyncShaders(bool on) { vk::pipeline_async::setAsync(on); }
bool SceneRenderer::asyncShaders() { return vk::pipeline_async::async(); }
SceneRenderer::ShaderWork SceneRenderer::shaderWork() {
    const vk::pipeline_async::Work w = vk::pipeline_async::work();
    return {w.pipelines, w.pipelineMs, w.stages, w.stageMs};
}

namespace {
SceneRenderer::ShaderSetSummary summaryOf(const vk::ShaderSetInfo& i) {
    SceneRenderer::ShaderSetSummary s;
    s.loaded = i.loaded;
    s.dir = i.dir;
    s.sources = i.sources;
    s.shaders = i.shaders;
    s.differing = i.differing;
    s.pipelines = i.pipelines;
    s.twinned = i.twinned;
    s.failed = i.failed;
    return s;
}
} // namespace

bool SceneRenderer::loadShaderSet(const std::string& dir, const std::unordered_map<std::string, std::string>& sources,
                                  ShaderSetSummary& out, std::string* error) {
    vk::ShaderSetInfo info;
    if (!vk::loadShaderSetB(dir, sources, &info, error)) return false;
    out = summaryOf(info);
    return true;
}

bool SceneRenderer::useShaderSet(int set) { return vk::useShaderSet(set); }
int SceneRenderer::shaderSet() { return vk::activeShaderSet(); }
SceneRenderer::ShaderSetSummary SceneRenderer::shaderSetSummary() { return summaryOf(vk::shaderSetInfo()); }

bool SceneRenderer::cpuPasses(std::vector<std::pair<std::string, double>>& steps) {
    vk::stalls::Spent& s = vk::stalls::spent();
    steps.clear();
    const int renders = s.renders;
    if (renders > 0)
        for (const auto& [name, ms] : s.steps) steps.emplace_back(name, ms / renders);
    s = {};
    return renders > 0;
}

bool SceneRenderer::gpuPasses(std::vector<std::pair<std::string, double>>& passes,
                              std::vector<std::pair<std::string, double>>& compute, bool& computed) {
    vk::SceneGpuTimer::Passes p, c;
    bool apart = false;
    if (!vkBridge_ || !vkBridge_->gpuPasses(p, c, apart)) return false;
    // (Added by name: a page's scenes summed, as perf.gpuFrameMs sums them.)
    const auto add = [](std::vector<std::pair<std::string, double>>& into, const vk::SceneGpuTimer::Passes& from) {
        for (const auto& [name, ms] : from) {
            auto it = std::find_if(into.begin(), into.end(), [&](const auto& e) { return e.first == name; });
            if (it != into.end())
                it->second += ms;
            else
                into.emplace_back(name, ms);
        }
    };
    add(passes, p);
    add(compute, c);
    computed = computed || apart;
    return true;
}

void SceneRenderer::render3D() {
    if (!defaultVulkanContext_) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOG_WARN("scene: no Vulkan context (bro-server) — the 3D pass is disabled for this process");
        }
        return;
    }
    if (!vkBridge_) {
        vkBridge_ = std::make_unique<vk::SceneVkBridge>(*defaultVulkanContext_);
        if (!vkBridge_->init()) {
            LOG_ERROR("scene: the Vulkan scene renderer failed to initialise; 3D content will not draw");
            vkBridge_.reset();
            return;
        }
    }

    std::optional<vk::stalls::Span> span;
    span.emplace("lights");
    graph_.rebaseOrigins();
    cullStats_ = CullStats{};
    cullingActive_ = frustumCullingEnabled_;
    if (cullingActive_)
        cameraFrustum_ = makeFrustum(bromath::mmul(graph_.projectionMatrix(), graph_.viewMatrix()));

    bool hasExplicitLight = false;
    frameLitLights_ = collectLights(frameLights_, frameLocalLights_, hasExplicitLight);
    if (!hasExplicitLight) {
        frameLights_.push_back(&implicitSun_);
        frameLitLights_ = 1;
    }
    collectInteriorVolumes(frameInteriorVolumes_);
    exposureDt_ = pendingExposureDt_;
    pendingExposureDt_ = 0.0f;
    // The camera's motion this frame, for the viewer's motion comfort.
    comfortTracker_.note(graph_.viewMatrix(), graph_.cameraEye(), exposureDt_);
    span.emplace("shadow plan");
    prepareShadows(frameLights_);
    span.reset();

    vkBridge_->setInspect(inspect_);
    hasMeshContent_ = vkBridge_->render3D(graph_, *this, cullStats_);
    wholeFrames_ = cullStats_.pipelineSkips > 0 || !hasMeshContent_ ? 0 : std::min(wholeFrames_ + 1, kReadBack);
}

bool SceneRenderer::inspectFrame(int image, std::vector<double>& stats, std::vector<uint8_t>& pixels) {
    stats.clear();
    pixels.clear();
    if (!vkBridge_) return false;
    const auto kind = image == 2 ? vk::ViewInspector::Image::Normals
                    : image == 1 ? vk::ViewInspector::Image::Change
                                 : vk::ViewInspector::Image::None;
    return vkBridge_->inspect(kind, stats, pixels);
}

bool SceneRenderer::readInspectSnapshot(std::vector<uint8_t>& outRgba, std::vector<float>& outDepth,
                                        int& outW, int& outH, vk::InspectCamera& outCam) {
    outRgba.clear();
    outDepth.clear();
    outW = outH = 0;
    return vkBridge_ && vkBridge_->readInspectSnapshot(outRgba, outDepth, outW, outH, outCam);
}

bool SceneRenderer::recordInspect(const std::string& path, int scale, std::string& err) {
    if (!vkBridge_) {
        err = "the scene has not rendered yet";
        return false;
    }
    return vkBridge_->recordInspect(path, scale, err);
}

bool SceneRenderer::keepInspect() { return vkBridge_ && vkBridge_->keepInspect(); }

uint64_t SceneRenderer::stopInspectRecording() { return vkBridge_ ? vkBridge_->stopInspectRecording() : 0; }

render::LayerImage SceneRenderer::outputImage() const {
    if (!vkBridge_ || !hasMeshContent_) return {};
    return vkBridge_->outputImage();
}

void SceneRenderer::releaseNodes(std::span<const uint32_t> ids) {
    if (vkBridge_) vkBridge_->releaseNodes(ids);
}

uint64_t SceneRenderer::renderSerial() const {
    return vkBridge_ ? vkBridge_->renderSerial() : 0;
}

std::vector<uint8_t> SceneRenderer::readTonemapPixelsRGBA(int& outW, int& outH) {
    if (vkBridge_) return vkBridge_->readTonemapPixelsRGBA(outW, outH);
    outW = outH = 0;
    return {};
}

bool SceneRenderer::copyTonemapToBuffer(render::ComputeBuffer& dst, int& outW, int& outH, std::string* err) {
    if (vkBridge_) return vkBridge_->copyTonemapToBuffer(dst, outW, outH, err);
    outW = outH = 0;
    if (err) *err = "scene renderer has no Vulkan bridge";
    return false;
}

bool SceneRenderer::compileVolumeModule(const std::string& module, const std::string& file,
                                        const std::vector<std::pair<std::string, std::string>>& modules,
                                        std::string& errOut,
                                        const std::vector<std::pair<std::string, double>>& knobs) {
    vk::KernelVolumeHook hook;
    return vk::compileKernelVolumeHook(module, file, modules, hook, errOut, knobs);
}

bool SceneRenderer::compileShaderModule(CustomShaderTarget target, const std::string& module, const std::string& file,
                                        const std::vector<std::pair<std::string, std::string>>& modules,
                                        bool& hasVertexOut, std::string& errOut,
                                        const std::vector<std::pair<std::string, double>>& knobs) {
    hasVertexOut = false;
    std::string key(1, static_cast<char>('0' + static_cast<int>(target)));
    for (const std::string* s : {&file, &module}) {
        key += '\x1f';
        key += *s;
    }
    for (const auto& [name, source] : modules) {
        key += '\x1e';
        key += name;
        key += '\x1f';
        key += source;
    }
    for (const auto& [name, value] : knobs) {
        key += '\x1d';
        key += name;
        key += '=';
        key += std::to_string(value);
    }
    if (const uint64_t rg = vk::kernelHookReloadGeneration()) {
        key += '\x1b';
        key += std::to_string(rg);
    }
    // Shaders read from the source tree, or set B's compiles: the engine's
    // sources change under the key, so nothing is remembered (as the stages).
    const bool remember = vk::shaderSourceDir().empty() && !vk::shader_sets::compilingSetB();
    if (auto it = shaderChecks_.find(key); remember && it != shaderChecks_.end()) {
        hasVertexOut = it->second.hasVertex;
        errOut = it->second.err;
        return it->second.ok;
    }
    ShaderCheck check;
    if (target == CustomShaderTarget::Volume) {
        check.ok = compileVolumeModule(module, file, modules, check.err, knobs);
    } else {
        // Every stage the hook may draw with starts at once; the check below
        // waits only for the two it takes.
        vk::warmMeshHook(target, module, file, modules, knobs);
        vk::KernelMeshHook hook;
        check.ok = vk::compileKernelMeshHook(target, module, file, modules, hook, check.err, knobs);
        check.hasVertex = check.ok && hook.hasVertex;
        check.hasVertexPos = check.ok && hook.hasVertexPos;
    }
    hasVertexOut = check.hasVertex;
    errOut = check.err;
    const bool ok = check.ok;
    if (!remember) return ok;
    if (shaderChecks_.size() >= 512) shaderChecks_.clear();
    shaderChecks_.emplace(std::move(key), std::move(check));
    return ok;
}

std::function<bool()> SceneRenderer::prepareShaderModule(CustomShaderTarget target, const std::string& module,
                                                         const std::string& file,
                                                         const std::vector<std::pair<std::string, std::string>>& modules,
                                                         const std::vector<std::pair<std::string, double>>& knobs) {
    if (target == CustomShaderTarget::Volume) return vk::prepareKernelVolumeHook(module, file, modules, knobs);
    return vk::prepareKernelMeshHook(target, module, file, modules, knobs);
}

void SceneRenderer::reloadShaders(const std::vector<std::pair<std::string, std::string>>& sources) {
    vk::bumpKernelHookReloadGeneration();
    shaderChecks_.clear();
    auto reloadState = [&sources](CustomShaderState& cs) {
        if (!cs.moduleFile.empty() && cs.moduleFile.front() != '<') {
            std::ifstream ifs(cs.moduleFile, std::ios::binary);
            if (ifs.good()) {
                std::ostringstream ss;
                ss << ifs.rdbuf();
                std::string diskSrc = ss.str();
                if (!diskSrc.empty()) cs.module = std::move(diskSrc);
            }
        }
        for (const auto& [name, src] : sources) {
            if (name == cs.moduleFile) cs.module = src;
            for (auto& m : cs.modules) {
                if (m.first == name) m.second = src;
            }
        }
        cs.bumpReloadGen();
    };
    for (const auto& [id, nodePtr] : graph_.nodes()) {
        SceneNode* n = nodePtr.get();
        if (!n) continue;
        if (n->type() == SceneNode::Type::Mesh) {
            auto* mn = static_cast<MeshNode*>(n);
            if (CustomShaderState* cs = mn->customShaderMut()) {
                reloadState(*cs);
                mn->bumpChangeGeneration();
                if (!mn->isVolume()) {
                    const auto target = mn->asSkinnedMesh() ? CustomShaderTarget::Skinned : CustomShaderTarget::Static;
                    vk::warmMeshHook(target, cs->module, cs->moduleFile, cs->modules, cs->knobs);
                }
            }
        } else if (n->type() == SceneNode::Type::InstancedMesh) {
            auto* imn = static_cast<InstancedMeshNode*>(n);
            bool anyReloaded = false;
            if (CustomShaderState* cs = imn->customShaderMut()) {
                reloadState(*cs);
                anyReloaded = true;
                vk::warmMeshHook(CustomShaderTarget::Instanced, cs->module, cs->moduleFile, cs->modules, cs->knobs);
            }
            for (auto& lod : imn->lodsMut()) {
                if (lod.customShader) {
                    reloadState(*lod.customShader);
                    anyReloaded = true;
                    vk::warmMeshHook(CustomShaderTarget::Instanced, lod.customShader->module,
                                     lod.customShader->moduleFile, lod.customShader->modules, lod.customShader->knobs);
                }
            }
            if (anyReloaded) imn->bumpChangeGeneration();
        }
    }
    invalidateShadowPages();
}

bool SceneRenderer::shaderStats(uint32_t nodeId, NodeShaderStats& out) {
    SceneNode* n = graph_.findById(nodeId);
    if (!n) return false;
    const CustomShaderState* cs = nullptr;
    const InstancedMeshNode* instLods = nullptr;
    bool isVolume = false;
    vk::MeshKind kind = vk::MeshKind::Static;
    if (n->type() == SceneNode::Type::Mesh) {
        auto* mn = static_cast<MeshNode*>(n);
        cs = mn->customShader();
        isVolume = mn->isVolume();
        if (SkinnedMeshNode* sk = mn->asSkinnedMesh(); sk && sk->skinReady()) {
            kind = vk::MeshKind::Skinned;
        }
    } else if (n->type() == SceneNode::Type::InstancedMesh) {
        auto* imn = static_cast<InstancedMeshNode*>(n);
        cs = imn->customShader();
        kind = vk::MeshKind::Instanced;
        if (imn->hasLods()) instLods = imn;
    }
    bool anyLodShader = false;
    if (instLods) {
        for (const auto& lod : instLods->lods()) {
            const CustomShaderState* lcs = lod.customShader ? lod.customShader.get() : cs;
            if (lcs && lcs->isModule()) {
                anyLodShader = true;
                break;
            }
        }
    }
    if ((!cs || !cs->isModule()) && !anyLodShader) return false;
    if (!vkBridge_ && defaultVulkanContext_) {
        vkBridge_ = std::make_unique<vk::SceneVkBridge>(*defaultVulkanContext_);
        if (!vkBridge_->init()) vkBridge_.reset();
    }
    vk::SceneMeshDrawer fallbackDrawer;
    auto query = [&](const CustomShaderState& state, NodeShaderStats& dst) -> bool {
        if (vkBridge_) return vkBridge_->shaderStats(state, kind, isVolume, dst);
        return fallbackDrawer.shaderStats(state, kind, isVolume, dst);
    };
    bool ok = false;
    if (cs && cs->isModule()) ok = query(*cs, out);
    if (instLods && anyLodShader) {
        out.lods.resize(instLods->lods().size());
        for (size_t i = 0; i < instLods->lods().size(); ++i) {
            const CustomShaderState* lcs =
                instLods->lods()[i].customShader ? instLods->lods()[i].customShader.get() : cs;
            if (lcs && lcs->isModule()) {
                if (query(*lcs, out.lods[i])) ok = true;
            }
        }
    }
    return ok;
}

std::vector<SceneNodeProbeResult> SceneRenderer::probe(int x, int y) {
    if (!prepareInspectFrame()) return {};
    return vkBridge_->probe(graph_, *this, x, y);
}

std::vector<SceneNodeProfileResult> SceneRenderer::profileShaders(int frames) {
    if (!prepareInspectFrame()) return {};
    return vkBridge_->profileShaders(graph_, *this, frames);
}

bool SceneRenderer::prepareInspectFrame() {
    if (!defaultVulkanContext_) return false;
    if (!vkBridge_) {
        vkBridge_ = std::make_unique<vk::SceneVkBridge>(*defaultVulkanContext_);
        if (!vkBridge_->init()) {
            vkBridge_.reset();
            return false;
        }
    }
    graph_.rebaseOrigins();
    cullStats_ = CullStats{};
    cullingActive_ = frustumCullingEnabled_;
    if (cullingActive_)
        cameraFrustum_ = makeFrustum(bromath::mmul(graph_.projectionMatrix(), graph_.viewMatrix()));
    bool hasExplicitLight = false;
    frameLitLights_ = collectLights(frameLights_, frameLocalLights_, hasExplicitLight);
    if (!hasExplicitLight) {
        frameLights_.push_back(&implicitSun_);
        frameLitLights_ = 1;
    }
    collectInteriorVolumes(frameInteriorVolumes_);
    prepareShadows(frameLights_);
    return true;
}

// --- Colour grading ---------------------------------------------------------

bool SceneRenderer::loadColorLUT(const std::string& path, int size, float amount) {
    broimage::Image img;
    if (!broimage::decode_file(path, img) || img.width <= 0 || img.height <= 0) {
        LOG_ERROR("loadColorLUT: failed to decode '%s'", path.c_str());
        return false;
    }
    const int n = size > 0 ? size : img.height;
    constexpr int kMaxLutSize = 256;
    if (n < 2 || n > kMaxLutSize || img.height != n ||
        static_cast<int64_t>(img.width) != static_cast<int64_t>(n) * n || img.channels <= 0 ||
        img.pixels.size() < static_cast<size_t>(img.width) * static_cast<size_t>(img.height) * static_cast<size_t>(img.channels)) {
        LOG_ERROR("loadColorLUT: '%s' is %dx%d (channels=%d), invalid for LUT size=%d", path.c_str(),
                  img.width, img.height, img.channels, n);
        return false;
    }

    const int ch = img.channels;
    std::vector<uint8_t> vox(static_cast<size_t>(n) * n * n * 4, 255);
    for (int b = 0; b < n; ++b) {
        for (int g = 0; g < n; ++g) {
            for (int r = 0; r < n; ++r) {
                const size_t src = (static_cast<size_t>(g) * img.width + static_cast<size_t>(b) * n + r) * ch;
                const size_t dst = ((static_cast<size_t>(b) * n + g) * static_cast<size_t>(n) + r) * 4;
                vox[dst + 0] = img.pixels[src + 0];
                vox[dst + 1] = ch > 1 ? img.pixels[src + 1] : img.pixels[src];
                vox[dst + 2] = ch > 2 ? img.pixels[src + 2] : img.pixels[src];
            }
        }
    }
    lutSize_ = n;
    lutAmount_ = amount < 0.0f ? 0.0f : amount;
    lutVoxels_ = std::move(vox);
    lutGeneration_ = nextResourceGeneration();
    return true;
}

void SceneRenderer::clearColorLUT() {
    lutSize_ = 0;
    lutVoxels_.clear();
    lutGeneration_ = nextResourceGeneration();
}

// --- Environment ------------------------------------------------------------

namespace {

// IEEE half from a float, round to nearest even. A finite value past the
// half range clamps to the largest half (65504), as GL's float upload did: an
// HDR sun brighter than that must stay the brightest texel, not become an
// infinity the bake sanitises to black, which darkens every mip it averages
// into and with them the whole diffuse and rough-specular environment
// lighting. Infinity and NaN stay what they are (the bake sanitises both).
uint16_t toHalf(float f) {
    uint32_t x;
    std::memcpy(&x, &f, sizeof(x));
    const uint32_t sign = (x >> 16) & 0x8000u;
    const uint32_t absx = x & 0x7FFFFFFFu;
    if (absx >= 0x7F800000u) return static_cast<uint16_t>(sign | 0x7C00u | (absx > 0x7F800000u ? 0x200u : 0u));
    if (absx >= 0x477FF000u) return static_cast<uint16_t>(sign | 0x7BFFu);   // rounds past 65504
    if (absx < 0x38800000u) {                                                 // subnormal or zero
        if (absx < 0x33000000u) return static_cast<uint16_t>(sign);
        const uint32_t mant = (absx & 0x7FFFFFu) | 0x800000u;
        const uint32_t shift = 126u - (absx >> 23);
        uint32_t h = mant >> shift;
        const uint32_t rem = mant & ((1u << shift) - 1u);
        const uint32_t half = 1u << (shift - 1u);
        if (rem > half || (rem == half && (h & 1u))) ++h;
        return static_cast<uint16_t>(sign | h);
    }
    uint32_t h = ((absx - 0x38000000u) >> 13);
    const uint32_t rem = absx & 0x1FFFu;
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1u))) ++h;
    return static_cast<uint16_t>(sign | h);
}

}  // namespace

bool SceneRenderer::loadEnvironment(const std::string& hdrPath) {
    if (hdrPath.empty()) {
        clearEnvironment();
        return true;
    }
    // Top-down float RGBA: row 0 is the +Y pole, which the bake's equirect
    // lookup (v = 0.5 - theta / pi) expects.
    broimage::ImageF32 hdr;
    std::string err;
    if (!broimage::decode_file_f32(hdrPath, hdr, &err) || hdr.width <= 0 || hdr.height <= 0) {
        LOG_ERROR("loadEnvironment: decoding '%s' failed: %s", hdrPath.c_str(), err.c_str());
        return false;
    }
    if (setEnvironmentPixels(hdr.pixels.data(), hdr.width, hdr.height, hdr.channels, hdrPath, err)) return true;
    LOG_ERROR("loadEnvironment: '%s' %s", hdrPath.c_str(), err.c_str());
    return false;
}

bool SceneRenderer::setEnvironmentPixels(const float* pixels, int width, int height, int channels,
                                         const std::string& name, std::string& err) {
    // The bake runs on the next frame; a panorama the device cannot hold as
    // one image is refused now, so the answer here is the bake's.
    if (defaultVulkanContext_) {
        const uint32_t maxDim = defaultVulkanContext_->deviceProperties().limits.maxImageDimension2D;
        if (static_cast<uint32_t>(width) > maxDim || static_cast<uint32_t>(height) > maxDim) {
            err = "is " + std::to_string(width) + "x" + std::to_string(height) + ", past the device's " +
                  std::to_string(maxDim) + " texel limit";
            return false;
        }
    }
    const size_t texels = static_cast<size_t>(width) * static_cast<size_t>(height);
    const int ch = channels;
    std::vector<uint16_t> half(texels * 4);
    for (size_t i = 0; i < texels; ++i) {
        const float* p = pixels + i * static_cast<size_t>(ch);
        half[i * 4 + 0] = toHalf(p[0]);
        half[i * 4 + 1] = toHalf(ch > 1 ? p[1] : p[0]);
        half[i * 4 + 2] = toHalf(ch > 2 ? p[2] : p[0]);
        half[i * 4 + 3] = 0x3C00u;   // 1.0
    }
    envPixels_ = std::move(half);
    envWidth_ = width;
    envHeight_ = height;
    envPath_ = name;
    envGeneration_ = nextResourceGeneration();
    return true;
}

void SceneRenderer::clearEnvironment() {
    envPath_.clear();
    envPixels_.clear();
    envWidth_ = envHeight_ = 0;
    envGeneration_ = nextResourceGeneration();
}

bool SceneRenderer::readAtmosphereTables(vk::AtmosphereTables& out) {
    return vkBridge_ && vkBridge_->readAtmosphereTables(out);
}

bool SceneRenderer::hasGpuRayWorld() const {
    return vkBridge_ && vkBridge_->hasGpuRayWorld();
}

int SceneRenderer::msaaSamplesInUse() const {
    return vkBridge_ ? vkBridge_->msaaSamplesFor(msaaSamples()) : 1;
}

bool SceneRenderer::exportGBufferToBuffers(const GBufferExportOutputs& outs, int& outW, int& outH, std::string* err) {
    if (!vkBridge_) {
        if (err) *err = "scene has no Vulkan renderer";
        return false;
    }
    return vkBridge_->exportGBufferToBuffers(outs, outW, outH, err);
}

render::VulkanCompute* SceneRenderer::vulkanCompute() const {
    if (vkBridge_) {
        if (auto* c = vkBridge_->vulkanCompute()) return c;
    }
    if (defaultVulkanContext_) {
        auto& c = defaultVulkanContext_->compute();
        if (c.available()) return &c;
    }
    return nullptr;
}

bool SceneRenderer::raycastBatchGpu(const double* origins, const float* dirs, const float* maxDists,
                                    size_t maxDistStride, size_t count, uint32_t mask, float* outHits9,
                                    render::ComputeBuffer* outGpuBuf) {
    raysAsked_ = true;
    return vkBridge_ && !rayWorldShort_ && vkBridge_->raycastBatch(origins, dirs, maxDists, maxDistStride, count, mask, outHits9, outGpuBuf);
}

bool SceneRenderer::raycastTensorGpu(const render::ComputeBuffer& originsBuf, uint32_t origCols,
                                     const render::ComputeBuffer& dirsBuf, uint32_t dirCols,
                                     const render::ComputeBuffer* maxDistBuf, float sharedMax, size_t count,
                                     uint32_t mask, bool maskValidW, render::ComputeBuffer& outBuf) {
    raysAsked_ = true;
    return vkBridge_ && !rayWorldShort_ && vkBridge_->raycastTensorGpu(originsBuf, origCols, dirsBuf, dirCols,
                                                    maxDistBuf, sharedMax, count, mask, maskValidW, outBuf);
}

uint64_t SceneRenderer::queueAsyncRays(std::span<const RtRayQueryDesc> rays, uint32_t mask) {
    return vkBridge_ ? vkBridge_->queueAsyncRays(rays, mask) : 0;
}

bool SceneRenderer::pollAsyncRays(uint64_t& outBatchId, std::vector<RtRayQueryHit>& outHits) {
    return vkBridge_ && vkBridge_->pollAsyncRays(outBatchId, outHits);
}


}  // namespace bro::scene
