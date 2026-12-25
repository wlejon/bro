#include "pdf/write/script.h"

#include <algorithm>
#include <memory>
#include <utility>

namespace bro::pdf::write {

namespace {

constexpr float kSlack = 2;   // px, for what is drawn a little larger than it says

// How far a shape's paint goes past it.
gfx::Rect inked(gfx::Rect box, const gfx::Paint& paint) {
    if (paint.stroke) {
        const gfx::Stroke& s = *paint.stroke;
        const float reach = std::max(s.width, 1.0f) * (s.join == gfx::Stroke::Join::Miter ? std::max(1.0f, s.miterLimit) : 1.5f);
        box = box.outset(reach, reach);
    }
    return box.outset(paint.blur * 3, paint.blur * 3);
}

// Whether a layer changes what lies under it where nothing is in it.
bool cuts(const gfx::Layer& layer) {
    return layer.luminance || layer.blend == gfx::Blend::Src || !blendName(layer.blend);
}

} // namespace

// ---- Keeping -------------------------------------------------------------------------

void Script::reach(float top, float bottom) {
    now_.top = std::min(now_.top, top);
    now_.bottom = std::max(now_.bottom, bottom);
}

void Script::set(std::function<void(Painter&, const gfx::Matrix&)> run) {
    Op op;
    op.kind = Kind::Set;
    op.run = std::move(run);
    ops_.push_back(std::move(op));
}

void Script::draw(const gfx::Rect& box, std::function<void(Painter&, const gfx::Matrix&)> run) {
    const gfx::Rect r = now_.matrix.map(box).outset(kSlack, kSlack).intersect(now_.clip);
    if (r.empty()) return;
    Op op;
    op.subject = subject_;
    op.top = r.top;
    op.bottom = r.bottom;
    op.run = std::move(run);
    ops_.push_back(std::move(op));
    reach(r.top, r.bottom);
}

void Script::open(Op op) {
    State before = now_;
    stack_.push_back(std::move(before));
    now_.group = ops_.size();
    now_.top = 1e30f;
    now_.bottom = -1e30f;
    ops_.push_back(std::move(op));
}

void Script::close() {
    const State done = std::exchange(now_, stack_.back());
    stack_.pop_back();
    Op& op = ops_[done.group];
    op.end = ops_.size();
    op.top = std::min(op.top, done.top);
    op.bottom = std::max(op.bottom, done.bottom);
    if (!op.always) reach(op.top, op.bottom);
}

void Script::save() {
    Op op;
    op.kind = Kind::Group;
    op.top = 1e30f, op.bottom = -1e30f;
    op.run = [](Painter& p, const gfx::Matrix&) { p.save(); };
    open(std::move(op));
}

void Script::saveLayer(const gfx::Layer& layer) {
    Op op;
    op.kind = Kind::Group;
    op.top = 1e30f, op.bottom = -1e30f;
    op.always = cuts(layer);
    op.whole = layer.filter != nullptr;
    const gfx::Rect bounds = layer.bounds ? now_.matrix.map(*layer.bounds).outset(kSlack, kSlack).intersect(now_.clip) : now_.clip;
    if (op.whole) op.top = bounds.top, op.bottom = bounds.bottom;
    op.run = [layer](Painter& p, const gfx::Matrix&) { p.saveLayer(layer); };
    open(std::move(op));
    now_.clip = bounds;
}

void Script::restore() {
    if (!stack_.empty()) close();
}

void Script::finish() {
    while (!stack_.empty()) close();
}

void Script::setMatrix(const gfx::Matrix& m) {
    now_.matrix = m;
    set([m](Painter& p, const gfx::Matrix& base) { p.setMatrix(base * m); });
}

void Script::clipPath(const gfx::Path& path, bool outside) {
    set([path, outside](Painter& p, const gfx::Matrix&) { p.clipPath(path, outside); });
    if (!outside) now_.clip = now_.clip.intersect(path.empty() ? gfx::Rect{} : now_.matrix.map(path.controlBounds()));
}

void Script::clipRect(const gfx::Rect& r) {
    set([r](Painter& p, const gfx::Matrix&) { p.clipRect(r); });
    now_.clip = now_.clip.intersect(r.empty() ? gfx::Rect{} : now_.matrix.map(r));
}

void Script::clipRRect(const gfx::RRect& r, bool outside) {
    set([r, outside](Painter& p, const gfx::Matrix&) { p.clipRRect(r, outside); });
    if (!outside) now_.clip = now_.clip.intersect(r.rect.empty() ? gfx::Rect{} : now_.matrix.map(r.rect));
}

void Script::drawPath(const gfx::Path& path, const gfx::Paint& paint) {
    if (path.empty()) return;
    draw(inked(path.controlBounds(), paint), [path, paint](Painter& p, const gfx::Matrix&) { p.drawPath(path, paint); });
}

void Script::drawRect(const gfx::Rect& r, const gfx::Paint& paint) {
    draw(inked(r, paint), [r, paint](Painter& p, const gfx::Matrix&) { p.drawRect(r, paint); });
}

void Script::drawRRect(const gfx::RRect& r, const gfx::Paint& paint) {
    draw(inked(r.rect, paint), [r, paint](Painter& p, const gfx::Matrix&) { p.drawRRect(r, paint); });
}

void Script::drawAround(const gfx::RRect& r, const gfx::Paint& paint) {
    if (now_.clip.empty()) return;
    Op op;
    op.subject = subject_;
    op.top = now_.clip.top;
    op.bottom = now_.clip.bottom;
    op.run = [r, paint](Painter& p, const gfx::Matrix&) { p.drawAround(r, paint); };
    ops_.push_back(std::move(op));
    reach(now_.clip.top, now_.clip.bottom);
}

void Script::drawImage(const gfx::ImageRef& image, const gfx::Rect& src, const gfx::Rect& dst, gfx::Sampling sampling,
                       const gfx::Paint& paint) {
    if (!image || src.empty() || dst.empty()) return;
    draw(dst, [image, src, dst, sampling, paint](Painter& p, const gfx::Matrix&) { p.drawImage(image, src, dst, sampling, paint); });
}

void Script::drawText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y, const gfx::Paint& paint,
                      bool selectable) {
    if (blob.runs.empty()) return;
    struct Text {
        render::TextBlob blob;
        std::vector<GlyphText> texts;
    };
    const auto kept = std::make_shared<const Text>(Text{blob, {texts.begin(), texts.end()}});
    const gfx::Rect bounds = blob.bounds.empty() ? gfx::Rect{0, -1, 1, 1} : blob.bounds;
    draw(inked(bounds.offset(x, y), paint), [kept, x, y, paint, selectable](Painter& p, const gfx::Matrix&) {
        p.drawText(kept->blob, kept->texts, x, y, paint, selectable);
    });
}

