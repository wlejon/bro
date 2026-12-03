#pragma once

// The app document's 2D canvas scenes, and the registry the compositor finds
// every scene by (its layers name a scene by id). A sub-document's scenes
// are its own document's, parked in its list; they are registered here too.

#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace bro::canvas { class CanvasScene; }
namespace bro::dom { class Document; }

namespace bro::engine {

class CanvasScenes {
public:
    using List = std::vector<std::unique_ptr<canvas::CanvasScene>>;

    CanvasScenes();
    ~CanvasScenes();
    CanvasScenes(const CanvasScenes&) = delete;
    CanvasScenes& operator=(const CanvasScenes&) = delete;

    // The app document's scenes, in creation order.
    const List& all() const { return scenes_; }
    // An app-document scene: kept here and registered.
    void add(std::unique_ptr<canvas::CanvasScene> scene);
    // A sub-document's scene, which its document's list keeps: registered only.
    void track(canvas::CanvasScene* scene);
    canvas::CanvasScene* byId(uint64_t id) const;

    // Windowed: the scenes whose canvas has gone (CanvasScene::elementGone)
    // let go of it and wait in `parked` until the raster thread, which may be
    // drawing them, is idle (releaseParked).
    void parkGone();
    bool hasParked() const { return !parked_.empty(); }
    void releaseParked();
    // Headless (no raster thread): those scenes go now. A canvas still in
    // `doc` lets go of its scene first.
    void dropGone(dom::Document* doc);

    // Every scene goes (a reload, shutdown).
    void clear();

private:
    List scenes_;
    List parked_;
    std::unordered_map<uint64_t, canvas::CanvasScene*> registry_;
};

} // namespace bro::engine
