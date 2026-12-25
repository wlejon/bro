// Shared sub-document core — the build / teardown / record / replay / capture
// machinery behind every isolated document the engine hosts inside another one.

#pragma once

#include "dom/document.h"
#include "engine/engine.h"
#include "render/surface.h"
#include "engine/app_loader.h"
#include "engine/sub_doc_animations.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::util { struct ObjectURLData; }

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
    std::vector<dom::Document::AuthorSheet> sheets;  // one for each linked sheet, in order
    std::string xmlType;      // the content type of an XML page (XHTML, SVG), else ""
    bool image = false;       // a page made to show one picture
};

/// Resolve `srcAttr` against `basePath` (honouring asset mounts) and load the
/// bro app it names. A blob: URL is a page of its own, based at `basePath`:
/// markup as it is, an image or text shown, a PDF viewed. `held` is what the
/// URL named when it was set, for one revoked since (null: looked up here).
/// An image file, and a data: URL of an image, is a page showing it. Any other
/// data: URL is refused: the web gives it an origin of its own, and here it
/// would run as the app's page.
SubDocSource loadSubDocSource(const std::string& basePath, const std::string& srcAttr,
                              const util::AssetMounts* mounts, const char* what,
                              std::shared_ptr<const util::ObjectURLData> held = nullptr);

/// An <iframe>'s srcdoc as a page (its URL about:srcdoc), and the page a frame
/// that names none shows (about:blank), both based at the frame's own page.
SubDocSource srcdocSource(const std::string& basePath, const std::string& html, const util::AssetMounts* mounts);
SubDocSource blankSource(const std::string& basePath);

/// A data: URL as a page, based at `basePath`: what loadSubDocSource refuses a
/// page, for a window whose opener may run what it likes in the app
/// (WindowHostOptions::dataPages).
SubDocSource dataSource(const std::string& basePath, const std::string& url, const util::AssetMounts* mounts,
                        const char* what);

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

/// Report whether it needs (re)recording this frame — never recorded, DOM changed, or animating.
bool tickSubDoc(SubDocRef d, double nowMs);

/// Raster thread: replay `cmdBuffer` (Engine::Impl::recordHostedDoc's) into a
/// box-sized surface and publish it (a GPU image once `renderer` has submitted
/// it, at endFrame).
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
