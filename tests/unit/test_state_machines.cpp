// bro_state_model_test: Exhaustive deterministic state-space model checking for:
//   1. Vulkan timeline ticket retirement, present ordering, idle-frame coalescing,
//      and frame-arena deferred destruction (VulkanQueue + VulkanFrames).
//   2. DOM / CSS / Layout dirty-bit, mutationEpoch, flushLayoutForRead, and
//      paint-invalidation preservation invariants (Document + Element + StyleProxy).

#include "dom/document.h"
#include "dom/element.h"
#include "formal_failure.h"
#include "render/vulkan_context.h"
#include "render/vulkan_frames.h"
#include "render/vulkan_queue.h"
#include "test_app_permissions_conformance.h"
#include "test_direct_real_code_explorer.h"
#include "test_dom_cascade_oracle.h"
#include "test_rollback_netcode_oracle.h"
#include "test_scene_frame_graph_live_vk.h"
#include "test_scroll_layers_conformance.h"
#include "test_webgl_real_conformance.h"
#include "test_physics_determinism_oracle.h"
#include "test_text_bidi_oracle.h"
#include "test_damage_compositor_oracle.h"
#include "test_vulkan_protocol_model.h"
#include "test_vulkan_real_core_verify.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace bro;

namespace {

int gFailures = 0;

#define CHECK(cond)                                                                   \
    do {                                                                              \
        if (!(cond)) {                                                                \
            tellFormalFailure("state-machines", #cond, __FILE__, __LINE__);           \
            ++gFailures;                                                              \
        }                                                                             \
    } while (0)

struct SimpleMetrics : htmlayout::layout::TextMetrics {
    float measureWidth(std::string_view text, std::string_view, float fontSize, std::string_view) override {
        measureCalls++;
        return static_cast<float>(text.size()) * (fontSize * 0.5f);
    }
    float lineHeight(std::string_view, float fontSize, std::string_view) override {
        return fontSize * 1.2f;
    }
};

// -----------------------------------------------------------------------------
// Part 1: Exhaustive State-Space Model Checker for VulkanQueue + VulkanFrames +
//         VulkanSwapchain (with fault injection & concrete headless Vulkan replay)
// -----------------------------------------------------------------------------

void testVulkanTicketAndFrameArenaModelChecker() {
    std::cout << "[model-check] VulkanQueue + VulkanFrames dual-queue lifetime & driver-race protocol" << std::endl;
    {
        const vulkan_model::FramesFaults clean{};
        const auto res = vulkan_model::exploreVulkanFramesModel(clean, /*maxDepth=*/5);
        CHECK(res.safe);
        CHECK(res.statesVisited > 50000);
        CHECK(res.shutdownVerified == res.statesVisited);
        CHECK(vulkan_model::checkIdleDeferralProgressLiveness(clean));
        std::cout << "  verified " << res.statesVisited << " VulkanFrames states & shutdown trajectories" << std::endl;

        // Fault injection: every critical synchronization & retirement guard must catch a real bug!
        auto checkFaultCaught = [&](const char* name, vulkan_model::FramesFaults f) {
            const auto r = vulkan_model::exploreVulkanFramesModel(f, /*maxDepth=*/5);
            if (r.safe) {
                tellFormalFailure("state-machines", std::string("VulkanFrames fault not caught: ") + name);
                ++gFailures;
            } else {
                CHECK(!r.trace.empty());
            }
        };
        { vulkan_model::FramesFaults f; f.omit_wait_submitted = true; checkFaultCaught("omit_wait_submitted", f); }
        { vulkan_model::FramesFaults f; f.omit_shutdown_drain = true; checkFaultCaught("omit_shutdown_drain", f); }
        { vulkan_model::FramesFaults f; f.omit_reclaim_wait_submitted = true; checkFaultCaught("omit_reclaim_wait_submitted", f); }
        { vulkan_model::FramesFaults f; f.omit_compute_retire = true; checkFaultCaught("omit_compute_retire", f); }
        { vulkan_model::FramesFaults f; f.omit_seal_ticket = true; checkFaultCaught("omit_seal_ticket", f); }
        { vulkan_model::FramesFaults f; f.omit_active_slot_guard_in_reclaim = true; checkFaultCaught("omit_active_slot_guard_in_reclaim", f); }
        { vulkan_model::FramesFaults f; f.omit_deferred_retire_when_compute_unused = true; checkFaultCaught("omit_deferred_retire_when_compute_unused", f); }
        // Non-tautological liveness check for idle-frame pending_ guard
        {
            vulkan_model::FramesFaults f;
            f.omit_pending_empty_check = true;
            CHECK(!vulkan_model::checkIdleDeferralProgressLiveness(f));
        }
    }

    std::cout << "[model-check] VulkanSwapchain acquire/present/retire/abandon protocol" << std::endl;
    {
        const vulkan_model::SwapchainFaults clean{};
        const auto res4 = vulkan_model::exploreVulkanSwapchainModel<4>(clean, /*maxDepth=*/7);
        CHECK(res4.safe);
        CHECK(res4.statesVisited > 15000);
        CHECK(res4.shutdownVerified == res4.statesVisited);
        const auto res2 = vulkan_model::exploreVulkanSwapchainModel<2>(clean, /*maxDepth=*/6);
        CHECK(res2.safe);
        CHECK(res2.shutdownVerified == res2.statesVisited);
        std::cout << "  verified " << (res4.statesVisited + res2.statesVisited)
                  << " VulkanSwapchain states & cleanup trajectories" << std::endl;

        auto checkSwapFault = [&](const char* name, vulkan_model::SwapchainFaults f) {
            const auto r = vulkan_model::exploreVulkanSwapchainModel<2>(f, /*maxDepth=*/6);
            if (r.safe) {
                tellFormalFailure("state-machines", std::string("VulkanSwapchain fault not caught: ") + name);
                ++gFailures;
            } else {
                CHECK(!r.trace.empty());
            }
        };
        { vulkan_model::SwapchainFaults f; f.omit_wait_present_idle_on_retire = true; checkSwapFault("omit_wait_present_idle_on_retire", f); }
        { vulkan_model::SwapchainFaults f; f.omit_acquire_slot_wait = true; checkSwapFault("omit_acquire_slot_wait", f); }
        { vulkan_model::SwapchainFaults f; f.omit_acquire_wait_submitted = true; checkSwapFault("omit_acquire_wait_submitted", f); }
        { vulkan_model::SwapchainFaults f; f.omit_abandon_ticket = true; checkSwapFault("omit_abandon_ticket", f); }
        { vulkan_model::SwapchainFaults f; f.omit_abandon_zero_recreate_sem = true; checkSwapFault("omit_abandon_zero_recreate_sem", f); }
        { vulkan_model::SwapchainFaults f; f.omit_wait_presented_on_acquire = true; checkSwapFault("omit_wait_presented_on_acquire", f); }
        { vulkan_model::SwapchainFaults f; f.omit_cleanup_retired_swapchains = true; checkSwapFault("omit_cleanup_retired_swapchains", f); }
    }

    // Concrete headless VulkanContext + VulkanFrames + VulkanQueue replay across
    // multi-frame wraparound, frameEndHooks, idle-frame deferrals, async compute,
    // and reclaimCompleted(wait).
    render::VulkanContextConfig cfg;
    cfg.headless = true;
    render::VulkanContext ctx(cfg);
    if (ctx.init()) {
        auto& frames = ctx.frames();
        auto& queue = ctx.queue();
        int retiredResources = 0;
        int hookCalls = 0;

        auto hookId = frames.addFrameEndHook([&] {
            ++hookCalls;
            (void)frames.allocUpload(64);
        });

        std::vector<uint64_t> frameTickets;
        for (int f = 0; f < 6; ++f) {
            frames.beginFrame();
            VkCommandBuffer cmd = frames.beginCommands();
            uint64_t t = frames.submit(cmd);
            CHECK(t > 0);
            frameTickets.push_back(t);
            frames.defer([&, t] {
                // Must NEVER run before ticket `t` has completed on the GPU!
                CHECK(queue.isComplete(t));
                ++retiredResources;
            });
            if (render::VulkanQueue* comp = ctx.asyncComputeQueue()) {
                if (VkCommandBuffer ccmd = frames.beginComputeCommands()) {
                    uint64_t ct = frames.submitCompute(ccmd);
                    CHECK(ct > 0);
                    frames.defer([&, comp, ct] {
                        CHECK(comp->isComplete(ct));
                    });
                }
            }
        }
        frames.removeFrameEndHook(hookId);
        // Active slot (frame 5) and previous in-flight slot (frame 4) have not been
        // recycled yet, while earlier frames' async-compute work may still be in flight
        // in `retired_` until explicitly waited on.
        CHECK(retiredResources <= 4);
        CHECK(hookCalls == 5);
        CHECK(frames.reclaimCompleted(/*wait=*/true));
        CHECK(retiredResources >= 5);

        // Exercise reclaimCompleted(true) with an idle frame + deferred callback
        frames.beginFrame();
        int idleDeferred = 0;
        frames.defer([&] { ++idleDeferred; });
        CHECK(frames.reclaimCompleted(/*wait=*/true));
        CHECK(idleDeferred == 1);
        CHECK(retiredResources == 6);

        frames.shutdown();
        CHECK(retiredResources == 6);
    }
}

// -----------------------------------------------------------------------------
// Part 2: Deterministic Transition Verification for DOM/Layout Dirty-Bit & Epoch
// -----------------------------------------------------------------------------

void testDomLayoutDirtyBitStateMachine() {
    std::cout << "[model-check] DOM/CSS/Layout dirty-bit, mutationEpoch & flushLayoutForRead" << std::endl;
    SimpleMetrics metrics;

    dom::Document doc;
    doc.setMediaViewport(800.0f, 600.0f);
    doc.parse(
        "<html><head><style>"
        "  html, body, div { display: block; }"
        "  body { margin: 0; width: 800px; }"
        "  .box { width: 100px; height: 40px; color: rgb(10, 20, 30); }"
        "  .wide { width: 320px; }"
        "  @media (prefers-color-scheme: dark) { .box { width: 260px; } }"
        "</style></head>"
        "<body><div id='a' class='box'>hello</div><div id='b' class='box'>world</div></body></html>");

    // Simulate Engine::flushLayoutForRead
    auto flushLayoutForRead = [&]() {
        if (!doc.isDirty() || doc.layoutIsCurrent()) return false;
        doc.resolveStyles();
        bool laidOut = false;
        if (doc.isLayoutDirty() || doc.isStructureDirty() || !doc.layoutRoot()) {
            doc.performLayout(800.0f, 600.0f, metrics);
            laidOut = true;
        }
        doc.clearDirty();
        doc.markPaintDirty();
        doc.noteLayoutCurrent();
        return laidOut;
    };

    // Simulate full frame render pass (resolveStyles + conditional performLayout + clearDirty + noteLayoutCurrent)
    auto runFramePass = [&]() {
        if (!doc.isDirty() && doc.layoutRoot()) return false;
        doc.resolveStyles();
        if (doc.isLayoutDirty() || doc.isStructureDirty() || !doc.layoutRoot()) {
            doc.performLayout(800.0f, 600.0f, metrics);
        }
        doc.clearDirty();
        doc.noteLayoutCurrent();
        return true;
    };

    // Initial frame pass brings layout and paint to clean state
    CHECK(!doc.layoutRoot());
    CHECK(!doc.layoutIsCurrent());
    CHECK(runFramePass());
    CHECK(!doc.isDirty());
    CHECK(!doc.isLayoutDirty());
    CHECK(!doc.isStructureDirty());
    CHECK(doc.layoutIsCurrent());

    dom::Element* a = doc.getElementById("a");
    dom::Element* b = doc.getElementById("b");
    CHECK(a != nullptr && b != nullptr);
    CHECK(std::fabs(a->layoutBox().contentRect.width - 100.0f) < 1e-3f);

    // Transition 1: Paint-only inline style mutation (background-color)
    uint64_t epoch0 = doc.mutationEpoch();
    a->style().setProperty("background-color", "rgb(255, 0, 0)");
    CHECK(doc.mutationEpoch() > epoch0);
    CHECK(doc.isDirty());
    CHECK(!doc.isLayoutDirty());  // not layout-dirty prior to style diff!
    CHECK(!doc.layoutIsCurrent());

    // flushLayoutForRead on a paint-only mutation resolves styles, sees no layout
    // property changed, skips performLayout(), preserves isDirty() for paint,
    // and marks layoutIsCurrent() = true.
    uint64_t passesBefore = doc.perf().passes;
    CHECK(!flushLayoutForRead());
    CHECK(doc.perf().passes == passesBefore);
    CHECK(doc.layoutIsCurrent());
    CHECK(doc.isDirty());         // Paint invalidation MUST NOT be dropped!
    CHECK(!doc.isLayoutDirty());

    // A second flushLayoutForRead with no mutation in between is an immediate no-op.
    CHECK(!flushLayoutForRead());
    CHECK(doc.isDirty());

    // Frame pass consumes the paint dirty bit.
    CHECK(runFramePass());
    CHECK(!doc.isDirty());
    CHECK(doc.layoutIsCurrent());

    // Transition 2: Layout-affecting inline style mutation (width)
    a->style().setProperty("width", "250px");
    CHECK(doc.isDirty());
    CHECK(!doc.isLayoutDirty());  // style diff hasn't run yet
    CHECK(!doc.layoutIsCurrent());

    // flushLayoutForRead runs resolveStyles() -> promotes layoutDirty_ -> runs performLayout()
    // -> keeps isDirty() == true for paint -> sets layoutIsCurrent() == true.
    CHECK(flushLayoutForRead());
    CHECK(doc.perf().passes == passesBefore + 1);
    CHECK(std::fabs(a->layoutBox().contentRect.width - 250.0f) < 1e-3f);
    CHECK(doc.layoutIsCurrent());
    CHECK(doc.isDirty());         // Paint invalidation preserved for next frame!
    CHECK(!doc.isLayoutDirty());

    // Subsequent read in the same turn does not re-layout.
    CHECK(!flushLayoutForRead());
    CHECK(doc.perf().passes == passesBefore + 1);

    // Transition 3: Class mutation while paint is still pending from flushLayoutForRead
    b->setAttribute("class", "box wide");
    CHECK(!doc.layoutIsCurrent());
    CHECK(doc.isDirty());
    CHECK(flushLayoutForRead());
    CHECK(std::fabs(b->layoutBox().contentRect.width - 320.0f) < 1e-3f);
    CHECK(doc.isDirty());
    CHECK(runFramePass());
    CHECK(!doc.isDirty());

    // Transition 4: Structural mutation (appendChild / removeChild)
    dom::Element* c = doc.createElement("div");
    c->setAttribute("id", "c");
    c->setAttribute("class", "box wide");
    doc.body()->appendChild(c);
    CHECK(doc.isDirty());
    CHECK(doc.isLayoutDirty());
    CHECK(doc.isStructureDirty());
    CHECK(!doc.layoutIsCurrent());

    CHECK(flushLayoutForRead());
    CHECK(!doc.isStructureDirty());
    CHECK(doc.isDirty());
    CHECK(doc.layoutIsCurrent());
    CHECK(std::fabs(c->layoutBox().contentRect.width - 320.0f) < 1e-3f);
    CHECK(runFramePass());
    CHECK(!doc.isDirty());

    // Transition 5: Media query change (prefers-color-scheme: dark)
    doc.setMediaColorScheme("dark");
    CHECK(doc.mediaRestylePending());
    CHECK(doc.isDirty());
    CHECK(doc.isLayoutDirty());
    CHECK(!doc.layoutIsCurrent());

    // Even if mediaRestylePending is consumed early by matchMedia delivery
    // (doc.resolveStyles()), layoutDirty_ and !layoutIsCurrent() remain set!
    doc.resolveStyles();
    CHECK(!doc.mediaRestylePending());
    CHECK(doc.isDirty());
    CHECK(doc.isLayoutDirty());
    CHECK(!doc.layoutIsCurrent());

    a->style().removeProperty("width");
    CHECK(flushLayoutForRead());
    CHECK(std::fabs(a->layoutBox().contentRect.width - 260.0f) < 1e-3f);
    CHECK(doc.isDirty());
    CHECK(runFramePass());
    CHECK(!doc.isDirty());
    CHECK(doc.layoutIsCurrent());
}

}  // namespace

namespace bro {
int runRuntimeProtocolModelTests();
}

int main() {
    testVulkanTicketAndFrameArenaModelChecker();
    testDomLayoutDirtyBitStateMachine();
    gFailures += bro::runRuntimeProtocolModelTests();
    gFailures += bro::direct_explorer::runDirectRealCodeAndSceneGraphTests();
    gFailures += bro::dom_oracle::runDomCascadeInvalidationOracle();
    gFailures += bro::vulkan_real_core::runRealVulkan2DFrameCoreTests();
    gFailures += bro::perm_conformance::runAppPermissionsConformanceSuite();
    gFailures += bro::rollback_oracle::runRollbackNetcodeOracle();
    gFailures += bro::scene_fg_live_vk::runLiveSceneFrameGraphConformance();
    gFailures += bro::scroll_layers_conformance::runScrollLayerSetConformance();
    gFailures += bro::webgl_conformance::runWebGLRealConformance();
    gFailures += bro::physics_oracle::runPhysicsDeterminismOracle();
    gFailures += bro::text_bidi_oracle::runTextAndBidiOracle();
    gFailures += bro::damage_compositor_oracle::runDamageCompositorOracle();

    if (gFailures > 0) {
        std::cerr << "FAILED: " << gFailures << " check(s)" << std::endl;
        return 1;
    }
    std::cout << "bro_state_model_test: all checks passed" << std::endl;
    return 0;
}
