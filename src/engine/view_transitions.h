#pragma once

// View transitions of the app document (document.startViewTransition). One
// runs at a time:
//
//   capture    the page as it is, at the next frame: a recording of the whole
//              page, held on screen, and one of each element with a
//              view-transition-name (and of the page without them)
//   update     the page's callback changes the document meanwhile
//   animate    each name's old recording and its live element, in a group that
//              moves from the old box to the new one, as the
//              ::view-transition pseudo-elements: resolved by the cascade,
//              animated by the animation managers, painted over the page by
//              DrawTraversal::paintTransitionTree
//
// The old pictures are recordings, drawn by whichever renderer draws the page;
// a canvas, a scene or an iframe in one is copied as it was. The new ones are
// recorded again whenever the page changes.
//
// Everything is on the main thread. The engine makes one of these the first
// time a page asks (Engine::viewTransitions).

#include "css/cascade.h"
#include "dom/node_handle.h"
#include "dom/pseudo_id.h"
#include "layout/draw_traversal.h"
#include "layout/transition_box.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bro::gfx { class Image; }
namespace bro::render { struct LayerImage; struct LayerSurface; }

namespace bro::engine {

class Engine;

class ViewTransitions {
public:
    // What the script side is told, each call naming the transition as start()
    // did. callUpdate queues the page's callback, to run after this returns,
    // and is called once for every transition, skipped ones too; the rest may
    // settle promises at once.
    struct Client {
        std::function<void(uint64_t id)> callUpdate;
        std::function<void(uint64_t id)> ready;
        std::function<void(uint64_t id, const char* error, const std::string& message)> skipped;
        std::function<void(uint64_t id)> finished;
        // Queues finish(), for the tasks of the frame that ended the
        // animations to see the transition still there.
        std::function<void(uint64_t id)> callFinish;
    };

    explicit ViewTransitions(Engine& engine) : engine_(engine) {}
    ViewTransitions(const ViewTransitions&) = delete;
    ViewTransitions& operator=(const ViewTransitions&) = delete;

    void setClient(Client client) { client_ = std::move(client); }

    // A transition of the app document, in place of the one running (which is
    // skipped), `id` the script side's number for it, never 0 and never used
    // again. The page is captured at the next frame.
    void start(uint64_t id, std::vector<std::string> types);
    // The callback is done with: the animation starts, or with `ok` false (it
    // threw, or its promise rejected) the transition ends here, unannounced.
    void updateDone(uint64_t id, bool ok);
    // Ends it without the rest of its animation. Nothing for one that is over.
    void skip(uint64_t id, const char* error, const std::string& message);
    void skipCurrent(const char* error, const std::string& message) { if (active()) skip(id_, error, message); }
    void setTypes(uint64_t id, std::vector<std::string> types);
    // While held it stays after its animations are over (waitUntil).
    void hold(uint64_t id, bool on) { if (active() && id == id_) holding_ = on; }
    // Ends it, unless something of it has begun to move again or holds it.
    void finish(uint64_t id);

    bool active() const { return phase_ != Phase::None; }
    // The page is drawn by record(), not by a plain walk.
    bool showing() const { return phase_ == Phase::Updating || phase_ == Phase::Animating; }

    // Once a frame, the document laid out: captures what waits for it, runs
    // the animations, ends a transition whose animations are over.
    void frame();
    // The page into the recording renderer's buffer, its viewport `w` x `h` at
    // `scrollY`, up to where the engine's overlays go.
    void record(int w, int h, float scrollY);

    // The computed style of a pseudo-element of the running transition; null
    // for one there is not.
    const htmlayout::css::ComputedStyle* styleOf(dom::PseudoId pseudo);

    // What an element that is a layer of its own (a canvas, a video, a scene)
    // shows now, as a picture; null when it shows nothing.
    std::shared_ptr<const gfx::Image> stillOf(const layout::DrawTraversal::LayerBreak& lb);