void Script::drawBackdrop(const gfx::Layer& layer, const gfx::RRect& box) {
    draw(box.rect, [layer, box](Painter& p, const gfx::Matrix&) { p.drawBackdrop(layer, box); });
}

void Script::put(const gfx::Rect& box, std::function<void(Painter&)> what) {
    draw(box, [what = std::move(what)](Painter& p, const gfx::Matrix&) { what(p); });
}

void Script::unless(const gfx::Rect& box, std::function<bool(Painter&)> taken, const std::function<void()>& what) {
    const gfx::Rect r = now_.matrix.map(box).outset(kSlack, kSlack).intersect(now_.clip);
    Op op;
    op.kind = Kind::Unless;
    op.subject = subject_;
    op.top = 1e30f, op.bottom = -1e30f;
    if (!r.empty()) op.top = r.top, op.bottom = r.bottom;
    op.taken = std::move(taken);
    const size_t depth = stack_.size();
    open(std::move(op));
    what();
    while (stack_.size() > depth) close();
}

void Script::beginPage() {
    Op op;
    op.kind = Kind::Page;
    op.always = true;
    op.run = [m = now_.matrix](Painter& p, const gfx::Matrix& page) { p.setMatrix(page * m); };
    open(std::move(op));
}

void Script::endPage() {
    if (stack_.empty()) return;
    close();
    // The groups it is in are on every page too.
    reach(-1e30f, 1e30f);
}

// ---- Drawing ----------------------------------------------------------------------------

void Script::play(Painter& p, float y, bool decoration) const {
    const gfx::Rect clip = p.clipBounds();
    if (clip.empty()) return;
    View view;
    view.page = p.matrix();
    view.base = view.page * gfx::Matrix::translate(0, y);
    view.decoration = decoration;
    view.top = -1e30f;
    view.bottom = 1e30f;
    if (view.base.isScaleTranslate() && view.base.d > 0) {
        view.top = (clip.top - view.base.f) / view.base.d - kSlack;
        view.bottom = (clip.bottom - view.base.f) / view.base.d + kSlack;
    }
    p.save();
    p.setMatrix(view.base);
    range(p, 0, ops_.size(), view);
    p.setSubject(0);
    p.restore();
}

void Script::range(Painter& p, size_t from, size_t to, const View& view) const {
    for (size_t i = from; i < to;) {
        const Op& op = ops_[i];
        const bool seen = op.always || (op.top < view.bottom && op.bottom > view.top);
        const size_t next = op.kind == Kind::Draw || op.kind == Kind::Set ? i + 1 : op.end;
        if (op.kind == Kind::Set) {
            op.run(p, view.base);
        } else if (seen) {
            const int subject = view.decoration ? 0 : op.subject;
            View within = view;
            switch (op.kind) {
                case Kind::Draw:
                    p.setSubject(subject);
                    op.run(p, view.base);
                    break;
                case Kind::Group:
                    if (op.whole) within.top = -1e30f, within.bottom = 1e30f;
                    op.run(p, view.base);
                    range(p, i + 1, op.end, within);
                    p.restore();
                    break;
                case Kind::Unless:
                    p.setSubject(subject);
                    if (!op.taken(p)) range(p, i + 1, op.end, view);
                    break;
                case Kind::Page: {
                    const gfx::Matrix was = p.matrix();
                    within.base = view.page;
                    within.top = -1e30f;
                    within.bottom = 1e30f;
                    op.run(p, view.page);
                    range(p, i + 1, op.end, within);
                    p.setMatrix(was);
                    break;
                }
                case Kind::Set: break;
            }
        }
        i = next;
    }
}

} // namespace bro::pdf::write
