// The parts of a page that become pictures, drawn by the CPU.

#include "pdf/write/content.h"
#include "pdf/write/painter.h"

#include "gfx/cpu.h"

#include <algorithm>
#include <cmath>

namespace bro::pdf::write {

float Painter::blurScale(float sigma) const {
    // A blur has nothing finer in it than its own width.
    const float wide = std::max(sigma * now_.matrix.meanScale(), 1e-3f);
    return std::clamp(6.0f / wide, 0.5f, std::max(0.5f, pool_.dpi / 96));
}

std::unique_ptr<Painter::Raster> Painter::makeRaster(gfx::Rect part, float scale) const {
    if (part.empty() || !part.finite()) return nullptr;
    constexpr float kMost = 36e6f;   // pixels
    const float area = part.width() * part.height() * scale * scale;
    if (area > kMost) scale *= std::sqrt(kMost / area);
    auto r = std::make_unique<Raster>();
    r->left = part.left;
    r->top = part.top;
    r->scale = scale;
    r->base = gfx::Matrix::scale(scale, scale) * gfx::Matrix::translate(-part.left, -part.top);
    const int w = std::max(1, int(std::ceil(part.width() * scale))), h = std::max(1, int(std::ceil(part.height() * scale)));
    r->canvas = std::make_unique<gfx::Canvas>(r->list, w, h);
    return r;
}

void Painter::placeRaster(Raster& r) {
    r.canvas->restoreToCount(1);
    gfx::IRect ink;
    for (const gfx::Op& op : r.list.ops) ink = ink.join(op.bounds);
    ink = ink.intersect({0, 0, r.list.width, r.list.height});
    if (ink.empty()) return;
    const size_t stride = size_t(ink.width()) * 4;
    std::vector<uint8_t> px(stride * size_t(ink.height()), 0);
    gfx::draw(r.list, {px.data(), stride, ink});
    const int object = pool_.images.pixels(px.data(), ink.width(), ink.height(), stride, true);
    if (object == 0) return;
    markRaster(r);
    const Marked mark(*this, r.decoration ? 0 : r.subjects.empty() ? subject_ : r.subjects.front());
    useState(r.alpha, r.blend);
    const float w = float(ink.width()) / r.scale, h = float(ink.height()) / r.scale;
    placeImage(object, {w, 0, 0, -h, r.left + float(ink.left) / r.scale, r.top + float(ink.top) / r.scale + h});
}

// ---- What lies under ----------------------------------------------------------------

void Painter::startUnder() {
    under_ = std::make_unique<Under>();
    under_->scale = std::min(pool_.dpi, 200.0f) / 96;
    under_->width = std::max(1, int(std::ceil(width_ * under_->scale)));
    under_->height = std::max(1, int(std::ceil(height_ * under_->scale)));
    under_->pixels.assign(size_t(under_->width) * size_t(under_->height) * 4, 255);   // paper
    under_->base = gfx::Matrix::scale(under_->scale, under_->scale);
    under_->canvas = std::make_unique<gfx::Canvas>(under_->list, under_->width, under_->height);
    under_->canvas->setMatrix(under_->base);
}

void Painter::drawUnder() {
    if (under_->list.empty()) return;
    gfx::draw(under_->list, {under_->pixels.data(), size_t(under_->width) * 4, {0, 0, under_->width, under_->height}});
    under_->list.clear();
    under_->canvas->listCleared();
}

void Painter::drawBackdrop(const gfx::Layer& layer, const gfx::RRect& box) {
    wantedBackdrop_ = true;
    if (now_.recolour) wantedPictures_ = true;
    mirror([&](gfx::Canvas& c) {
        const int count = c.save();
        c.clipRRect(box);
        c.saveLayer(layer);
        c.restoreToCount(count);
    });
    if (rastering() || !under_ || stack_.size() > under_->mutedAbove) return;
    drawUnder();
    const float k = under_->scale;
    const gfx::Rect seen = now_.matrix.map(box.rect).intersect(now_.clip);
    if (seen.empty()) return;
    const gfx::IRect part = gfx::Rect{seen.left * k, seen.top * k, seen.right * k, seen.bottom * k}.roundOut().intersect(
        {0, 0, under_->width, under_->height});
    if (part.empty()) return;
    const size_t stride = size_t(under_->width) * 4;
    const int object = pool_.images.pixels(under_->pixels.data() + size_t(part.top) * stride + size_t(part.left) * 4,
                                           part.width(), part.height(), stride, true);
    if (object == 0) return;
    gfx::Path shape;
    if (box.isRect()) shape.addRect(box.rect);
    else shape.addRRect(box);
    const Marked mark(*this, 0);
    useState(1, gfx::Blend::SrcOver);
    const Ink was = stream().ink;
    out() += "q\n";
    if (putPath(out(), shape, now_.matrix)) out() += "W n\n";
    const float w = float(part.width()) / k, h = float(part.height()) / k;
    placeImage(object, {w, 0, 0, -h, float(part.left) / k, float(part.top) / k + h});
    out() += "Q\n";
    stream().ink = was;
}

} // namespace bro::pdf::write
