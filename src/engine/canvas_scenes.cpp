#include "engine/canvas_scenes.h"

#include "canvas/canvas_scene.h"
#include "dom/document.h"
#include "dom/element.h"

#include <algorithm>

namespace bro::engine {

CanvasScenes::CanvasScenes() = default;
CanvasScenes::~CanvasScenes() = default;

void CanvasScenes::add(std::unique_ptr<canvas::CanvasScene> scene) {
    if (!scene) return;
    registry_[scene->sceneId()] = scene.get();
    scenes_.push_back(std::move(scene));
}

void CanvasScenes::track(canvas::CanvasScene* scene) {
    if (scene) registry_[scene->sceneId()] = scene;
}

canvas::CanvasScene* CanvasScenes::byId(uint64_t id) const {
    if (!id) return nullptr;
    auto it = registry_.find(id);
    return it == registry_.end() ? nullptr : it->second;
}

void CanvasScenes::parkGone() {
    for (auto it = scenes_.begin(); it != scenes_.end();) {
        canvas::CanvasScene* cs = it->get();
        if (!cs->elementGone()) {
            ++it;
            continue;
        }
        if (auto* el = static_cast<dom::Element*>(cs->backingElement())) el->setCanvasScene(nullptr);
        registry_.erase(cs->sceneId());
        parked_.push_back(std::move(*it));
        it = scenes_.erase(it);
    }
}

void CanvasScenes::releaseParked() { parked_.clear(); }

void CanvasScenes::dropGone(dom::Document* doc) {
    scenes_.erase(std::remove_if(scenes_.begin(), scenes_.end(),
                                 [this, doc](const auto& cs) {
                                     if (!cs->elementGone()) return false;
                                     if (auto* el = static_cast<dom::Element*>(cs->backingElement())) {
                                         if (doc && doc->isNodeLive(el)) el->setCanvasScene(nullptr);
                                     }
                                     registry_.erase(cs->sceneId());
                                     return true;
                                 }),
                  scenes_.end());
}

void CanvasScenes::clear() {
    parked_.clear();
    scenes_.clear();
    registry_.clear();
}

} // namespace bro::engine
