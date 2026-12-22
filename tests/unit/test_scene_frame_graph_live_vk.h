#pragma once

// Live Headless Vulkan 1.3 Conformance & Differential Oracle for SceneFrameGraph:
// Exercises the REAL production bro::scene::vk::SceneFrameGraph::run() against
// real Vulkan 1.3 dynamic rendering, MSAA resolves, layout transitions, same-layout
// RAW/WAW barriers, async-compute timeline joins, lazy setup mid-scope, and
// multi-frame layout carry-over with Vulkan Validation Layers enabled — asserting
// 1-for-1 differential parity against verifySceneFrameGraphPlan() and 0 validation errors.

#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"
#include "render/vulkan_util.h"
#include "scene/scene_graph.h"
#include "scene/scene_renderer.h"
#include "scene/vulkan/draw/scene_mesh_drawer.h"
#include "scene/vulkan/frame/scene_defaults.h"
#include "scene/vulkan/frame/scene_frame.h"
#include "scene/vulkan/frame/scene_frame_graph.h"
#include "scene/vulkan/frame/scene_frame_graph_verify.h"
#include "scene/vulkan/frame/scene_gpu_resources.h"
#include "scene/vulkan/frame/scene_targets.h"
#include "scene/vulkan/frame/scene_vk_allocator.h"
#include "scene/vulkan/frame/scene_vk_device.h"
#include "scene/vulkan/lighting/pass_deferred_light.h"
#include "scene/vulkan/lighting/scene_atmosphere.h"
#include "scene/vulkan/lighting/scene_bounce.h"
#include "scene/vulkan/lighting/scene_environment.h"
#include "scene/vulkan/lighting/scene_layers.h"
#include "scene/vulkan/rt/scene_ray_world.h"
#include "scene/vulkan/shadow/scene_caster_drawer.h"
#include "scene/vulkan/shadow/scene_shadow_pages.h"
#include "scene/vulkan/world/scene_world_service.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#ifdef VK_NO_PROTOTYPES
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char* pName);
#endif

namespace bro::scene_fg_live_vk {

using namespace bro::scene;
using namespace bro::scene::vk;

namespace detail {

class ScriptedScenePass final : public ScenePass {
public:
    using DeclareFn = std::function<void(const SceneFrame&, PassIO&)>;
    using RecordFn = std::function<void(SceneFrame&)>;

    ScriptedScenePass(std::string nm, DeclareFn decl, RecordFn rec, bool lazy = false)
        : name_(std::move(nm)), decl_(std::move(decl)), rec_(std::move(rec)), lazy_(lazy) {}

    const char* name() const override { return name_.c_str(); }
    bool lazySetup() const override { return lazy_; }
    bool setup(SceneGpu&) override {
        ++setupCalls;
        return true;
    }
    void resize(SceneGpu&, uint32_t w, uint32_t h) override {
        lastW = w;
        lastH = h;
    }
    bool active(const SceneFrame&) const override { return isActive; }
    void declare(const SceneFrame& frame, PassIO& io) const override {
        if (decl_) decl_(frame, io);
    }
    void record(SceneFrame& frame) override {
        ++recordCalls;
        if (rec_) rec_(frame);
    }
    void cleanup(SceneGpu&) override {}

