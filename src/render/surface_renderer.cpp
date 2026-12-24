#include "render/surface_renderer.h"

#include <utility>

namespace bro::render {

void SurfaceRenderer::beginFrame(int, int) {
    leaveSurface();
    inFrame_ = true;
}

void SurfaceRenderer::endFrame() {
    leaveSurface();
    inFrame_ = false;
    submit();
    auto callbacks = std::exchange(afterSubmit_, {});
    for (auto& fn : callbacks) fn();
}

void SurfaceRenderer::afterSubmit(std::function<void()> fn) { afterSubmit_.push_back(std::move(fn)); }

LayerSurface SurfaceRenderer::switchSurface(LayerSurface next, const gfx::IRect* damage, int originX, int originY) {
    LayerSurface prev = surface_;
    leaveSurface();
    if (!inFrame_) submit();
    surface_ = std::move(next);
    if (!surface_) return prev;

    std::unique_ptr<gfx::DisplayList> list;
    if (spare_.empty()) {
        list = std::make_unique<gfx::DisplayList>();
    } else {
        list = std::move(spare_.back());
        spare_.pop_back();
    }
    damage_ = damage ? *damage : gfx::IRect{};
    startCanvas(std::move(list), surface_.width(), surface_.height());
    if (damage) {
        canvas_->clipRect(gfx::Rect::of(*damage), false);
        canvas_->clear();
        canvas_->save();
        minSaveCount_ = 2;
    } else {
        canvas_->clear();
    }
    if (originX || originY) canvas_->translate(float(-originX), float(-originY));
    if (deviceScale_ != 1.0f) canvas_->scale(deviceScale_, deviceScale_);
    canvas_->save();
    return prev;
}

void SurfaceRenderer::leaveSurface() {
    if (std::unique_ptr<gfx::DisplayList> list = finishCanvas()) {
        if (surface_.texture) {
            drawn_.push_back({std::move(list), surface_.texture, damage_});
        } else {
            gfx::draw(*list, surface_.bitmap->pixels());
            recycle(std::move(list));
        }
    }
    surface_.reset();
}

void SurfaceRenderer::recycle(std::unique_ptr<gfx::DisplayList> list) {
    list->clear();
    if (spare_.size() < 16) spare_.push_back(std::move(list));
}

void SurfaceRenderer::submit() {
    if (drawn_.empty()) return;
    std::vector<gfx::Gpu::Part> parts;
    for (const Drawn& d : drawn_) parts.push_back({d.list.get(), d.to, d.only});
    gpu_->draw(parts);
    for (Drawn& d : drawn_) recycle(std::move(d.list));
    drawn_.clear();
}

void SurfaceRenderer::fitLayerSurface(LayerSurface& surf, int width, int height) {
    if (surf && surf.width() == width && surf.height() == height) return;
    surf = createLayerSurface(width, height);
}

} // namespace bro::render
