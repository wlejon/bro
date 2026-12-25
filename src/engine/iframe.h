#pragma once

#include "engine/published_frame.h"
#include "render/surface.h"
#include "engine/mouse_dispatch_state.h"
#include "engine/sub_doc_animations.h"
#include "dom/document.h"
#include "dom/node_handle.h"
#include "render/command_buffer.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::canvas { class CanvasScene; }
namespace bro::util { struct ObjectURLData; }

namespace bro::engine {

struct SubDocRef;     // engine/sub_document.h
struct SubDocSource;  // engine/sub_document.h

/// An isolated sub-document hosted by an <iframe> element.
/// Owns its own DOM tree, canvas scenes, and input state.
struct IframeDoc {
    // Out of line (iframe.cpp), where CanvasScene is complete.
    IframeDoc();
    ~IframeDoc();
    IframeDoc(const IframeDoc&) = delete;
    IframeDoc& operator=(const IframeDoc&) = delete;

    // The <iframe>: a handle, since its document may free the element before
    // Iframes::sync tears this sub-document down.
    dom::ElementHandle element;
    uint64_t id = 0;                  // registry id for compositor texture resolve
    std::string src;                  // resolved src currently loaded (change detection)
    std::string page;                 // its URL (or file) without a fragment; "" for about: pages
    std::string attribute;            // the element's source attribute it was loaded for
    bool image = false;               // it shows a picture, not a page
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
    SubDocRecord recorded;                     // recordHostedDoc / replaySubDoc

    // Its fields as sub_document.h's build/tick/record/teardown take them.
    SubDocRef subDoc();
};

class Engine;

/// The <iframe> and <appview> sub-documents of the app's document, of the
/// secondary windows' and of one another (iframe.cpp):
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
    // Reconcile the sub-documents with the frame elements in every document's
    // tree: the app's, the secondary windows' and the frames' own. At the
    // raster-idle point: it frees the documents of frames that are gone.
    void sync();
    // Load the frames of `doc` that have not, and fire their `load`: at the end
    // of its own load, before its window's.
    void syncDocument(dom::Document* doc);
    // An <iframe> in a document has a page from the start: loads `el`'s now if
    // it has not, or gives it a blank one (nothing to load, or it failed). Its
    // `load` fires at the next sync.
    void ensure(dom::Element* el);
    // Every frame whose element is in `doc` goes, and those in them.
    void removeFramesOf(const dom::Document* doc);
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
    // `el` was inserted, or its src set: a blob: URL's bytes are taken now,
    // for the page may revoke it before the frame loads.
    void holdSource(const dom::Element* el);

    // Each sub-document's timers and frame callbacks; true when one needs
    // recording this frame.
    bool tick(double nowMs);

    // Every sub-document goes (their surfaces released first by the caller).
    void destroyAll();
    // A page reload: every sub-document goes and nothing queued survives.
    void reset();

private:
    void create(dom::Element* el, const std::string& srcAttr);
    // Build the sub-document `source` is, in `el`, and run it.
    void show(dom::Element* el, SubDocSource& source);
    void loadFrame(dom::Element* el);
    // Whether `el` may not show `page` where it is: a page inside itself, an
    // <appview> inside an <appview>, or frames nested too deep.
    bool refused(const dom::Element* el, const std::string& page) const;
    // Fire the `load`s due at the frames of `host` (null: at every frame).
    void fireLoads(const dom::Document* host = nullptr);
    void remove(IframeDoc* doc);
    // What is recorded with frame `id` drawn in it names its canvases.
    void forgetRecordingsOf(uint64_t id);
    void teardown(IframeDoc* doc);

    Engine& engine_;
    Docs docs_;
    uint64_t nextId_ = 1;
    std::vector<dom::ElementHandle> pendingReloads_;
    bool syncNeeded_ = false;
    int busy_ = 0;                          // frames being created: none is freed meanwhile
    std::vector<dom::ElementHandle> loads_;  // elements whose `load` is due
    // Keyed by Element::nodeId() (monotonic, never reused) so removed/reused
    // addresses can never alias a destroyed frame element. The source of a
    // frame that has no document of it: it failed, or names a blank page
    // (made when it is asked for, ensure).
    std::unordered_map<uint64_t, std::string> loadFailed_;
    // A frame its document navigated (navigate): the page its reload loads.
    std::unordered_map<uint64_t, std::string> navigations_;
    // What a frame's blob: src named when it was set (holdSource), until the
    // frame loads it.
    struct HeldSource {
        std::string url;
        std::shared_ptr<const util::ObjectURLData> data;
    };
    std::unordered_map<uint64_t, HeldSource> held_;
    // <appview>s their page stopped: not loaded until start().
    std::unordered_set<uint64_t> stopped_;
};

} // namespace bro::engine
