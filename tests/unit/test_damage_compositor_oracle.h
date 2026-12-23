#pragma once

// M48 Track 4B: Real-code Incremental Damage-Rect Compositor Differential Oracle:
//   1. Real CommandBuffer + RecordingRenderer + diffDamage + coveringBounds + DamageHistory
//      + CommandReplayer + SkiaRenderer (1x & 2x HiDPI):
//      Proves pixel-for-pixel equality (RGBA8 memcmp == 0) between incremental partial-damage
//      replay (exact Engine::replayAppLayers protocol: overflow-safe 16px-grid clamp/align,
//      coveringBounds scratch, putSurfaceRect) and fresh full-frame replay across:
//        - Axis-aligned edits with unchanged siblings + identical-buffer empty damage
//        - Transforms (Translate, Scale, Rotate, Concat) & Concat4x4 perspective full fallback
//        - Clips (SetClip, SetClipRRect, SetClipPolygon, ClipSvgPath fallback, clip-under-
//          transform-change regression [C1a], Cmd_ResetClip regression [C1b])
//        - Layers (SaveLayerAlpha, SaveLayerWithBlend, SaveLayerMask kDstIn regression [C2],
//          SaveLayerWithFilter blur/drop-shadow, SaveLayerWithSvgFilter, DrawBackdropFilter)
//        - Rounded rects, DrawBoxShadow (outset/inset/negative spread) & DrawBoxShadowRadii,
//          linear/radial/conic gradients, circles, lines, SVG paths (DrawSvgPath), shaped
//          DrawText with blur halo + unshaped kNoTextBlob fallback, Clear, LayerBreak,
//          SurfaceBreak, BlitCanvasInline
//        - Nested Cmd_ReplaySpan (ownerId list rows: inner edit, insert, delete, replace,
//          nested span-in-span, translate)
//        - DamageHistory multi-gen accumulation & eviction, Damage::addRect (kMaxRects = 8,
//          overlap, adjacency, degenerate, NaN/Inf fallback, unite, huge-coord int32 safety [C3])
//   2. Real bro::render::diffFrames + tileFlagsToRects CPU pixel-damage soundness oracle:
//      Exact boundary tests (0-dim/null, 1x1, 16-multiple, 64 vs 65 kMaxDamageRects collapse,
//      vertical run merge/split, non-1 truthy flags, out-of-range flag clamp, short stride)
//      plus 50 randomized sparse/dense odd-dimension diffs verifying 100% pixel coverage.

#include "render/command_buffer.h"
#include "render/command_replayer.h"
#include "render/damage.h"
#include "render/frame_damage.h"
#include "render/pixel_convert.h"
#include "render/recording_renderer.h"
#include "render/skia_backend.h"

#include <include/core/SkImage.h>
#include <include/core/SkPixmap.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace bro::damage_compositor_oracle {

