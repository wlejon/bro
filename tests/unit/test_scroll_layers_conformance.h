#pragma once

// Direct Real-Code ScrollLayerSet + SkiaRenderer Lifecycle Conformance Suite:
// Exercises the REAL production bro::engine::ScrollLayerSet end-to-end with a
// real SkiaRenderer (backed by headless SkiaGpu/Vulkan when available, else
// CPU Skia):
//   1. Content + multi-piece recording, real replay() + afterSubmit publication,
//      Shown parts, empty-command null-picture contract, rasters() & generation.
//   2. evenPhase [0, 2) parity, even vs odd device-pixel scrollTo (rasterDue),
//      fractional device-pixel & out-of-window rejection, and replay re-raster.
//   3. Live-scroll shown() vs stale-pass shown() ordering before replay().
//   4. Piece trimming, out-of-order piece rejection, entry-change invalidation,
//      and dropped-layer garbage collection on endPass().
//   5. Scrollbar thumbs (setThumb): vertical & horizontal caching, mutation
//      re-raster, removal clearing ThumbShown::picture + generation bump.
//   6. Fixed-axis clip movement invalidation, paintEpoch dirty stamping,
//      nestedScroller scrollTo gating, NaN/Inf/scale<=0 guards, multi-DPI
//      transitions (1.0x -> 1.25x -> 1.5x -> 2.0x), and 0 Vulkan validation errors.

#include "dom/document.h"
#include "dom/element.h"
#include "engine/scroll_layers.h"
#include "render/recording_renderer.h"
#include "render/skia_backend.h"
#include "render/skia_gpu.h"
#include "render/vulkan_context.h"
#include "render/vulkan_debug.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <vector>

