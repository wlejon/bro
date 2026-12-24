// Shared sub-document core — the build / teardown / record / replay / capture
// machinery behind every isolated document the engine hosts inside another one.

#pragma once

#include "engine/engine.h"
#include "render/surface.h"
#include "engine/app_loader.h"
#include "engine/sub_doc_animations.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::engine {

/// By-reference view of the members every hosted sub-document shares.
struct SubDocRef {
    std::vector<std::unique_ptr<canvas::CanvasScene>>& canvasScenes;
    std::unique_ptr<dom::Document>& document;
    dom::ElementHandle& hoveredElement;
    int& boxW;
    int& boxH;
    render::CommandBuffer& cmdBuffer;
    render::LayerSurface& surface;
    render::LayerSurface& spare;
    int& surfW;
    int& surfH;
    PublishedFrame& published;
    SubDocRecord& recorded;
    SubDocAnimations& animations;
};

/// A sub-app loaded off disk.
struct SubDocSource {
    bool ok = false;
    std::string appDir;       // directory the app was loaded from
    std::string resolvedSrc;  // src resolved against the parent's base path
    std::string urlSuffix;    // the src's query and fragment ("?a=1#x"), kept for its URL
    AppManifest manifest;
    std::string html;
    std::string authorStyles;
};

/// Resolve `srcAttr` against `basePath` (honouring asset mounts) and load the
/// bro app it names.
SubDocSource loadSubDocSource(const std::string& basePath, const std::string& srcAttr,
                              const util::AssetMounts* mounts, const char* what);

/// Parse the loaded HTML into a fresh Document whose media context is the
/// sub-doc's own box, its transitions and animations on `clock` (the engine's
/// scaled clock), and the viewer's colour scheme and what they ask of pages.
void buildSubDocDocument(SubDocRef d, const SubDocSource& src, const std::string& colorScheme,
                         const dom::ViewerPrefs& viewer, float resolution, std::function<double()> clock);

/// Execute scripts for a sub-document.
void runSubDocScripts(SubDocRef d, const SubDocSource& src, Engine* engine, bool isChild);

/// Replaced elements + the first style/layout pass at the box size.
void finishSubDocLoad(SubDocRef d, const SubDocSource& src,
                      render::Renderer* renderer, const std::function<broaudio::Engine*()>& audio,
                      layout::ShapedTextMetrics& metrics);

/// Log a clear warning for each <iframe> in a sub-document that cannot host one.
void warnNestedIframes(SubDocRef d, const char* what);

/// Report whether it needs (re)recording this frame — never recorded, DOM changed, or animating.
bool tickSubDoc(SubDocRef d, double nowMs);

/// Main thread: style + lay the sub-document out at its box, stage its canvas
/// commands, and record its paint into `cmdBuffer`.
void recordSubDoc(SubDocRef d, render::RecordingRenderer* rec,
                  layout::DrawTraversal* traversal, layout::ShapedTextMetrics& metrics);

/// Raster thread: replay `cmdBuffer` into a box-sized surface and publish it
/// (a GPU image once `renderer` has submitted it, at endFrame).
void replaySubDoc(SubDocRef d, render::SurfaceRenderer* renderer);

/// Draw a canvas where it lies in a sub-document or panel (one surface, its
/// canvases drawn into it), at what it shows now.
void drawCanvasInline(render::SurfaceRenderer& renderer, canvas::CanvasScene& scene, float x, float y, float w, float h);

/// Synchronous main-thread capture: replay `cmdBuffer` into a throwaway surface.
std::vector<uint8_t> captureSubDoc(SubDocRef d, render::SurfaceRenderer* surfaces,
                                   int& outW, int& outH);

/// Tear one sub-document down.
void teardownSubDoc(SubDocRef d);

} // namespace bro::engine