namespace {

int gFail = 0;

void expect(bool cond, const char* msg) {
    if (!cond) {
        tellFormalFailure("damage_compositor_oracle", msg);
        ++gFail;
    }
}

using Color = bromath::Color;

Color rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return Color{r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
}

std::vector<uint8_t> readSurfaceRgba(const sk_sp<SkSurface>& surf) {
    if (!surf) return {};
    sk_sp<SkImage> img = surf->makeImageSnapshot();
    if (!img) return {};
    SkPixmap pm;
    if (!img->peekPixels(&pm)) return {};
    return render::pixmapToRgba(pm);
}

// Mirrors Engine::replayAppLayers overflow-safe clamp + 16px grid alignment
// (src/engine/engine_compositor.cpp:250-290).
bool clampAlignToGrid(const SkRect& devRect, int outsetPx, int surfW, int surfH, SkIRect& outRect) {
    if (!std::isfinite(devRect.fLeft) || !std::isfinite(devRect.fTop) ||
        !std::isfinite(devRect.fRight) || !std::isfinite(devRect.fBottom)) {
        return false;
    }
    const double l = std::floor(static_cast<double>(devRect.fLeft)) - outsetPx;
    const double t = std::floor(static_cast<double>(devRect.fTop)) - outsetPx;
    const double r = std::ceil(static_cast<double>(devRect.fRight)) + outsetPx;
    const double b = std::ceil(static_cast<double>(devRect.fBottom)) + outsetPx;
    if (r <= 0.0 || b <= 0.0 || l >= static_cast<double>(surfW) || t >= static_cast<double>(surfH)) {
        outRect = SkIRect::MakeEmpty();
        return true;
    }
    const int64_t cl = std::clamp<int64_t>(static_cast<int64_t>(std::max<double>(0.0, l)), 0, surfW);
    const int64_t ct = std::clamp<int64_t>(static_cast<int64_t>(std::max<double>(0.0, t)), 0, surfH);
    const int64_t cr = std::clamp<int64_t>(static_cast<int64_t>(std::min<double>(static_cast<double>(surfW), r)), 0, surfW);
    const int64_t cb = std::clamp<int64_t>(static_cast<int64_t>(std::min<double>(static_cast<double>(surfH), b)), 0, surfH);
    constexpr int64_t kGrid = 16;
    const int64_t gl = cl & ~(kGrid - 1);
    const int64_t gt = ct & ~(kGrid - 1);
    const int64_t gr = std::min<int64_t>(surfW, (cr + kGrid - 1) & ~(kGrid - 1));
    const int64_t gb = std::min<int64_t>(surfH, (cb + kGrid - 1) & ~(kGrid - 1));
    if (gr <= gl || gb <= gt) {
        outRect = SkIRect::MakeEmpty();
        return true;
    }
    outRect = SkIRect::MakeLTRB(static_cast<int>(gl), static_cast<int>(gt),
                                static_cast<int>(gr), static_cast<int>(gb));
    return true;
}

struct ParityOutcome {
    bool ranPartial = false;
    bool damageFull = false;
    bool damageEmpty = false;
    bool coverFallback = false;
};

ParityOutcome verifyIncrementalMatchesFull(
    render::SkiaRenderer& renderer,
    const render::CommandBuffer& older,
    const render::CommandBuffer& newer,
    int cssW, int cssH, float scale,
    const char* label,
    bool requireMutationVisible = true) {
    ParityOutcome out{};
    const int surfW = std::max(1, static_cast<int>(std::lround(cssW * scale)));
    const int surfH = std::max(1, static_cast<int>(std::lround(cssH * scale)));

    renderer.setDeviceScale(scale);
    renderer.beginFrame(surfW, surfH);

    auto pool = renderer.createLayerSurface(surfW, surfH);
    auto scratch = renderer.createLayerSurface(surfW, surfH);
    auto ref = renderer.createLayerSurface(surfW, surfH);
    expect(pool.surface && scratch.surface && ref.surface, "createLayerSurface succeeded");
    if (!pool.surface || !scratch.surface || !ref.surface) {
        renderer.endFrame();
        return out;
    }

    auto replayInto = [&](const sk_sp<SkSurface>& target, const render::CommandBuffer& buf,
                          const SkIRect* dmg = nullptr) {
        auto prev = renderer.switchSurface(target, dmg);
        render::CommandReplayer rep(&renderer);
        rep.replay(buf);
        renderer.switchSurface(prev);
    };

    replayInto(pool.surface, older);
    const std::vector<uint8_t> olderPixels = readSurfaceRgba(pool.surface);
    replayInto(ref.surface, newer);
    const std::vector<uint8_t> refPixels = readSurfaceRgba(ref.surface);
    expect(!olderPixels.empty() && olderPixels.size() == refPixels.size(), "valid RGBA readback");

    if (requireMutationVisible) {
        expect(std::memcmp(olderPixels.data(), refPixels.data(), refPixels.size()) != 0,
               (std::string(label) + ": mutation actually changed pixels (non-vacuous)").c_str());
    }

    render::Damage damage = render::diffDamage(older, newer);
    out.damageFull = damage.full;
    out.damageEmpty = damage.empty;

    SkIRect clip = SkIRect::MakeEmpty();
    if (!damage.full && !damage.empty) {
        const SkRect devClip = SkRect::MakeLTRB(damage.x0 * scale, damage.y0 * scale,
                                                damage.x1 * scale, damage.y1 * scale);
        if (!clampAlignToGrid(devClip, 0, surfW, surfH, clip)) damage.setFull();
        else if (clip.isEmpty()) damage = render::Damage{};
    }

    SkIRect area = clip;
    if (!damage.full && !damage.empty) {
        const SkRect cssClip = SkRect::MakeLTRB(clip.fLeft / scale, clip.fTop / scale,
                                                clip.fRight / scale, clip.fBottom / scale);
        SkRect cover;
        if (!render::coveringBounds(newer, cssClip, cover)) {
            damage.setFull();
            out.coverFallback = true;
        } else {
            const SkRect devCover = SkRect::MakeLTRB(cover.fLeft * scale, cover.fTop * scale,
                                                     cover.fRight * scale, cover.fBottom * scale);
            if (!clampAlignToGrid(devCover, 2, surfW, surfH, area)) {
                damage.setFull();
                out.coverFallback = true;
            } else {
                area.join(clip);
                if (area.isEmpty() ||
                    static_cast<int64_t>(area.width()) * area.height() * 10 >
                        static_cast<int64_t>(surfW) * surfH * 6) {
                    damage.setFull();
                }
            }
        }
    }

    if (!damage.full && !damage.empty) {
        out.ranPartial = true;
        auto prev = renderer.switchSurface(scratch.surface, &area);
        render::CommandReplayer rep(&renderer);
        rep.replay(newer);
        renderer.putSurfaceRect(scratch.surface, {0, 0}, pool.surface, clip);
        renderer.switchSurface(prev);
    } else if (damage.full) {
        replayInto(pool.surface, newer);
    }

    renderer.endFrame();

    const std::vector<uint8_t> incPixels = readSurfaceRgba(pool.surface);
    if (incPixels.size() != refPixels.size() ||
        std::memcmp(incPixels.data(), refPixels.data(), refPixels.size()) != 0) {
        std::size_t diffPixels = 0;
        for (std::size_t i = 0; i + 3 < incPixels.size(); i += 4) {
            if (std::memcmp(incPixels.data() + i, refPixels.data() + i, 4) != 0) ++diffPixels;
        }
        std::ostringstream what;
        what << label << " (scale=" << scale << ", partial=" << out.ranPartial
             << "): " << diffPixels << " differing pixels vs full repaint";
        tellFormalFailure("damage_compositor_oracle", what.str());
        ++gFail;
    }
    return out;
}

template <typename Fn>
render::CommandBuffer recordBuf(render::SkiaRenderer& measure, Fn&& fn) {
    render::CommandBuffer buf;
    render::RecordingRenderer rec(&buf, &measure);
    fn(rec, buf);
    return buf;
}

template <typename Fn>
std::shared_ptr<const render::CommandBuffer> makeSpan(
    render::SkiaRenderer& measure, uint64_t ownerId, Fn&& fn) {
    auto sp = std::make_shared<render::CommandBuffer>();
    sp->setOwnerId(ownerId);
    render::RecordingRenderer rec(sp.get(), &measure);
    fn(rec, *sp);
    return sp;
}

void checkIncrementalDamageParity() {
    render::SkiaRenderer renderer;
    constexpr int kW = 256;
    constexpr int kH = 256;

    for (float scale : {1.0f, 2.0f}) {
        // S1: Axis-aligned card edit with unchanged siblings + identical-buffer check.
        {
            auto paintScene = [&](Color cardColor, float cardY) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(240, 242, 246));
                    r.fillRect(16, 16, 60, 40, rgba(40, 90, 180));
                    r.fillRect(160, cardY, 64, 44, cardColor);
                    r.fillRect(20, 180, 90, 48, rgba(30, 140, 90));
                });
            };
            auto older = paintScene(rgba(200, 50, 60), 40.0f);
            auto newer = paintScene(rgba(50, 170, 220), 52.0f);
            expect(verifyIncrementalMatchesFull(renderer, older, newer, kW, kH, scale, "S1 axis-aligned").ranPartial,
                   "S1 axis-aligned mutation runs partial damage pass");
            const auto same = verifyIncrementalMatchesFull(renderer, newer, newer, kW, kH, scale, "S1 unchanged", false);
            expect(!same.damageFull && same.damageEmpty, "S1 identical buffers produce empty damage");
        }

        // S2: Transforms (Translate/Scale/Rotate/Concat), Concat4x4 perspective, & huge-coord int32 safety (C3).
        {
            auto paintTransformed = [&](float tx, float rotDeg, float sx) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(25, 28, 35));
                    r.fillRect(12, 12, 48, 36, rgba(90, 90, 110));
                    r.save();
                    r.translate(tx, 140.0f);
                    r.rotate(rotDeg);
                    r.scale(sx, 1.0f);
                    r.fillRoundRect(-20, -14, 40, 28, 6, 6, rgba(235, 130, 40));
                    r.restore();
                });
            };
            expect(verifyIncrementalMatchesFull(
                       renderer, paintTransformed(150.0f, 12.0f, 1.0f),
                       paintTransformed(168.0f, 28.0f, 1.15f), kW, kH, scale, "S2 translate+rotate+scale").ranPartial,
                   "S2 localized transform mutation runs partial pass");

            auto perspBuf = [&](Color c) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(20, 20, 30));
                    r.save();
                    const float m[16] = {1, 0, 0, 0.002f, 0, 1, 0, 0, 0, 0, 1, 0, 100, 100, 0, 1};
                    r.concat4x4(m);
                    r.fillRect(0, 0, 40, 40, c);
                    r.restore();
                });
            };
            expect(verifyIncrementalMatchesFull(
                       renderer, perspBuf(rgba(200, 40, 40)), perspBuf(rgba(40, 200, 90)),
                       kW, kH, scale, "S2 perspective Concat4x4").damageFull,
                   "S2 perspective Concat4x4 conservatively triggers full damage");

            // C3 regression: huge draw coordinate (1e12f) must NOT overflow signed int32 to empty damage!
            auto hugeBuf = [&](Color c) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(30, 30, 40));
                    r.fillRect(120, 120, 1e12f, 40, c);
                });
            };
            verifyIncrementalMatchesFull(renderer, hugeBuf(rgba(200, 50, 50)), hugeBuf(rgba(50, 200, 90)),
                                         kW, kH, scale, "S2 huge-coord 1e12f int32 overflow safety");
        }

        // S3: Clips (SetClip, SetClipRRect, SetClipPolygon, ClipSvgPath, C1a clip-under-transform, C1b ResetClip).
        {
            const render::Radii rad{14, 14, 14, 14, 14, 14, 14, 14};
            auto paintRRectClip = [&](Color inner, float clipW) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(245, 245, 240));
                    r.fillRect(10, 10, 50, 50, rgba(60, 60, 120));
                    r.save();
                    r.setClipRRect(120, 110, clipW, 70, rad);
                    r.fillRect(110, 100, 110, 90, inner);
                    r.restore();
                });
            };
            expect(verifyIncrementalMatchesFull(
                       renderer, paintRRectClip(rgba(180, 60, 80), 80.0f),
                       paintRRectClip(rgba(40, 150, 120), 80.0f), kW, kH, scale, "S3 inside SetClipRRect").ranPartial,
                   "S3 edit inside SetClipRRect runs partial pass");
            expect(verifyIncrementalMatchesFull(
                       renderer, paintRRectClip(rgba(40, 150, 120), 80.0f),
                       paintRRectClip(rgba(40, 150, 120), 96.0f), kW, kH, scale, "S3 mutated SetClipRRect").ranPartial,
                   "S3 mutated SetClipRRect runs partial pass");

            const render::PointF poly[4] = {{130, 120}, {210, 130}, {200, 195}, {125, 185}};
            auto paintPolyClip = [&](Color inner) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(235, 235, 240));
                    r.save();
                    r.setClipPolygon(poly);
                    r.fillRect(115, 110, 105, 95, inner);
                    r.restore();
                });
            };
            expect(verifyIncrementalMatchesFull(
                       renderer, paintPolyClip(rgba(220, 90, 30)),
                       paintPolyClip(rgba(30, 110, 210)), kW, kH, scale, "S3 inside SetClipPolygon").ranPartial,
                   "S3 edit inside SetClipPolygon runs partial pass");

            auto paintSvgClip = [&](Color inner) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(240, 240, 240));
                    r.save();
                    r.clipSvgPath("M 130 130 L 210 130 L 170 200 Z", render::PathFillRule::NonZero);
                    r.fillRect(120, 120, 100, 90, inner);
                    r.restore();
                });
            };
            expect(verifyIncrementalMatchesFull(
                       renderer, paintSvgClip(rgba(200, 40, 40)),
                       paintSvgClip(rgba(40, 40, 200)), kW, kH, scale, "S3 inside ClipSvgPath").coverFallback,
                   "S3 ClipSvgPath triggers coveringBounds fallback");

            // C1a regression: identical SetClip applied under differing Translate + inverse Translate!
            auto clipUnderTransform = [&](float dx) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(240, 240, 245));
                    r.save();
                    r.translate(dx, 0.0f);
                    r.setClip(20, 20, 50, 50);
                    r.translate(-dx, 0.0f);
                    r.fillRect(0, 0, 160, 100, rgba(210, 45, 65));
                    r.restore();
                });
            };
            const auto oc1a = verifyIncrementalMatchesFull(
                renderer, clipUnderTransform(0.0f), clipUnderTransform(40.0f),
                kW, kH, scale, "S3 C1a clip under transform change");
            expect(!oc1a.damageEmpty, "S3 C1a clip under transform change MUST NOT emit empty damage");

            // C1b regression: Cmd_ResetClip pops transform+clip back to parent save and pushes a fresh save.
            auto resetClipScene = [&](Color afterReset) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(235, 238, 242));
                    r.save();
                    r.translate(90.0f, 90.0f);
                    r.setClip(0, 0, 40, 40);
                    r.fillRect(0, 0, 40, 40, rgba(40, 90, 180));
                    r.resetClip();
                    // Now at parent transform (0,0), NOT (90,90)!
                    r.fillRect(16, 16, 36, 36, afterReset);
                    r.restore();
                });
            };
            expect(verifyIncrementalMatchesFull(
                       renderer, resetClipScene(rgba(200, 60, 60)), resetClipScene(rgba(60, 180, 90)),
                       kW, kH, scale, "S3 C1b Cmd_ResetClip restores transform").ranPartial,
                   "S3 C1b draw after Cmd_ResetClip computes accurate untranslated damage");
        }

        // S4: Layers (SaveLayerAlpha, SaveLayerWithBlend, SaveLayerMask [C2], Filter, SvgFilter, Backdrop).
        {
            auto paintOpacity = [&](uint8_t alpha, Color c2) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(230, 234, 240));
                    r.saveLayerAlpha(alpha);
                    r.fillRect(130, 130, 60, 40, rgba(200, 50, 50));
                    r.fillRect(150, 145, 60, 40, c2);
                    r.restore();
                });
            };
            const auto oAlpha = verifyIncrementalMatchesFull(
                renderer, paintOpacity(160, rgba(40, 90, 210)),
                paintOpacity(210, rgba(40, 180, 90)), kW, kH, scale, "S4 SaveLayerAlpha");
            expect(!oAlpha.damageFull && oAlpha.coverFallback,
                   "S4 SaveLayerAlpha produces bounded damage and safe coveringBounds fallback");

            // SaveLayerWithBlend (Multiply)
            auto paintBlend = [&](Color c) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(220, 230, 240));
                    r.fillRect(120, 120, 70, 50, rgba(240, 190, 60));
                    r.saveLayerWithBlend(render::BlendMode::Multiply);
                    r.fillRect(140, 130, 60, 50, c);
                    r.restore();
                });
            };
            const auto oBlend = verifyIncrementalMatchesFull(
                renderer, paintBlend(rgba(200, 60, 80)), paintBlend(rgba(60, 120, 220)),
                kW, kH, scale, "S4 SaveLayerWithBlend");
            expect(!oBlend.damageFull && oBlend.coverFallback,
                   "S4 SaveLayerWithBlend triggers safe coveringBounds fallback");

            // C2 regression: SaveLayerMask (kDstIn) erases outside its children -> MUST damage full canvas!
            auto paintMask = [&](bool withMask) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(40, 130, 210));
                    if (withMask) {
                        r.saveLayerMask(render::MaskMode::Alpha);
                        r.fillRect(160, 160, 40, 40, rgba(255, 255, 255, 255));
                        r.restore();
                    }
                });
            };
            const auto oMaskAdd = verifyIncrementalMatchesFull(
                renderer, paintMask(false), paintMask(true), kW, kH, scale, "S4 C2 SaveLayerMask added");
            expect(oMaskAdd.damageFull, "S4 C2 added SaveLayerMask triggers full damage");
            const auto oMaskRm = verifyIncrementalMatchesFull(
                renderer, paintMask(true), paintMask(false), kW, kH, scale, "S4 C2 SaveLayerMask removed");
            expect(oMaskRm.damageFull, "S4 C2 removed SaveLayerMask triggers full damage");

            // CSS blur + drop-shadow filter layer
            render::CssFilterParams filt[2]{};
            filt[0].kind = render::CssFilterParams::Blur;
            filt[0].a = 4.0f;
            filt[1].kind = render::CssFilterParams::DropShadow;
            filt[1].dx = 6.0f; filt[1].dy = 8.0f; filt[1].blur = 3.0f;
            filt[1].shadowColor = rgba(0, 0, 0, 160);
            auto paintFilter = [&](Color c) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(250, 250, 252));
                    r.saveLayerWithFilter(filt, 120, 120, 60, 40);
                    r.fillRoundRect(120, 120, 60, 40, 8, 8, c);
                    r.restore();
                });
            };
            const auto ofilt = verifyIncrementalMatchesFull(
                renderer, paintFilter(rgba(220, 60, 40)), paintFilter(rgba(40, 120, 220)),
                kW, kH, scale, "S4 SaveLayerWithFilter");
            expect(!ofilt.damageFull && !ofilt.damageEmpty && ofilt.coverFallback,
                   "S4 SaveLayerWithFilter produces bounded filter damage and safe coveringBounds fallback");
            const render::Damage fd = render::diffDamage(paintFilter(rgba(220, 60, 40)),
                                                         paintFilter(rgba(40, 120, 220)));
            expect(!fd.full && !fd.empty && fd.x0 <= 92.0f && fd.x1 >= 208.0f &&
                   fd.y0 <= 92.0f && fd.y1 >= 188.0f,
                   "S4 SaveLayerWithFilter damage expands by blur + drop-shadow reach");

            // SaveLayerWithSvgFilter
            render::SvgFilterPrimitive svgPrim{};
            svgPrim.kind = render::SvgFilterPrimitive::Kind::GaussianBlur;
            svgPrim.x = 110.0f; svgPrim.y = 110.0f; svgPrim.w = 80.0f; svgPrim.h = 60.0f;
            svgPrim.p[0] = 3.0f;
            svgPrim.p[1] = 3.0f;
            auto paintSvgFilt = [&](Color c) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(245, 245, 250));
                    r.saveLayerWithSvgFilter(std::span<const render::SvgFilterPrimitive>(&svgPrim, 1),
                                             {}, 110, 110, 80, 60);
                    r.fillRect(125, 125, 50, 30, c);
                    r.restore();
                });
            };
            const auto oSvgF = verifyIncrementalMatchesFull(
                renderer, paintSvgFilt(rgba(200, 40, 90)), paintSvgFilt(rgba(40, 160, 90)),
                kW, kH, scale, "S4 SaveLayerWithSvgFilter");
            expect(!oSvgF.damageFull && oSvgF.coverFallback, "S4 SaveLayerWithSvgFilter falls back safely");

            // BackdropFilter
            render::CssFilterParams bd[1]{};
            bd[0].kind = render::CssFilterParams::Blur;
            bd[0].a = 5.0f;
            const render::Radii zeroR{};
            auto paintBackdrop = [&](Color bg) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, bg);
                    r.drawBackdropFilter(bd, 100, 100, 60, 60, zeroR, 1.0f);
                });
            };
            expect(verifyIncrementalMatchesFull(
                       renderer, paintBackdrop(rgba(200, 210, 220)), paintBackdrop(rgba(160, 180, 220)),
                       kW, kH, scale, "S4 DrawBackdropFilter").damageFull,
                   "S4 DrawBackdropFilter forces full damage");
        }

        // S5: BoxShadow (non-Radii + negative spread + Radii), Gradients, DrawSvgPath, shaped DrawText+blur.
        {
            const render::Radii asymR{10, 10, 4, 4, 14, 14, 2, 2};
            const render::ColorStop stopsA[2] = {{0.0f, rgba(255, 80, 60)}, {1.0f, rgba(60, 80, 255)}};
            const render::ColorStop stopsB[2] = {{0.0f, rgba(40, 220, 120)}, {1.0f, rgba(255, 200, 40)}};
            render::FontRef fontRef;
            fontRef.family = "DejaVu Sans";
            fontRef.size = 16.0f;
            auto paintRich = [&](bool altShadow, bool altShapes, bool altText) {
                return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                    r.fillRect(0, 0, kW, kH, rgba(242, 244, 248));
                    r.fillRoundRectRadii(16, 16, 60, 40, asymR, rgba(50, 70, 110));
                    // Top-right card: DrawBoxShadow (negative spread) + DrawBoxShadowRadii outset & inset
                    r.drawBoxShadow(146, 24, 56, 36, 6.0f, 6.0f,
                                    altShadow ? 8.0f : 3.0f, 5.0f, altShadow ? 6.0f : 2.0f, -2.0f,
                                    rgba(0, 0, 0, 140), false);
                    r.fillRoundRectRadii(146, 24, 56, 36, asymR,
                                         altShadow ? rgba(255, 245, 220) : rgba(230, 240, 255));
                    r.drawBoxShadowRadii(146, 24, 56, 36, asymR, 2.0f, 2.0f, 3.0f, 0.0f,
                                         altShadow ? rgba(30, 80, 180, 120) : rgba(180, 40, 40, 120), true);
                    r.drawRoundRectRadii(146, 24, 56, 36, asymR, 2.0f, rgba(40, 60, 120));
                    // Bottom-right cluster: gradients + circle + line + DrawSvgPath (miter/dash/gradient)
                    r.fillLinearGradient(140, 140, 44, 28, 140, 140, 184, 168, altShapes ? stopsB : stopsA);
                    r.fillRadialGradient(190, 140, 40, 28, 210, 154, 20, 14, altShapes ? stopsA : stopsB);
                    r.fillConicGradient(140, 176, 44, 28, 162, 190, altShapes ? 45.0f : 0.0f, stopsA);
                    r.drawCircle(206, 190, 14, altShapes ? rgba(210, 70, 90) : rgba(70, 170, 210),
                                 rgba(20, 20, 20), 2.0f);
                    r.drawLine(142, 216, 220, 224, altShapes ? rgba(20, 150, 60) : rgba(150, 20, 60), 3.0f);
                    render::GradientPaint svgFill{};
                    svgFill.kind = render::GradientPaint::Kind::Solid;
                    svgFill.color = altShapes ? rgba(190, 110, 30) : rgba(30, 120, 190);
                    render::GradientPaint svgStroke{};
                    svgStroke.kind = render::GradientPaint::Kind::Solid;
                    svgStroke.color = rgba(25, 25, 35);
                    render::StrokeStyle ss{};
                    ss.width = 2.0f; ss.miterLimit = 4.0f;
                    const float dash[2] = {4.0f, 2.0f};
                    r.drawSvgPath("M 150 232 L 176 216 L 198 236 Z", render::PathFillRule::NonZero,
                                  svgFill, {}, svgStroke, {}, ss, dash);
                    // Bottom-left shaped DrawText with blur halo
                    r.drawTextEx(altText ? "Hi!" : "Ok!", 24, 210, fontRef,
                                 altText ? rgba(180, 30, 50) : rgba(30, 60, 160), 0.5f, 1.5f);
                });
            };
            expect(verifyIncrementalMatchesFull(
                       renderer, paintRich(false, false, false), paintRich(true, false, false),
                       kW, kH, scale, "S5a shadows+radii").ranPartial,
                   "S5a box-shadow + radii edit runs partial pass");
            expect(verifyIncrementalMatchesFull(
                       renderer, paintRich(true, false, false), paintRich(true, true, false),
                       kW, kH, scale, "S5b gradients+shapes+svgPath").ranPartial,
                   "S5b gradients+circle+line+svgPath edit runs partial pass");
            expect(verifyIncrementalMatchesFull(
                       renderer, paintRich(true, true, false), paintRich(true, true, true),
                       kW, kH, scale, "S5c shaped DrawText+blur").ranPartial,
                   "S5c shaped DrawText+blur edit runs partial pass");
        }

        // S6: Nested Cmd_ReplaySpan (inner edit, insert, delete, replace, span-in-span, translate).
        {
            auto bg = makeSpan(renderer, 1, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                r.fillRect(0, 0, kW, kH, rgba(248, 248, 250));
            });
            auto row10 = makeSpan(renderer, 10, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                r.fillRoundRect(16, 16, 90, 28, 4, 4, rgba(60, 100, 180));
            });
            auto row20a = makeSpan(renderer, 20, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                r.fillRoundRect(16, 56, 90, 28, 4, 4, rgba(180, 70, 70));
            });
            auto row20b = makeSpan(renderer, 20, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                r.fillRoundRect(16, 56, 90, 28, 4, 4, rgba(50, 175, 110));
            });
            auto row25 = makeSpan(renderer, 25, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                r.fillRoundRect(130, 56, 90, 28, 4, 4, rgba(220, 160, 40));
            });
            auto row26 = makeSpan(renderer, 26, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                r.fillRoundRect(130, 56, 90, 28, 4, 4, rgba(160, 40, 190));
            });
            auto innerLeafA = makeSpan(renderer, 401, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                r.fillRect(24, 182, 40, 16, rgba(220, 190, 40));
            });
            auto innerLeafB = makeSpan(renderer, 401, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
                r.fillRect(24, 182, 40, 16, rgba(40, 210, 220));
            });
            auto makeNestedRow = [&](std::shared_ptr<const render::CommandBuffer> leaf) {
                return makeSpan(renderer, 30, [&](render::RecordingRenderer& r, render::CommandBuffer& b) {
                    r.fillRoundRect(16, 176, 90, 28, 4, 4, rgba(90, 80, 150));
                    const uint32_t li = b.pushSpanBuffer(std::move(leaf));
                    b.append(render::Cmd_ReplaySpan{li});
                });
            };
            auto row30a = makeNestedRow(innerLeafA);
            auto row30b = makeNestedRow(innerLeafB);
            auto assemble = [&](const std::vector<std::shared_ptr<const render::CommandBuffer>>& spans,
                                float shiftLastX = 0.0f) {
                render::CommandBuffer buf;
                for (std::size_t idx = 0; idx < spans.size(); ++idx) {
                    const bool shiftLast = (shiftLastX != 0.0f && idx + 1 == spans.size());
                    if (shiftLast) {
                        buf.append(render::Cmd_Save{});
                        buf.append(render::Cmd_Translate{shiftLastX, 0.0f});
                    }
                    const uint32_t sIdx = buf.pushSpanBuffer(spans[idx]);
                    buf.append(render::Cmd_ReplaySpan{sIdx});
                    if (shiftLast) buf.append(render::Cmd_Restore{});
                }
                return buf;
            };

            auto bBase = assemble({bg, row10, row20a, row30a});
            auto bEdit = assemble({bg, row10, row20b, row30a});
            auto bInsert = assemble({bg, row10, row25, row20b, row30a});
            auto bReplace = assemble({bg, row10, row26, row20b, row30a});
            auto bDelete = assemble({bg, row10, row20b, row30a});
            auto bNested = assemble({bg, row10, row20b, row30b});
            auto bMove = assemble({bg, row10, row20b, row30b}, 36.0f);

            expect(verifyIncrementalMatchesFull(renderer, bBase, bEdit, kW, kH, scale, "S6 span inner edit").ranPartial,
                   "S6 same-owner span inner edit runs partial pass");
            expect(verifyIncrementalMatchesFull(renderer, bEdit, bInsert, kW, kH, scale, "S6 span insert").ranPartial,
                   "S6 span row insert runs partial pass");
            expect(verifyIncrementalMatchesFull(renderer, bInsert, bReplace, kW, kH, scale, "S6 span replace").ranPartial,
                   "S6 distinct-owner span replace runs partial pass");
            expect(verifyIncrementalMatchesFull(renderer, bReplace, bDelete, kW, kH, scale, "S6 span delete").ranPartial,
                   "S6 span row delete runs partial pass");
            expect(verifyIncrementalMatchesFull(renderer, bDelete, bNested, kW, kH, scale, "S6 nested span-in-span").ranPartial,
                   "S6 nested span-in-span leaf edit runs partial pass");
            expect(verifyIncrementalMatchesFull(renderer, bNested, bMove, kW, kH, scale, "S6 span translate").ranPartial,
                   "S6 span translate runs partial pass");
        }
    }

    // S6b: Unbounded/break command soundness contracts (Clear, LayerBreak, SurfaceBreak, BlitCanvasInline, kNoTextBlob).
    {
        render::CommandBuffer a, b;
        a.append(render::Cmd_Clear{rgba(255, 255, 255)});
        b.append(render::Cmd_Clear{rgba(200, 200, 200)});
        expect(render::diffDamage(a, b).full, "differing Cmd_Clear forces full damage");

        render::CommandBuffer lb1, lb2, lb3;
        render::LayerQuad q{};
        lb1.append(render::Cmd_LayerBreak{render::CanvasLayerSource{1}, q});
        lb2.append(render::Cmd_LayerBreak{render::CanvasLayerSource{1}, q});
        lb3.append(render::Cmd_LayerBreak{render::CanvasLayerSource{2}, q});
        expect(!render::diffDamage(lb1, lb2).full && render::diffDamage(lb1, lb2).empty,
               "identical Cmd_LayerBreak emits empty damage");
        expect(render::diffDamage(lb1, lb3).full, "differing Cmd_LayerBreak forces full damage");

        render::CommandBuffer sb1, sb2;
        sb1.append(render::Cmd_FillRect{0, 0, 10, 10, rgba(255, 0, 0)});
        sb2.append(render::Cmd_FillRect{0, 0, 10, 10, rgba(255, 0, 0)});
        sb2.append(render::Cmd_SurfaceBreak{});
        expect(render::diffDamage(sb1, sb2).full, "added Cmd_SurfaceBreak forces full damage");

        render::CommandBuffer bc1, bc2;
        bc1.append(render::Cmd_BlitCanvasInline{nullptr, 0, 0, 20, 20});
        bc2.append(render::Cmd_BlitCanvasInline{nullptr, 0, 0, 20, 20});
        expect(render::diffDamage(bc1, bc2).full, "Cmd_BlitCanvasInline forces full damage");

        render::CommandBuffer nt1, nt2;
        render::Cmd_DrawText dt{};
        dt.blobIndex = render::CommandBuffer::kNoTextBlob;
        dt.x = 10; dt.y = 20;
        nt1.append(dt);
        dt.x = 30;
        nt2.append(dt);
        expect(render::diffDamage(nt1, nt2).full, "unshaped kNoTextBlob Cmd_DrawText forces full damage");
    }
}