    bool isActive = true;
    int setupCalls = 0;
    int recordCalls = 0;
    uint32_t lastW = 0;
    uint32_t lastH = 0;

private:
    std::string name_;
    DeclareFn decl_;
    RecordFn rec_;
    bool lazy_ = false;
};

struct LiveVkCmdFns {
    PFN_vkCmdClearAttachments clearAttachments = nullptr;
    PFN_vkCmdCopyImage copyImage = nullptr;
    PFN_vkCmdClearColorImage clearColorImage = nullptr;
};

inline LiveVkCmdFns loadLiveVkCmdFns(VkDevice dev) {
    LiveVkCmdFns f;
    f.clearAttachments = reinterpret_cast<PFN_vkCmdClearAttachments>(vkGetDeviceProcAddr(dev, "vkCmdClearAttachments"));
    f.copyImage = reinterpret_cast<PFN_vkCmdCopyImage>(vkGetDeviceProcAddr(dev, "vkCmdCopyImage"));
    f.clearColorImage = reinterpret_cast<PFN_vkCmdClearColorImage>(vkGetDeviceProcAddr(dev, "vkCmdClearColorImage"));
    return f;
}

inline void recordClearColorAttachment(const LiveVkCmdFns& fn, VkCommandBuffer cmd, uint32_t attIdx,
                                       float r, float g, float b, float a, uint32_t w, uint32_t h) {
    VkClearAttachment ca{};
    ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ca.colorAttachment = attIdx;
    ca.clearValue.color.float32[0] = r;
    ca.clearValue.color.float32[1] = g;
    ca.clearValue.color.float32[2] = b;
    ca.clearValue.color.float32[3] = a;
    VkClearRect cr{};
    cr.rect = {{0, 0}, {w, h}};
    cr.baseArrayLayer = 0;
    cr.layerCount = 1;
    fn.clearAttachments(cmd, 1, &ca, 1, &cr);
}

inline void recordCopyFullImage(const LiveVkCmdFns& fn, VkCommandBuffer cmd,
                                const SceneVkImage& src, const SceneVkImage& dst,
                                VkImageAspectFlags aspect, uint32_t w, uint32_t h) {
    VkImageCopy region{};
    region.srcSubresource = {aspect, 0, 0, 1};
    region.dstSubresource = {aspect, 0, 0, 1};
    region.extent = {w, h, 1};
    fn.copyImage(cmd, src.image, src.currentLayout, dst.image, dst.currentLayout, 1, &region);
}

inline void recordStandaloneColorPass(const SceneVkDevice& dev, const LiveVkCmdFns& fn, VkCommandBuffer cmd,
                                      const SceneVkImage& target, float r, float g, float b, float a,
                                      uint32_t w, uint32_t h, bool clear) {
    VkRenderingAttachmentInfo att{};
    att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    att.imageView = target.view;
    att.imageLayout = target.currentLayout;
    att.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.clearValue.color.float32[0] = r;
    att.clearValue.color.float32[1] = g;
    att.clearValue.color.float32[2] = b;
    att.clearValue.color.float32[3] = a;
    VkRenderingInfo info{};
    info.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    info.renderArea = {{0, 0}, {w, h}};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &att;
    dev.cmdBeginRendering(cmd, &info);
    if (!clear) {
        recordClearColorAttachment(fn, cmd, 0, r, g, b, a, w, h);
    }
    dev.cmdEndRendering(cmd);
}

inline FrameGraphVerifyConfig makeVerifyConfig(const SceneTargets& t, bool asyncActive) {
    FrameGraphVerifyConfig cfg;
    cfg.msaa = t.msaa();
    cfg.asyncComputeActive = asyncActive;
    cfg.emitSameLayoutBarriers = true;
    cfg.hdr = &t.hdr;
    cfg.hdrMsaa = t.msaa() ? &t.hdrMsaa : nullptr;
    cfg.depth = &t.depth;
    cfg.depthMsaa = t.msaa() ? &t.depthMsaa : nullptr;
    for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
        cfg.gbuffer.push_back(&t.gbuffer[i]);
        cfg.gbufferMsaa.push_back(t.msaa() ? &t.gbufferMsaa[i] : nullptr);
    }
    return cfg;
}

}  // namespace detail