    // The document is going away: everything of it is let go of, and nobody told.
    void drop();

private:
    using Style = htmlayout::css::ComputedStyle;
    using Vars = std::vector<std::pair<const char*, std::string>>;
    enum class Phase : uint8_t { None, Capture, Updating, Animating };

    // Where a captured element's border box is, as its group's width, height
    // and transform. `m` takes a point of the box to the viewport, in the
    // order of matrix().
    struct Placement {
        float w = 0, h = 0;
        float m[6] = {1, 0, 0, 1, 0, 0};
        std::string transform = "matrix(1, 0, 0, 1, 0, 0)";
    };
    struct Picture {
        std::shared_ptr<const render::CommandBuffer> commands;
        float x = 0, y = 0, w = 0, h = 0;
    };
    struct Group {
        std::string name;
        std::string classes;  // " a b", as they follow the name
        std::string outer;    // the group it is in (view-transition-group), "" for none
        dom::PseudoId group{}, pair{}, inner{}, oldId{}, newId{};
        bool hasOld = false, hasNew = false;
        Picture before;
        Placement from;
        // The element's own, which its group takes over.
        std::string blend = "normal", backdrop = "none";
        dom::ElementHandle live;
        Picture now;
        Placement to;
    };
    struct Walk;  // the traversal set up for a recording of this class's

    dom::Element* root() const { return root_.get(); }
    std::unordered_set<dom::Element*> named(dom::Element* root) const;
    // The page's recordings, the first its own (DrawTraversal::drawCaptured).
    std::vector<layout::DrawTraversal::CapturedPicture> recordPictures(dom::Element* root, int w, int h, float scrollY,
                                                                       const std::unordered_set<dom::Element*>& captured);
    void capture();
    void activate();
    void refresh(int w, int h, float scrollY);
    static Placement placementOf(dom::Element* root, dom::Element* el, float w, float h, float scrollY);
    // `p` as seen from the box at `outer`.
    static Placement within(const Placement& p, const Placement& outer);
    static void readOwn(Group& group, const dom::Element* el);
    // The pictures' names (empty: the page's own, when the root has none).
    // False, the transition skipped, when two of them have one name.
    bool namesOf(const std::vector<layout::DrawTraversal::CapturedPicture>& pictures, std::vector<std::string>& names);
    // The live pictures, each to its group.
    void adopt(const std::vector<layout::DrawTraversal::CapturedPicture>& pictures, int w, int h, float scrollY);

    void resolveTree();
    Style resolve(const std::string& name, dom::PseudoId pseudo, const Style& parent, const Vars& vars,
                  const Placement* from = nullptr);
    void setGroupStart(dom::PseudoId group, const Placement& from);
    std::shared_ptr<const gfx::Image> copyOf(const render::LayerSurface& surface);
    std::shared_ptr<const gfx::Image> copyOf(const render::LayerImage& image);
    // An animation of a pseudo-element of it runs, or is paused.
    bool moving() const;
    // Its pseudo-elements and pictures go, and the page is drawn as ever.
    void end();

    Engine& engine_;
    Client client_;

    // The transition there is.
    uint64_t id_ = 0;
    Phase phase_ = Phase::None;
    dom::Document* doc_ = nullptr;
    dom::ElementHandle root_;
    double heldSince_ = 0;                                  // when the callback was asked for
    int w_ = 0, h_ = 0;                                     // the viewport it was captured in
    std::shared_ptr<const render::CommandBuffer> held_;     // the page as it was, whole
    std::vector<Group> groups_;
    bool lost_ = false;                                     // a live element is rendered no more
    bool holding_ = false;                                  // the page has asked for it to stay
    bool finishing_ = false;                                // finish() is queued

    // The page now, less what its groups show (nothing when one is the root's).
    Picture page_;
    bool pageInGroup_ = false;
    // What the live pictures were recorded at, and whether they stand until
    // the document is stamped.
    struct { int w = 0, h = 0; float scrollY = 0; uint64_t epoch = 0; bool reusable = false; } live_;

    layout::TransitionBox tree_;
    std::unordered_map<dom::PseudoId, Style> transitioning_;  // last styles of those with a transition
};

} // namespace bro::engine
