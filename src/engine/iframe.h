#pragma once

#include "engine/published_frame.h"
#include "engine/mouse_dispatch_state.h"
#include "engine/sub_doc_animations.h"
#include "dom/document.h"
#include "dom/node_handle.h"
#include "render/command_buffer.h"
#include "render/skia_image.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::canvas { class CanvasScene; }

namespace bro::engine {

struct SubDocRef;  // engine/sub_document.h

/// An isolated sub-document hosted by an <iframe> element in the app document.
/// Owns its own DOM tree, canvas scenes, and input state.
struct IframeDoc {
    // Out of line (iframe.cpp), where CanvasScene is complete.
    IframeDoc();
    ~IframeDoc();
    IframeDoc(const IframeDoc&) = delete;
    IframeDoc& operator=(const IframeDoc&) = delete;

    // The <iframe> in the app document: a handle, since the app document may
    // free the element before syncIframes tears this sub-document down.
    dom::ElementHandle element;
    uint64_t id = 0;                  // registry id for compositor texture resolve
    std::string src;                  // resolved src currently loaded (change detection)
    std::vector<std::unique_ptr<canvas::CanvasScene>> canvasScenes;
    SubDocAnimations animations;      // its transitions and animations (before `document`: outlives it)
    std::unique_ptr<dom::Document> document;
    MouseDispatchState mouseState;    // per-doc click/dblclick tracking
    dom::ElementHandle hoveredElement;  // sub-doc :hover target (null once freed)
    int boxW = 0, boxH = 0;           // last content-box size laid out
    render::CommandBuffer cmdBuffer;
    // Drawn by the raster thread: `surface` this replay, `spare` the last
    // one's (a GPU image the compositor may still be sampling), swapped after.
    render::LayerSurface surface;
    render::LayerSurface spare;
    int surfW = 0, surfH = 0;
    PublishedFrame published;                  // what the compositor draws
    SubDocRecord recorded;                     // recordSubDoc / replaySubDoc

    // Its fields as sub_document.h's build/tick/record/teardown take them.
    SubDocRef subDoc();
};

class Engine;

/// The app document's <iframe> and <appview> sub-documents (iframe.cpp):
/// reconciled with the elements in the tree, laid out at each element's
/// content box, reloaded, stopped and started (an <appview>'s page), and
/// ticked. Each is a full, isolated bro app: its own JS realm, DOM tree,
/// timers and canvas scenes. Tearing one down frees what the raster thread
/// may be replaying, so reloads are queued from script and done at the
/// frame's raster-idle point (processPendingReloads).
class Iframes {
public:
    using Docs = std::vector<std::unique_ptr<IframeDoc>>;

    explicit Iframes(Engine& engine);
    ~Iframes();

    const Docs& docs() const { return docs_; }
    bool empty() const { return docs_.empty(); }

    IframeDoc* forElement(const dom::Element* el) const;
    IframeDoc* byId(uint64_t id) const;
    IframeDoc* forDocument(const dom::Document* doc) const;
    bool isDocument(const dom::Document* doc) const { return forDocument(doc) != nullptr; }

    // The app document's structure changed: the next sync looks for frames
    // that came or went.
    void markStructureChanged() { syncNeeded_ = true; }
    void syncIfNeeded();
    // Reconcile the sub-documents with the frame elements in the tree.
    void sync();
    // Catch a sub-document up with its element's content box: its media
    // viewport, layout, innerWidth/innerHeight and a 'resize' event.
    void syncBox(IframeDoc& d);
    void syncAllBoxes();

    // Queued (see above): reload from src, stop or start an <appview>.
    void reload(dom::Element* el);
    void stop(dom::Element* el);
    void start(dom::Element* el);
    bool stopped(const dom::Element* el) const;
    // The frame showing `doc` reloads; false when `doc` is not a frame's.
    bool reloadForDocument(const dom::Document* doc);
    // A frame's document navigated to `src`: it loads that page.
    void navigate(dom::Element* el, std::string src);
    void processPendingReloads();

    // Each sub-document's timers and frame callbacks; true when one needs
    // recording this frame.
    bool tick(double nowMs);

    // Every sub-document goes (their surfaces released first by the caller).
    void destroyAll();
    // A page reload: every sub-document goes and nothing queued survives.
    void reset();

private:
    void create(dom::Element* el, const std::string& srcAttr);
    void teardown(IframeDoc* doc);

    Engine& engine_;
    Docs docs_;
    uint64_t nextId_ = 1;
    std::vector<dom::ElementHandle> pendingReloads_;
    bool syncNeeded_ = false;
    // Keyed by Element::nodeId() (monotonic, never reused) so removed/reused
    // addresses can never alias a destroyed frame element.
    std::unordered_map<uint64_t, std::string> loadFailed_;
    // A frame its document navigated (navigate): the page its reload loads.
    std::unordered_map<uint64_t, std::string> navigations_;
    // <appview>s their page stopped: not loaded until start().
    std::unordered_set<uint64_t> stopped_;
};

} // namespace bro::engine