namespace bro::scroll_layers_conformance {

inline int runScrollLayerSetConformance() {
    std::cout << "[scroll-layers] Real ScrollLayerSet + SkiaRenderer lifecycle & parity conformance" << std::endl;
    int failures = 0;
    auto chk = [&](bool cond, const char* expr, int line) {
        if (!cond) {
            std::cerr << "  FAIL [scroll-layers]: " << expr << " (line " << line << ")" << std::endl;
            ++failures;
        }
    };
#define SL_CHECK(c) chk((c), #c, __LINE__)

    // 1. Pure mathematical invariants on phase() and evenPhase() across scales & negative coords.
    for (float scale : {1.0f, 1.25f, 1.5f, 2.0f, 3.0f}) {
        for (int i = -40; i <= 40; ++i) {
            const float css = static_cast<float>(i) * 0.37f;
            const float p = engine::ScrollLayerSet::phase(css, scale);
            const float ep = engine::ScrollLayerSet::evenPhase(css, scale);
            SL_CHECK(p >= -1e-5f && p < 1.0f + 1e-5f);
            SL_CHECK(ep >= -1e-5f && ep < 2.0f + 1e-5f);
            // Shifting by 2 device pixels preserves evenPhase identically (up to fp rounding).
            const float ep2 = engine::ScrollLayerSet::evenPhase(css + 2.0f / scale, scale);
            SL_CHECK(std::fabs(ep - ep2) < 1e-3f || std::fabs(std::fabs(ep - ep2) - 2.0f) < 1e-3f);
            // Shifting by 1 device pixel changes evenPhase by 1 mod 2.
            const float ep1 = engine::ScrollLayerSet::evenPhase(css + 1.0f / scale, scale);
            const float diff1 = std::fabs(ep1 - ep);
            SL_CHECK(std::fabs(diff1 - 1.0f) < 1e-3f);
        }
    }

    // 2. Stand up real headless VulkanContext + SkiaGpu + SkiaRenderer (0 validation errors).
    render::VulkanContextConfig vkCfg;
    vkCfg.headless = true;
    vkCfg.enableValidation = !render::getAvailableValidationLayers().empty();
    const uint32_t valErrorsBefore = render::vulkanValidationErrorCount();
    bool gpuActive = false;

    {
        render::VulkanContext vkCtx(vkCfg);
        std::unique_ptr<render::SkiaGpu> skiaGpu;
        render::SkiaRenderer renderer;
        if (vkCtx.init()) {
            skiaGpu = std::make_unique<render::SkiaGpu>(vkCtx);
            if (skiaGpu->init()) {
                renderer.setGpu(skiaGpu.get());
                gpuActive = true;
            }
        }

        dom::Document doc;
        doc.parse("<!doctype html><html><body><div id='sc1'></div><div id='sc2'></div></body></html>");
        dom::Element* sc1 = doc.getElementById("sc1");
        dom::Element* sc2 = doc.getElementById("sc2");
        SL_CHECK(sc1 != nullptr && sc2 != nullptr);
        const uint32_t id1 = sc1->nodeId();
        const uint32_t id2 = sc2->nodeId();

        engine::ScrollLayerSet layers(/*pass=*/0);
        SL_CHECK(layers.scrollLayerPass() == 0);
        SL_CHECK(layers.size() == 0);

        auto makePlace = [](float scrollX, float scrollY, float scale, bool scrollsX = false, bool scrollsY = true) {
            layout::ScrollLayerPlace p;
            p.contentX = 10.0f;
            p.contentY = 20.0f;
            p.viewX = scrollX;
            p.viewY = scrollY;
            p.viewW = 120.0f;
            p.viewH = 80.0f;
            p.scrollX = scrollX;
            p.scrollY = scrollY;
            p.snapScale = scale;
            p.clipX = 10.0f;
            p.clipY = 20.0f;
            p.clipW = 120.0f;
            p.clipH = 80.0f;
            p.scrollsX = scrollsX;
            p.scrollsY = scrollsY;
            return p;
        };

        auto recordFillRect = [&](render::CommandBuffer* buf, float x, float y, float w, float h, bromath::Color c) {
            render::RecordingRenderer rr(buf, &renderer);
            rr.fillRect(x, y, w, h, c);
        };

        auto replayFrame = [&](float scale) {
            renderer.setDeviceScale(scale);
            renderer.beginFrame(256, 256);
            layers.replay(&renderer);
            renderer.endFrame();
        };

        // 2a. Record sc1 with non-empty content, empty piece 0, non-empty piece 1, and a vertical thumb.
        dom::Element::advancePaintEpoch();
        renderer.setDeviceScale(1.0f);
        layers.beginPass();
        auto rec0 = layers.beginScrollLayer(sc1, makePlace(0.0f, 100.0f, 1.0f), /*mayReuse=*/true);
        SL_CHECK(!rec0.reuse && rec0.buffer != nullptr);
        SL_CHECK(std::fabs(rec0.winX - (-engine::ScrollLayerSet::kMargin)) < 1e-3f);
        SL_CHECK(std::fabs(rec0.winY - (100.0f - engine::ScrollLayerSet::kMargin)) < 1e-3f);
        recordFillRect(rec0.buffer, 0, 100, 60, 40, bromath::Color{1.0f, 0.2f, 0.2f, 1.0f});
        layers.endScrollLayer(sc1, /*reusable=*/true);

        // Piece 0: intentionally empty CommandBuffer -> must publish null picture!
        auto p0 = layers.beginScrollPiece(sc1, 0, {101u}, /*mayReuse=*/true);
        SL_CHECK(!p0.reuse && p0.buffer != nullptr);
        layers.endScrollPiece(sc1, 0, /*reusable=*/true);

        // Out-of-order piece index 2 before 1 must be rejected cleanly.
        auto pBad = layers.beginScrollPiece(sc1, 2, {103u}, /*mayReuse=*/true);
        SL_CHECK(pBad.buffer == nullptr);

        // Piece 1: non-empty CommandBuffer -> must publish non-null GPU image when gpuActive.
        auto p1 = layers.beginScrollPiece(sc1, 1, {102u}, /*mayReuse=*/true);
        SL_CHECK(!p1.reuse && p1.buffer != nullptr);
        recordFillRect(p1.buffer, 10, 110, 30, 20, bromath::Color{0.2f, 0.8f, 0.2f, 1.0f});
        layers.endScrollPiece(sc1, 1, /*reusable=*/true);

        layers.setThumb(id1, /*axis=*/0, 8.0f, 30.0f, 112.0f, 400.0f, 50.0f, bromath::Color{0.5f, 0.5f, 0.5f, 0.9f});
        layers.setThumb(id1, /*axis=*/1, 30.0f, 8.0f, 72.0f, 300.0f, 60.0f, bromath::Color{0.4f, 0.6f, 0.8f, 0.9f});

        // Also record sc2 so we can test endPass() layer drop later.
        auto rec2 = layers.beginScrollLayer(sc2, makePlace(0.0f, 0.0f, 1.0f), true);
        SL_CHECK(rec2.buffer != nullptr);
        recordFillRect(rec2.buffer, 0, 0, 20, 20, bromath::Color{0.1f, 0.1f, 0.9f, 1.0f});
        layers.endScrollLayer(sc2, true);
        layers.endPass();

        SL_CHECK(layers.size() == 2 && layers.placed(id1) && layers.placed(id2));
        // Before replay(), nothing is published yet.
        engine::ScrollLayerSet::Shown sh;
        SL_CHECK(!layers.shown(id1, sh));

        // Verify afterSubmit deferred publication ordering:
        // Between layers.replay(&renderer) and renderer.endFrame(), newly drawn GPU
        // pictures must NOT be published yet; endFrame() drains afterSubmit and publishes them!
        const uint64_t r0 = layers.rasters();
        renderer.setDeviceScale(1.0f);
        renderer.beginFrame(256, 256);
        layers.replay(&renderer);
        if (gpuActive) {
            SL_CHECK(!layers.shown(id1, sh));
        }
        renderer.endFrame();
        const uint64_t r1 = layers.rasters();
        // sc1 has 2 non-empty parts (content + piece 1), sc2 has 1 non-empty part -> 3 part rasters.
        SL_CHECK(r1 - r0 == 3);
        SL_CHECK(layers.shown(id1, sh));
        SL_CHECK(sh.parts.size() == 3);
        SL_CHECK(sh.generation == 1);
        SL_CHECK(std::fabs(sh.scrollY - 100.0f) < 1e-3f);
        SL_CHECK(!sh.parts[1].gpu);  // Empty piece 0 has null picture!
        if (gpuActive) {
            SL_CHECK(static_cast<bool>(sh.parts[0].gpu));
            SL_CHECK(static_cast<bool>(sh.parts[2].gpu));
            SL_CHECK(static_cast<bool>(sh.thumbs[0].picture.gpu));
            SL_CHECK(static_cast<bool>(sh.thumbs[1].picture.gpu));
        }

        // 2b. scrollTo invariants: NaN/Inf/scale<=0 rejected; fractional rejected;
        //     even pixel move -> rasterDue=false (0 re-rasters); odd pixel move -> rasterDue=true (re-rasters!).
        bool due = false;
        SL_CHECK(!layers.scrollTo(sc1, std::numeric_limits<float>::quiet_NaN(), 100.0f, 1.0f, &due));
        SL_CHECK(!layers.scrollTo(sc1, 0.0f, std::numeric_limits<float>::infinity(), 1.0f, &due));
        SL_CHECK(!layers.scrollTo(sc1, 0.0f, 100.0f, 0.0f, &due));
        SL_CHECK(!layers.scrollTo(sc1, 0.0f, 100.0f, 2.0f, &due));  // scale mismatch!
        SL_CHECK(!layers.scrollTo(sc1, 0.0f, 100.5f, 1.0f, &due));  // fractional device px!
        SL_CHECK(!layers.scrollTo(sc1, 0.0f, 100.0f + engine::ScrollLayerSet::kMargin + 4.0f, 1.0f, &due));  // outside window!

        due = false;
        SL_CHECK(layers.scrollTo(sc1, 0.0f, 104.0f, 1.0f, &due));  // +4 px (even!)
        SL_CHECK(!due);
        SL_CHECK(layers.shown(id1, sh) && std::fabs(sh.scrollY - 104.0f) < 1e-3f);
        const uint64_t genBeforeEven = sh.generation;
        replayFrame(1.0f);
        SL_CHECK(layers.rasters() == r1);  // ZERO re-rasters on even whole-pixel scroll!
        SL_CHECK(layers.shown(id1, sh) && sh.generation == genBeforeEven);

        due = false;
        SL_CHECK(layers.scrollTo(sc1, 0.0f, 105.0f, 1.0f, &due));  // +5 px (odd parity!)
        SL_CHECK(due);
        SL_CHECK(layers.shown(id1, sh) && std::fabs(sh.scrollY - 105.0f) < 1e-3f);
        const float phaseBeforeOdd = sh.phaseY;
        replayFrame(1.0f);
        // sc1's 2 non-empty parts re-raster for the new evenPhase parity (sc2 untouched!).
        SL_CHECK(layers.rasters() == r1 + 2);
        SL_CHECK(layers.shown(id1, sh) && sh.generation == genBeforeEven + 1);
        SL_CHECK(std::fabs(std::fabs(sh.phaseY - phaseBeforeOdd) - 1.0f) < 1e-3f);

        // 2c. Reuse pass + piece trimming + dropped layer GC (sc2 omitted) + stale-pass shown() check!
        const uint64_t rBeforeTrim = layers.rasters();
        layers.beginPass();
        auto recReuse = layers.beginScrollLayer(sc1, makePlace(0.0f, 109.0f, 1.0f), /*mayReuse=*/true);
        SL_CHECK(recReuse.reuse);  // still inside window, same grid, clean paintStamp!
        layers.endScrollLayer(sc1, true);
        // Keep only piece 0 with CHANGED entries -> invalidates piece 0 only, and endPass trims piece 1!
        auto p0New = layers.beginScrollPiece(sc1, 0, {999u}, /*mayReuse=*/true);
        SL_CHECK(!p0New.reuse);
        recordFillRect(p0New.buffer, 0, 105, 16, 16, bromath::Color{0.9f, 0.9f, 0.1f, 1.0f});
        layers.endScrollPiece(sc1, 0, true);
        // Keep identical vertical & horizontal thumbs so we can verify thumb caching,
        // mutation re-raster, and isolated removal cleanly below.
        layers.setThumb(id1, 0, 8.0f, 30.0f, 112.0f, 400.0f, 50.0f, bromath::Color{0.5f, 0.5f, 0.5f, 0.9f});
        layers.setThumb(id1, 1, 30.0f, 8.0f, 72.0f, 300.0f, 60.0f, bromath::Color{0.4f, 0.6f, 0.8f, 0.9f});
        // Do NOT record sc2 -> endPass() must drop sc2!
        layers.endPass();

        SL_CHECK(layers.size() == 1 && layers.placed(id1) && !layers.placed(id2));
        SL_CHECK(!layers.shown(id2, sh));
        // Before replay(), shown(id1) is from the previous pass (shownPasses != passes),
        // so it must still report the previous pass's scroll (100.0f), NOT live 109.0f!
        SL_CHECK(layers.shown(id1, sh) && std::fabs(sh.scrollY - 100.0f) < 1e-3f);

        replayFrame(1.0f);
        // Piece 0 was recorded (1 raster), content reused on same even parity (109-105=4 even -> 0 rasters)!
        SL_CHECK(layers.rasters() == rBeforeTrim + 1);
        SL_CHECK(layers.shown(id1, sh));
        SL_CHECK(sh.parts.size() == 2);  // Trimmed from 3 -> 2!
        SL_CHECK(std::fabs(sh.scrollY - 109.0f) < 1e-3f);
        const uint64_t genAfterTrim = sh.generation;

        // 2c-ii. Isolated setThumb lifecycle on pure-reuse passes (0 part changes):
        //   (1) Unchanged vertical + horizontal thumbs -> 0 rasters, generation UNCHANGED!
        const uint64_t rThumbPre = layers.rasters();
        layers.beginPass();
        auto rThumbSame = layers.beginScrollLayer(sc1, makePlace(0.0f, 109.0f, 1.0f), true);
        SL_CHECK(rThumbSame.reuse);
        layers.endScrollLayer(sc1, true);
        auto p0Same = layers.beginScrollPiece(sc1, 0, {999u}, true);
        SL_CHECK(p0Same.reuse);
        layers.endScrollPiece(sc1, 0, true);
        layers.setThumb(id1, 0, 8.0f, 30.0f, 112.0f, 400.0f, 50.0f, bromath::Color{0.5f, 0.5f, 0.5f, 0.9f});
        layers.setThumb(id1, 1, 30.0f, 8.0f, 72.0f, 300.0f, 60.0f, bromath::Color{0.4f, 0.6f, 0.8f, 0.9f});
        layers.endPass();
        replayFrame(1.0f);
        SL_CHECK(layers.rasters() == rThumbPre);
        SL_CHECK(layers.shown(id1, sh) && sh.generation == genAfterTrim);

        //   (2) Mutated horizontal thumb color & size -> generation increments, picture updated!
        layers.beginPass();
        auto rThumbMut = layers.beginScrollLayer(sc1, makePlace(0.0f, 109.0f, 1.0f), true);
        SL_CHECK(rThumbMut.reuse);
        layers.endScrollLayer(sc1, true);
        auto p0Mut = layers.beginScrollPiece(sc1, 0, {999u}, true);
        SL_CHECK(p0Mut.reuse);
        layers.endScrollPiece(sc1, 0, true);
        layers.setThumb(id1, 0, 8.0f, 30.0f, 112.0f, 400.0f, 50.0f, bromath::Color{0.5f, 0.5f, 0.5f, 0.9f});
        layers.setThumb(id1, 1, 44.0f, 10.0f, 72.0f, 300.0f, 60.0f, bromath::Color{0.9f, 0.2f, 0.3f, 1.0f});
        layers.endPass();
        replayFrame(1.0f);
        SL_CHECK(layers.rasters() == rThumbPre);  // parts did NOT re-raster!
        SL_CHECK(layers.shown(id1, sh) && sh.generation == genAfterTrim + 1);
        if (gpuActive) {
            SL_CHECK(static_cast<bool>(sh.thumbs[0].picture.gpu));
            SL_CHECK(static_cast<bool>(sh.thumbs[1].picture.gpu));
        }

        //   (3) Isolated removal of BOTH thumbs (omit setThumb on pure-reuse pass) ->
        //       generation increments and BOTH ThumbShown pictures clear!
        layers.beginPass();
        auto rThumbRem = layers.beginScrollLayer(sc1, makePlace(0.0f, 109.0f, 1.0f), true);
        SL_CHECK(rThumbRem.reuse);
        layers.endScrollLayer(sc1, true);
        auto p0Rem = layers.beginScrollPiece(sc1, 0, {999u}, true);
        SL_CHECK(p0Rem.reuse);
        layers.endScrollPiece(sc1, 0, true);
        layers.endPass();
        replayFrame(1.0f);
        SL_CHECK(layers.rasters() == rThumbPre);
        SL_CHECK(layers.shown(id1, sh) && sh.generation == genAfterTrim + 2);
        SL_CHECK(!sh.thumbs[0].picture.gpu && !sh.thumbs[1].picture.gpu);

        // 2d. Fixed-axis clip change must force full re-raster even when content is reused!
        const uint64_t rBeforeClip = layers.rasters();
        layers.beginPass();
        auto clipPlace = makePlace(0.0f, 109.0f, 1.0f);
        clipPlace.clipW = 100.0f;  // fixed X axis clip shrunk!
        auto recClip = layers.beginScrollLayer(sc1, clipPlace, /*mayReuse=*/true);
        SL_CHECK(recClip.reuse);
        layers.endScrollLayer(sc1, true);
        auto p0Reuse = layers.beginScrollPiece(sc1, 0, {999u}, /*mayReuse=*/true);
        SL_CHECK(p0Reuse.reuse);
        layers.endScrollPiece(sc1, 0, true);
        layers.endPass();
        replayFrame(1.0f);
        SL_CHECK(layers.rasters() == rBeforeClip + 2);  // fixMoved forces all parts re-rastered!

        // 2e. nestedScroller blocks scrollTo; dirty paintStamp invalidates both scrollTo and reuse!
        layers.setHasNestedScroller(id1);
        SL_CHECK(!layers.scrollTo(sc1, 0.0f, 111.0f, 1.0f, &due));

        // Clear nestedScroller in a fresh pass, then stamp sc1 via paintEpoch.
        layers.beginPass();
        auto recFresh = layers.beginScrollLayer(sc1, makePlace(0.0f, 109.0f, 1.0f), true);
        SL_CHECK(recFresh.reuse);
        layers.endScrollLayer(sc1, true);
        layers.endPass();
        SL_CHECK(layers.scrollTo(sc1, 0.0f, 111.0f, 1.0f, &due));

        sc1->markPaintDirty();
        SL_CHECK(!layers.scrollTo(sc1, 0.0f, 113.0f, 1.0f, &due));  // stamped -> scrollTo refused!
        layers.beginPass();
        auto recDirty = layers.beginScrollLayer(sc1, makePlace(0.0f, 113.0f, 1.0f), /*mayReuse=*/true);
        SL_CHECK(!recDirty.reuse);  // stamped -> recording NOT reused!
        recordFillRect(recDirty.buffer, 0, 113, 40, 40, bromath::Color{0.3f, 0.3f, 0.7f, 1.0f});
        layers.endScrollLayer(sc1, true);
        layers.endPass();

        // 2f. Multi-DPI scale sweep (1.25x, 1.5x, 2.0x): scale change forces re-raster and updates phase.
        dom::Element::advancePaintEpoch();
        for (float dpi : {1.25f, 1.5f, 2.0f}) {
            const uint64_t rPre = layers.rasters();
            layers.beginPass();
            auto rDpi = layers.beginScrollLayer(sc1, makePlace(0.0f, 113.0f, dpi), /*mayReuse=*/true);
            SL_CHECK(!rDpi.reuse);  // recordSnapScale changed!
            recordFillRect(rDpi.buffer, 0, 113, 40, 40, bromath::Color{0.2f, 0.5f, 0.8f, 1.0f});
            layers.endScrollLayer(sc1, true);
            layers.endPass();
            replayFrame(dpi);
            SL_CHECK(layers.rasters() == rPre + 1);
            // Whole device pixel at `dpi` = 2 / dpi CSS px -> even parity, scrollTo succeeds with !due!
            due = false;
            SL_CHECK(layers.scrollTo(sc1, 0.0f, 113.0f + 2.0f / dpi, dpi, &due));
            SL_CHECK(!due);
        }

        layers.clear();
        SL_CHECK(layers.size() == 0);
        if (gpuActive) vkCtx.queue().waitIdle();
    }

    const uint32_t valErrorsAfter = render::vulkanValidationErrorCount();
    SL_CHECK(valErrorsAfter == valErrorsBefore);
    std::cout << "  verified real ScrollLayerSet + SkiaRenderer (gpu=" << (gpuActive ? "Vulkan" : "CPU")
              << ", validation errors=" << (valErrorsAfter - valErrorsBefore) << ")" << std::endl;

#undef SL_CHECK
    return failures;
}

}  // namespace bro::scroll_layers_conformance