inline int runLiveSceneFrameGraphConformance() {
    std::cout << "[scene-fg-live-vk] Live headless Vulkan SceneFrameGraph conformance & verifier parity" << std::endl;
    int failures = 0;
    auto chk = [&](bool cond, const char* expr, int line) {
        if (!cond) {
            std::cerr << "  FAIL [scene-fg-live-vk]: " << expr << " (line " << line << ")" << std::endl;
            ++failures;
        }
    };
#define SFG_CHECK(c) chk((c), #c, __LINE__)

    // 1. Verify fixed verifier catches intra-scope HdrScopeFeedback WITHOUT spurious scope close/reopen.
    {
        SceneVkImage hdr{}, depth{};
        hdr.image = reinterpret_cast<VkImage>(uintptr_t{0x101});
        depth.image = reinterpret_cast<VkImage>(uintptr_t{0x102});
        hdr.currentLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        depth.currentLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        FrameGraphVerifyConfig vcfg;
        vcfg.hdr = &hdr;
        vcfg.depth = &depth;
        std::vector<FrameGraphPassPlan> plan;
        {
            FrameGraphPassPlan p1;
            p1.name = "opaque_hdr";
            p1.io.hdr({false, false});
            plan.push_back(std::move(p1));
        }
        {
            FrameGraphPassPlan p2;
            p2.name = "bad_feedback_same_scope";
            p2.io.hdr({false, false});
            p2.io.colorTarget(hdr);
            plan.push_back(std::move(p2));
        }
        auto vr = verifySceneFrameGraphPlan(plan, vcfg);
        SFG_CHECK(!vr.ok);
        SFG_CHECK(vr.scopeOpens == 1 && vr.scopeCloses == 1);
        bool sawFeedback = false;
        for (const auto& h : vr.hazards) {
            if (h.kind == FrameGraphHazardKind::HdrScopeFeedback && h.image == &hdr) sawFeedback = true;
        }
        SFG_CHECK(sawFeedback);
    }

    // 2. Live headless Vulkan 1.3 execution of REAL SceneFrameGraph::run() + validation-layer checks.
    render::VulkanContextConfig vkCfg;
    vkCfg.headless = true;
    vkCfg.enableValidation = !render::getAvailableValidationLayers().empty();
    const uint32_t valErrorsBefore = render::vulkanValidationErrorCount();
    int schedulesVerified = 0;

    {
        render::VulkanContext ctx(vkCfg);
        if (!ctx.init()) {
            std::cout << "  [skip] headless Vulkan unavailable; ran SceneFrameGraph verifier regressions" << std::endl;
            return failures;
        }

        SceneVkDevice device(ctx);
        SFG_CHECK(device.init());
        const detail::LiveVkCmdFns vkFn = detail::loadLiveVkCmdFns(ctx.device());
        SFG_CHECK(vkFn.clearAttachments && vkFn.copyImage && vkFn.clearColorImage);
        SceneVkAllocator allocator(device);
        SceneTargets targets;
        SFG_CHECK(targets.setup(device, allocator));

        SceneDefaults defaults;
        SceneGpuResources resources(allocator);
        SceneMeshDrawer meshes;
        SceneEnvironment environment;
        SceneWorldService world;
        SceneAtmosphere atmosphere;
        SceneShadowPages shadows;
        SceneCasterDrawer casters;
        SceneDeferredLight deferred;
        SceneLayers layers;
        SceneBounce bounce;
        SceneRayWorld rt;
        SceneGpu gpu{device, allocator, defaults, targets, resources, meshes, environment,
                     world, atmosphere, shadows, casters, deferred, layers, bounce, rt};
        SceneGraph graph;
        SceneRenderer renderer(graph);

        constexpr uint32_t kW = 64, kH = 64;

        // Also allocate a real transfer-capable image to exercise real
        // TransferDst -> TransferDst same-layout WAW barriers under Vulkan Validation!
        SceneVkImage scratchImg{};
        SFG_CHECK(allocator.createImage(
            kW, kH, VK_FORMAT_R8G8B8A8_UNORM,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, scratchImg));

        auto runSchedule = [&](const char* label, VkSampleCountFlagBits samples, bool exerciseAsync, int numFrames,
                               bool includeLazyMidScope) {
            targets.ensure(allocator, kW, kH, kW, kH, samples, /*hdrOutput=*/false);
            SFG_CHECK(targets.valid());
            const bool msaa = targets.msaa();

            SceneFrameGraph fg;
            bool lazyTriggered = false;
            detail::ScriptedScenePass* lazyPassPtr = nullptr;

            // Pass 0: G-buffer opaque pass (opens gbuffer HdrScope, clears depth + 7 G-buffer targets)
            fg.add(std::make_unique<detail::ScriptedScenePass>(
                "gbuf_opaque",
                [](const SceneFrame&, PassIO& io) { io.hdr({/*gbuffer=*/true, /*readOnlyDepth=*/false}); },
                [vkFn, kW, kH](SceneFrame& f) {
                    detail::recordClearColorAttachment(vkFn, f.cmd, 0, 0.25f, 0.5f, 0.75f, 1.0f, kW, kH);
                }));

            // Pass 1 (optional): Lazy-setup pass inside same gbuffer scope (tests mid-scope close + setup + reopen)
            if (includeLazyMidScope) {
                auto lp = std::make_unique<detail::ScriptedScenePass>(
                    "gbuf_lazy_decal",
                    [](const SceneFrame&, PassIO& io) { io.hdr({true, false}); },
                    [vkFn, kW, kH](SceneFrame& f) {
                        detail::recordClearColorAttachment(vkFn, f.cmd, 1, 0.1f, 0.2f, 0.3f, 1.0f, kW, kH);
                    },
                    /*lazy=*/true);
                lp->isActive = false;
                lazyPassPtr = lp.get();
                fg.add(std::move(lp));
            }

            // Pass 2: Copy resolved depth -> depthSnapshot (tests HdrScope close + depth transfer barrier)
            fg.add(std::make_unique<detail::ScriptedScenePass>(
                "copy_depth_snapshot",
                [](const SceneFrame& f, PassIO& io) {
                    io.transferSrc(f.gpu.targets.depth);
                    io.transferDst(f.gpu.targets.depthSnapshot);
                },
                [vkFn, kW, kH](SceneFrame& f) {
                    detail::recordCopyFullImage(vkFn, f.cmd, f.gpu.targets.depth, f.gpu.targets.depthSnapshot,
                                                VK_IMAGE_ASPECT_DEPTH_BIT, kW, kH);
                }));

            // Pass 3 (optional): Async compute producer (uses computeStream())
            if (exerciseAsync) {
                fg.add(std::make_unique<detail::ScriptedScenePass>(
                    "async_compute_prep",
                    [](const SceneFrame&, PassIO&) {},
                    [](SceneFrame& f) {
                        VkCommandBuffer ccmd = f.computeStream();
                        render::cmdMemoryBarrier(ccmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                                 VK_ACCESS_SHADER_WRITE_BIT,
                                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                                 VK_ACCESS_SHADER_READ_BIT);
                    }));
            }

            // Pass 4: Deferred lighting (samples G-buffer + depthSnapshot, renders into hdr ColorTarget,
            // plus writes scratchImg via TransferDst vkCmdClearColorImage)
            fg.add(std::make_unique<detail::ScriptedScenePass>(
                "deferred_light",
                [exerciseAsync, &scratchImg](const SceneFrame& f, PassIO& io) {
                    if (exerciseAsync) io.readsCompute();
                    for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
                        io.sample(f.gpu.targets.gbuffer[i]);
                    }
                    io.sample(f.gpu.targets.depthSnapshot);
                    io.colorTarget(f.gpu.targets.hdr);
                    io.transferDst(scratchImg);
                },
                [vkFn, kW, kH, &scratchImg](SceneFrame& f) {
                    detail::recordStandaloneColorPass(f.gpu.device, vkFn, f.cmd, f.gpu.targets.hdr,
                                                      0.4f, 0.3f, 0.2f, 1.0f, kW, kH, /*clear=*/true);
                    VkClearColorValue cv{};
                    cv.float32[0] = 0.2f;
                    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    vkFn.clearColorImage(f.cmd, scratchImg.image, scratchImg.currentLayout, &cv, 1, &range);
                }));

            // Pass 5: Copy lit hdr -> colorSnapshot + TransferDst WAW on scratchImg
            // (exercises emitSameLayoutWriteBarrier(TransferDst, TransferDst) matching vkCmdClearColorImage!)
            fg.add(std::make_unique<detail::ScriptedScenePass>(
                "copy_color_and_transfer_waw",
                [&scratchImg](const SceneFrame& f, PassIO& io) {
                    io.transferSrc(f.gpu.targets.hdr);
                    io.transferDst(f.gpu.targets.colorSnapshot);
                    io.transferDst(scratchImg);
                },
                [vkFn, kW, kH, &scratchImg](SceneFrame& f) {
                    detail::recordCopyFullImage(vkFn, f.cmd, f.gpu.targets.hdr, f.gpu.targets.colorSnapshot,
                                                VK_IMAGE_ASPECT_COLOR_BIT, kW, kH);
                    VkClearColorValue cv{};
                    cv.float32[1] = 0.7f;
                    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                    vkFn.clearColorImage(f.cmd, scratchImg.image, scratchImg.currentLayout, &cv, 1, &range);
                }));

            // Pass 6: Transparent HDR pass (opens non-gbuffer HdrScope with readOnlyDepth=true,
            // sampling depthSnapshot + colorSnapshot + scratchImg while hdr/hdrMsaa is color target)
            fg.add(std::make_unique<detail::ScriptedScenePass>(
                "transparent_hdr",
                [&scratchImg](const SceneFrame& f, PassIO& io) {
                    io.hdr({/*gbuffer=*/false, /*readOnlyDepth=*/true});
                    io.sample(f.gpu.targets.depthSnapshot);
                    io.sample(f.gpu.targets.colorSnapshot);
                    io.sample(scratchImg);
                },
                [vkFn, kW, kH](SceneFrame& f) {
                    detail::recordClearColorAttachment(vkFn, f.cmd, 0, 0.9f, 0.1f, 0.1f, 0.5f, kW, kH);
                }));

            // Pass 7: PostFX tonemap (reads hdr Sampled -> writes postLdr ColorTarget)
            fg.add(std::make_unique<detail::ScriptedScenePass>(
                "postfx_tonemap",
                [](const SceneFrame& f, PassIO& io) {
                    io.sample(f.gpu.targets.hdr);
                    io.colorTarget(f.gpu.targets.postLdr);
                },
                [vkFn, kW, kH](SceneFrame& f) {
                    detail::recordStandaloneColorPass(f.gpu.device, vkFn, f.cmd, f.gpu.targets.postLdr,
                                                      0.6f, 0.6f, 0.6f, 1.0f, kW, kH, /*clear=*/true);
                }));

            // Pass 8: Overlay same-layout ColorTarget WAW on postLdr (exercises emitSameLayoutWriteBarrier!)
            fg.add(std::make_unique<detail::ScriptedScenePass>(
                "postfx_overlay_waw",
                [](const SceneFrame& f, PassIO& io) {
                    io.colorTarget(f.gpu.targets.postLdr);
                },
                [vkFn, kW, kH](SceneFrame& f) {
                    detail::recordStandaloneColorPass(f.gpu.device, vkFn, f.cmd, f.gpu.targets.postLdr,
                                                      0.8f, 0.8f, 0.8f, 1.0f, kW, kH, /*clear=*/false);
                }));

            // Pass 9: Final LDR pass (samples postLdr -> writes ldr ColorTarget)
            fg.add(std::make_unique<detail::ScriptedScenePass>(
                "final_ldr_fxaa",
                [](const SceneFrame& f, PassIO& io) {
                    io.sample(f.gpu.targets.postLdr);
                    io.colorTarget(f.gpu.targets.ldr);
                },
                [vkFn, kW, kH](SceneFrame& f) {
                    detail::recordStandaloneColorPass(f.gpu.device, vkFn, f.cmd, f.gpu.targets.ldr,
                                                      0.5f, 0.5f, 0.5f, 1.0f, kW, kH, /*clear=*/true);
                }));

            SFG_CHECK(fg.setup(gpu));
            fg.resize(gpu, kW, kH);

            for (int fi = 0; fi < numFrames; ++fi) {
                if (lazyPassPtr && fi == 1) {
                    lazyPassPtr->isActive = true;
                    lazyTriggered = true;
                }
                ctx.frames().beginFrame();
                VkCommandBuffer cmd = device.beginFrame();
                SFG_CHECK(cmd != VK_NULL_HANDLE);
                SceneFrame frame(cmd, gpu, graph, renderer);

                // Build matching FrameGraphPassPlan from the EXACT pre-run image layouts
                // and verify with verifySceneFrameGraphPlan BEFORE running real SceneFrameGraph::run()!
                const bool asyncActive = exerciseAsync && device.asyncCompute();
                FrameGraphVerifyConfig vcfg = detail::makeVerifyConfig(targets, asyncActive);
                std::vector<FrameGraphPassPlan> plan;
                auto addPlan = [&](const char* nm, auto declFn, bool consumesCompute = false) {
                    FrameGraphPassPlan p;
                    p.name = nm;
                    declFn(frame, p.io);
                    p.consumesComputeOutput = consumesCompute;
                    plan.push_back(std::move(p));
                };
                addPlan("gbuf_opaque", [](const SceneFrame&, PassIO& io) { io.hdr({true, false}); });
                if (lazyPassPtr && lazyPassPtr->isActive) {
                    addPlan("gbuf_lazy_decal", [](const SceneFrame&, PassIO& io) { io.hdr({true, false}); });
                }
                addPlan("copy_depth_snapshot", [](const SceneFrame& f, PassIO& io) {
                    io.transferSrc(f.gpu.targets.depth);
                    io.transferDst(f.gpu.targets.depthSnapshot);
                });
                if (exerciseAsync) addPlan("async_compute_prep", [](const SceneFrame&, PassIO&) {});
                addPlan("deferred_light", [exerciseAsync, &scratchImg](const SceneFrame& f, PassIO& io) {
                    if (exerciseAsync) io.readsCompute();
                    for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
                        io.sample(f.gpu.targets.gbuffer[i]);
                    }
                    io.sample(f.gpu.targets.depthSnapshot);
                    io.colorTarget(f.gpu.targets.hdr);
                    io.transferDst(scratchImg);
                }, exerciseAsync);
                addPlan("copy_color_and_transfer_waw", [&scratchImg](const SceneFrame& f, PassIO& io) {
                    io.transferSrc(f.gpu.targets.hdr);
                    io.transferDst(f.gpu.targets.colorSnapshot);
                    io.transferDst(scratchImg);
                });
                addPlan("transparent_hdr", [&scratchImg](const SceneFrame& f, PassIO& io) {
                    io.hdr({false, true});
                    io.sample(f.gpu.targets.depthSnapshot);
                    io.sample(f.gpu.targets.colorSnapshot);
                    io.sample(scratchImg);
                });
                addPlan("postfx_tonemap", [](const SceneFrame& f, PassIO& io) {
                    io.sample(f.gpu.targets.hdr);
                    io.colorTarget(f.gpu.targets.postLdr);
                });
                addPlan("postfx_overlay_waw", [](const SceneFrame& f, PassIO& io) {
                    io.colorTarget(f.gpu.targets.postLdr);
                });
                addPlan("final_ldr_fxaa", [](const SceneFrame& f, PassIO& io) {
                    io.sample(f.gpu.targets.postLdr);
                    io.colorTarget(f.gpu.targets.ldr);
                });

                FrameGraphVerifyResult vr = verifySceneFrameGraphPlan(plan, vcfg);
                SFG_CHECK(vr.ok);
                SFG_CHECK(vr.hazards.empty());
                SFG_CHECK(vr.scopeOpens == 2 && vr.scopeCloses == 2);
                SFG_CHECK(vr.sameLayoutBarriers == 2);  // TransferDst WAW + ColorTarget WAW!
                if (!vr.ok) {
                    for (const auto& h : vr.hazards) {
                        std::cerr << "  verifier hazard [" << label << " f=" << fi << "]: "
                                  << h.passName << ": " << h.detail << std::endl;
                    }
                }

                // Execute REAL SceneFrameGraph::run() on real Vulkan 1.3 command buffer!
                fg.run(frame);
                if (asyncActive) {
                    SFG_CHECK(frame.computeJoined);
                }
                SFG_CHECK(device.submitFrame(frame.cmd));
                fg.submitted(gpu, device.lastFrameTicket());
                SFG_CHECK(ctx.queue().wait(device.lastFrameTicket(), 5000000000ULL));

                // Differential layout parity: EVERY real SceneVkImage::currentLayout must match
                // verifySceneFrameGraphPlan's finalLayouts!
                auto checkLayout = [&](const SceneVkImage& img) {
                    auto it = vr.finalLayouts.find(&img);
                    SFG_CHECK(it != vr.finalLayouts.end() && it->second == img.currentLayout);
                };
                checkLayout(targets.hdr);
                checkLayout(targets.depth);
                checkLayout(targets.depthSnapshot);
                checkLayout(targets.colorSnapshot);
                checkLayout(targets.postLdr);
                checkLayout(targets.ldr);
                checkLayout(scratchImg);
                for (uint32_t i = 0; i < SceneTargets::kGBufferCount; ++i) {
                    checkLayout(targets.gbuffer[i]);
                    if (msaa) checkLayout(targets.gbufferMsaa[i]);
                }
                if (msaa) {
                    checkLayout(targets.hdrMsaa);
                    checkLayout(targets.depthMsaa);
                }
                ++schedulesVerified;
            }
            if (includeLazyMidScope) {
                SFG_CHECK(lazyTriggered && lazyPassPtr && lazyPassPtr->setupCalls == 1 &&
                          lazyPassPtr->lastW == kW && lazyPassPtr->lastH == kH &&
                          lazyPassPtr->recordCalls == numFrames - 1);
            }
            fg.cleanup(gpu);
            device.waitIdle();
        };

        // Schedule 1: 1x MSAA full deferred + depthSnapshot + readOnlyDepth + PostFX WAW + copy
        runSchedule("1x_deferred_postfx", VK_SAMPLE_COUNT_1_BIT, /*exerciseAsync=*/false, /*numFrames=*/2, false);

        // Schedule 2: 4x MSAA (or max supported > 1) full resolve pipeline
        const VkSampleCountFlagBits msaaSamples = targets.supportedSamples(4);
        if (msaaSamples != VK_SAMPLE_COUNT_1_BIT) {
            runSchedule("msaa_deferred_resolve", msaaSamples, /*exerciseAsync=*/false, /*numFrames=*/2, false);
        }

        // Schedule 3: Async-compute timeline split & join
        runSchedule("async_compute_join", VK_SAMPLE_COUNT_1_BIT, /*exerciseAsync=*/true, /*numFrames=*/2, false);

        // Schedule 4: 3-frame steady-state + lazy-setup pass activating mid-HdrScope
        runSchedule("multiframe_lazy_scope", VK_SAMPLE_COUNT_1_BIT, /*exerciseAsync=*/false, /*numFrames=*/3, true);

        allocator.destroyImage(scratchImg);
        targets.cleanup(allocator);
        device.shutdown();
    }

    // Check 0 Vulkan validation errors AFTER ~VulkanContext() / vkDestroyDevice!
    const uint32_t valErrorsAfter = render::vulkanValidationErrorCount();
    SFG_CHECK(valErrorsAfter == valErrorsBefore);
    std::cout << "  verified " << schedulesVerified
              << " live Vulkan SceneFrameGraph frames (validation errors=" << (valErrorsAfter - valErrorsBefore)
              << ")" << std::endl;

#undef SFG_CHECK
    return failures;
}

}  // namespace bro::scene_fg_live_vk