void checkDamageHistoryAndRectMerging() {
    render::SkiaRenderer renderer;
    constexpr int kW = 256;
    constexpr int kH = 256;

    // S7: Multi-generation DamageHistory (gen 1 -> 2 -> 3 -> 4): replay from gen 1 using since(1, 4).
    auto frameAt = [&](Color c1, Color c2, Color c3) {
        return recordBuf(renderer, [&](render::RecordingRenderer& r, render::CommandBuffer&) {
            r.fillRect(0, 0, kW, kH, rgba(245, 245, 248));
            r.fillRect(20, 20, 44, 32, c1);
            r.fillRect(100, 30, 44, 32, c2);
            r.fillRect(20, 90, 44, 32, c3);
            r.fillRect(180, 180, 50, 50, rgba(70, 70, 90));
        });
    };
    auto g1 = frameAt(rgba(200, 40, 40), rgba(40, 200, 40), rgba(40, 40, 200));
    auto g2 = frameAt(rgba(220, 140, 30), rgba(40, 200, 40), rgba(40, 40, 200));
    auto g3 = frameAt(rgba(220, 140, 30), rgba(30, 180, 210), rgba(40, 40, 200));
    auto g4 = frameAt(rgba(220, 140, 30), rgba(30, 180, 210), rgba(190, 50, 200));

    render::DamageHistory hist;
    hist.push(2, render::diffDamage(g1, g2));
    hist.push(3, render::diffDamage(g2, g3));
    hist.push(4, render::diffDamage(g3, g4));

    render::Damage acc;
    expect(hist.since(1, 4, acc) && !acc.full && !acc.empty, "DamageHistory::since(1, 4) succeeds with partial union");
    expect(!hist.since(0, 4, acc), "DamageHistory::since(0, 4) fails closed");
    expect(!hist.since(5, 4, acc), "DamageHistory::since(held > gen) fails closed");
    expect(hist.since(4, 4, acc) && !acc.full && acc.empty, "DamageHistory::since(4, 4) yields empty damage");

    expect(hist.since(1, 4, acc), "re-fetch since(1, 4)");
    renderer.setDeviceScale(1.0f);
    renderer.beginFrame(kW, kH);
    auto pool = renderer.createLayerSurface(kW, kH);
    auto scratch = renderer.createLayerSurface(kW, kH);
    auto ref = renderer.createLayerSurface(kW, kH);
    {
        auto prev = renderer.switchSurface(pool.surface);
        render::CommandReplayer(&renderer).replay(g1);
        renderer.switchSurface(prev);
    }
    {
        auto prev = renderer.switchSurface(ref.surface);
        render::CommandReplayer(&renderer).replay(g4);
        renderer.switchSurface(prev);
    }
    SkIRect clip, area;
    expect(clampAlignToGrid(SkRect::MakeLTRB(acc.x0, acc.y0, acc.x1, acc.y1), 0, kW, kH, clip) && !clip.isEmpty(),
           "history clip valid");
    SkRect cover;
    expect(render::coveringBounds(g4, SkRect::Make(clip), cover), "coveringBounds succeeds for g4");
    expect(clampAlignToGrid(cover, 2, kW, kH, area), "history cover area valid");
    area.join(clip);
    {
        auto prev = renderer.switchSurface(scratch.surface, &area);
        render::CommandReplayer(&renderer).replay(g4);
        renderer.putSurfaceRect(scratch.surface, {0, 0}, pool.surface, clip);
        renderer.switchSurface(prev);
    }
    renderer.endFrame();
    const auto pPool = readSurfaceRgba(pool.surface);
    const auto pRef = readSurfaceRgba(ref.surface);
    expect(pPool.size() == pRef.size() && std::memcmp(pPool.data(), pRef.data(), pRef.size()) == 0,
           "DamageHistory multi-gen incremental replay (g1->g4) is pixel-exact vs fresh g4");

    for (uint64_t g = 5; g <= 14; ++g) {
        render::Damage d;
        d.addRect(0, 0, 10, 10);
        hist.push(g, d);
    }
    expect(!hist.since(1, 14, acc), "DamageHistory::since fails closed after eviction");
    expect(hist.since(6, 14, acc) && !acc.empty && !acc.full, "DamageHistory::since succeeds within retention window");

    // S8: Damage::addRect kMaxRects = 8, overlap/adjacent, degenerate, NaN/Inf fallback (C3), & unite.
    {
        render::Damage d;
        // Degenerate/inverted rects ignored without making damage non-empty.
        d.addRect(10, 10, 10, 20);
        d.addRect(20, 10, 10, 20);
        expect(d.empty && !d.full && d.rects.empty(), "degenerate/inverted rects leave Damage empty");

        // Adjacent/overlapping rects merge into 1 rect.
        d.addRect(10, 10, 20, 20);
        d.addRect(20, 10, 30, 20);  // edge-adjacent
        d.addRect(15, 15, 25, 25);  // overlapping
        expect(d.rects.size() == 1 && d.x0 == 10 && d.y0 == 10 && d.x1 == 30 && d.y1 == 25,
               "adjacent & overlapping rects merge cleanly into 1 rect");

        // 20 disjoint rects bound rects.size() <= kMaxRects and cover every input rect.
        render::Damage dMany;
        struct Box { float x0, y0, x1, y1; };
        std::vector<Box> added;
        for (int i = 0; i < 20; ++i) {
            const float x0 = static_cast<float>((i % 5) * 30);
            const float y0 = static_cast<float>((i / 5) * 30);
            added.push_back({x0, y0, x0 + 12.0f, y0 + 12.0f});
            dMany.addRect(x0, y0, x0 + 12.0f, y0 + 12.0f);
        }
        expect(!dMany.full && !dMany.empty && dMany.rects.size() <= render::Damage::kMaxRects,
               "Damage::addRect bounds rects.size() <= kMaxRects");
        expect(dMany.x0 == 0.0f && dMany.y0 == 0.0f && dMany.x1 == 132.0f && dMany.y1 == 102.0f,
               "Damage::addRect maintains exact overall bounding box");
        for (const Box& b : added) {
            bool covered = false;
            for (const auto& r : dMany.rects) {
                if (r.x0 <= b.x0 && r.y0 <= b.y0 && r.x1 >= b.x1 && r.y1 >= b.y1) { covered = true; break; }
            }
            expect(covered, "every added rect is completely covered by merged Damage::rects");
        }

        // C3 regression: NaN and Inf coordinates MUST fall back to full damage, never drop silently!
        const float qnan = std::numeric_limits<float>::quiet_NaN();
        const float pinf = std::numeric_limits<float>::infinity();
        render::Damage dNan, dInf;
        dNan.addRect(qnan, 0, 10, 10);
        dInf.addRect(0, 0, pinf, 10);
        expect(dNan.full && !dNan.empty, "Damage::addRect(NaN) falls back to full damage");
        expect(dInf.full && !dInf.empty, "Damage::addRect(Inf) falls back to full damage");

        render::Damage dU;
        dU.addRect(0, 0, 5, 5);
        dU.unite(dNan);
        expect(dU.full, "Damage::unite with full damage yields full damage");
    }
}

void checkCpuFrameDamageOracle() {
    // 0. Direct tileFlagsToRects edge cases: null/0-dim, 1x1, 16-multiple, 64 vs 65 collapse,
    //    vertical run merge/split, non-1 truthy flags, out-of-range flag clamp.
    {
        std::vector<render::DamageRect> out;
        render::tileFlagsToRects(nullptr, 4, 4, 64, 64, out);
        expect(out.empty(), "tileFlagsToRects(nullptr) -> empty");
        const uint32_t one = 0xDEADBEEFu;
        render::tileFlagsToRects(&one, 1, 1, 0, 10, out);
        expect(out.empty(), "tileFlagsToRects(width=0) -> empty");
        render::tileFlagsToRects(&one, 1, 1, 1, 1, out);
        expect(out.size() == 1 && out[0].x == 0 && out[0].y == 0 && out[0].width == 1 && out[0].height == 1,
               "tileFlagsToRects(1x1, non-1 truthy flag) -> exact 1x1 rect");

        // Vertical run merge & split: rows 0..1 have [1..3), row 2 has [1..2) -> 2 exact rects.
        const uint32_t grid[12] = {
            0, 1, 1, 0,
            0, 2, 3, 0,
            0, 9, 0, 0,
        };
        render::tileFlagsToRects(grid, 4, 3, 64, 48, out);
        expect(out.size() == 2 &&
               out[0].x == 16 && out[0].y == 0 && out[0].width == 32 && out[0].height == 32 &&
               out[1].x == 16 && out[1].y == 32 && out[1].width == 16 && out[1].height == 16,
               "tileFlagsToRects vertical run merge & split exact");

        // Out-of-range tile flag beyond width/height must NOT underflow uint32_t.
        const uint32_t oor[4] = {0, 1, 0, 1};
        render::tileFlagsToRects(oor, 2, 2, 16, 16, out);
        expect(out.empty(), "tileFlagsToRects clamps out-of-range tile flags without underflow");

        // Exact kMaxDamageRects (64) boundary: 64 disjoint rects stay 64; 65 collapse to 1 bbox!
        std::vector<uint32_t> flags64(16 * 16, 0);
        for (uint32_t i = 0; i < 64; ++i) {
            const uint32_t row = (i / 8) * 2;
            const uint32_t col = (i % 8) * 2;
            flags64[row * 16 + col] = 1;
        }
        render::tileFlagsToRects(flags64.data(), 16, 16, 256, 256, out);
        expect(out.size() == 64, "exactly kMaxDamageRects (64) disjoint tiles do NOT collapse");
        flags64[1 * 16 + 1] = 1;  // 65th disjoint run
        render::tileFlagsToRects(flags64.data(), 16, 16, 256, 256, out);
        expect(out.size() == 1 && out[0].x == 0 && out[0].y == 0 && out[0].width == 240 && out[0].height == 240,
               "65 (> kMaxDamageRects) disjoint tiles collapse to exact single bounding box");

        // Short stride guard in diffFrames
        const uint8_t bufA[16] = {};
        const uint8_t bufB[16] = {1};
        render::diffFrames(bufA, bufB, 4, 1, 8, out);  // stride 8 < 4*4=16
        expect(out.empty(), "diffFrames rejects stride < width*4 cleanly");
    }

    auto verifyDiffSoundness = [](const std::vector<uint8_t>& older,
                                  const std::vector<uint8_t>& newer,
                                  uint32_t w, uint32_t h, size_t stride,
                                  const char* label) -> std::vector<render::DamageRect> {
        std::vector<render::DamageRect> rects;
        render::diffFrames(older.data(), newer.data(), w, h, stride, rects);
        for (const auto& r : rects) {
            expect(r.width > 0 && r.height > 0 && r.x + r.width <= w && r.y + r.height <= h,
                   (std::string(label) + ": DamageRect in bounds and non-empty").c_str());
        }
        bool anyDiff = false;
        for (uint32_t y = 0; y < h; ++y) {
            for (uint32_t x = 0; x < w; ++x) {
                const size_t off = static_cast<size_t>(y) * stride + static_cast<size_t>(x) * 4;
                if (std::memcmp(older.data() + off, newer.data() + off, 4) != 0) {
                    anyDiff = true;
                    bool hit = false;
                    for (const auto& r : rects) {
                        if (x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height) { hit = true; break; }
                    }
                    expect(hit, (std::string(label) + ": every changed pixel is covered by DamageRects").c_str());
                }
            }
        }
        if (!anyDiff) expect(rects.empty(), (std::string(label) + ": unchanged frames emit 0 DamageRects").c_str());
        else expect(!rects.empty() && rects.size() <= render::kMaxDamageRects,
                    (std::string(label) + ": changed frames emit 1..kMaxDamageRects").c_str());
        return rects;
    };

    // 1. Unchanged + opposite corner pixels on odd dimensions (101x73) with padded stride.
    {
        const uint32_t w = 101, h = 73;
        const size_t stride = w * 4 + 12;
        std::vector<uint8_t> a(h * stride, 0x22), b = a;
        verifyDiffSoundness(a, b, w, h, stride, "diffFrames identical 101x73");
        b[0] = 0x99;
        b[(h - 1) * stride + (w - 1) * 4 + 2] = 0x77;
        expect(verifyDiffSoundness(a, b, w, h, stride, "diffFrames corners 101x73").size() == 2,
               "two opposite corner pixels yield 2 disjoint tile rects");
    }

    // 2. 50 deterministic pseudo-random sparse & dense diffs across odd/edge dimensions.
    uint64_t rng = 0x9E3779B97F4A7C15ULL;
    auto nextU32 = [&]() -> uint32_t {
        rng ^= rng >> 12;
        rng ^= rng << 25;
        rng ^= rng >> 27;
        return static_cast<uint32_t>((rng * 0x2545F4914F6CDD1DULL) >> 32);
    };
    const uint32_t dims[3][2] = {{17, 19}, {137, 91}, {160, 112}};
    for (int trial = 0; trial < 50; ++trial) {
        const uint32_t w = dims[trial % 3][0];
        const uint32_t h = dims[trial % 3][1];
        const size_t stride = w * 4 + (trial % 4) * 4;
        std::vector<uint8_t> a(h * stride, 0x33), b = a;
        const uint32_t edits = 1 + (nextU32() % 40u);
        for (uint32_t e = 0; e < edits; ++e) {
            const uint32_t x = nextU32() % w;
            const uint32_t y = nextU32() % h;
            b[static_cast<size_t>(y) * stride + static_cast<size_t>(x) * 4 + (e & 3u)] ^= 0x5A;
        }
        verifyDiffSoundness(a, b, w, h, stride, "diffFrames random");
    }
}

}  // namespace

inline int runDamageCompositorOracle() {
    std::cout << "[damage-compositor-oracle] Real diffDamage/coveringBounds/DamageHistory/diffFrames pixel-exact parity"
              << std::endl;
    gFail = 0;
    checkIncrementalDamageParity();
    checkDamageHistoryAndRectMerging();
    checkCpuFrameDamageOracle();
    if (gFail == 0) {
        std::cout << "  verified pixel-exact incremental vs full replay (1x & 2x HiDPI), DamageHistory & CPU frame diff"
                  << std::endl;
    }
    return gFail;
}

}  // namespace bro::damage_compositor_oracle
