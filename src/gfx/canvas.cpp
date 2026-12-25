#include "gfx/canvas.h"

#include "gfx/color_fills.h"
#include "util/parallel.h"

namespace bro::gfx {

namespace {

bool whole(float v) { return std::fabs(v - std::round(v)) < 1.0f / 1024; }
bool onPixels(const Rect& r) { return whole(r.left) && whole(r.top) && whole(r.right) && whole(r.bottom); }

// Whether all of `r` lies inside `in`, by the corners' arcs.
bool holds(const RRect& in, const Rect& r) {
    if (!in.rect.contains(r)) return false;
    if (in.isRect()) return true;
    const Point corner[4] = {{r.left, r.top}, {r.right, r.top}, {r.right, r.bottom}, {r.left, r.bottom}};
    const Rect& b = in.rect;
    for (int k = 0; k < 4; ++k) {
        const Point q = in.radii[k];
        if (q.x <= 0 || q.y <= 0) continue;
        const Point c{k == 0 || k == 3 ? b.left + q.x : b.right - q.x, k < 2 ? b.top + q.y : b.bottom - q.y};
        const float dx = (k == 0 || k == 3 ? c.x - corner[k].x : corner[k].x - c.x) / q.x;
        const float dy = (k < 2 ? c.y - corner[k].y : corner[k].y - c.y) / q.y;
        if (dx > 0 && dy > 0 && dx * dx + dy * dy > 1) return false;
    }
    return true;
}

// Whether its corners are circles: an ellipse's edge moved out is no ellipse.
bool round(const RRect& r) {
    for (Point q : r.radii)
        if (q.x != q.y) return false;
    return true;
}

Path pathOf(const RRect& r) {
    Path p;
    p.addRRect(r);
    return p;
}

// The rectangle that is all a path draws.
std::optional<Rect> asRect(const Path& p) {
    const auto v = p.verbs();
    const auto q = p.points();
    if (q.size() < 4 || q.size() > 5 || v.size() < 4 || v.size() > 6) return std::nullopt;
    for (size_t k = 0; k < q.size(); ++k)
        if (v[k] != (k ? Path::Verb::Line : Path::Verb::Move)) return std::nullopt;
    if (v.size() > q.size() && (v[q.size()] != Path::Verb::Close || v.size() > q.size() + 1)) return std::nullopt;
    if (q.size() == 5 && !(q[4] == q[0])) return std::nullopt;
    const bool flat = q[0].y == q[1].y && q[1].x == q[2].x && q[2].y == q[3].y && q[3].x == q[0].x;
    const bool tall = q[0].x == q[1].x && q[1].y == q[2].y && q[2].x == q[3].x && q[3].y == q[0].y;
    if (!flat && !tall) return std::nullopt;
    return Rect{q[0].x, q[0].y, q[2].x, q[2].y}.sorted();
}

} // namespace

RRect mapped(const RRect& r, const Matrix& m) {
    RRect out{m.map(r.rect), {}};
    if (r.isRect()) return out;
    const bool turned = m.a == 0 && m.d == 0;
    for (int k = 0; k < 4; ++k) {
        const Point side{k == 0 || k == 3 ? -1.0f : 1.0f, k < 2 ? -1.0f : 1.0f};
        const Point to = m.mapVector(side);
        const int at = to.y < 0 ? (to.x < 0 ? 0 : 1) : (to.x < 0 ? 3 : 2);
        const Point q = r.radii[k];
        out.radii[at] = turned ? Point{q.y * std::fabs(m.c), q.x * std::fabs(m.b)}
                               : Point{q.x * std::fabs(m.a), q.y * std::fabs(m.d)};
    }
    return out;
}

bool erases(Blend b) {
    switch (b) {
        case Blend::Clear: case Blend::Src: case Blend::SrcIn: case Blend::DstIn: case Blend::SrcOut: case Blend::DstATop:
            return true;
        default: return false;
    }
}

Canvas::Canvas(DisplayList& list, int width, int height, PixelFormat format) : list_(list) {
    list.width = width;
    list.height = height;
    list.format = format;
    now_.clip.bounds = {0, 0, std::max(width, 0), std::max(height, 0)};
}

// ---- State -------------------------------------------------------------------

int Canvas::save() {
    stack_.push_back({now_});
    return static_cast<int>(stack_.size());
}

void Canvas::restoreToCount(int count) {
    while (saveCount() > std::max(count, 1)) restore();
}

int Canvas::saveLayer(const Layer& layer) {
    const int count = save();
    Open open{list_.ops.size(), layer, base_, {}, {}};
    if (!list_.format.plain()) {
        open.how.filter = inFormat(layer.filter, list_.format);
        open.how.backdrop = inFormat(layer.backdrop, list_.format);
    }
    stack_.back().layer = static_cast<int>(layers_.size());
    const Matrix device = toPixels();
    open.space = device;
    // A filter works along its own axes: under a turn or a skew the layer is
    // drawn without it, only as large, and turned as it goes back.
    if (layer.filter && !device.isScaleTranslate()) {
        const float s = device.perspective() ? 1.0f : std::max(device.maxScale(), 1e-3f);
        bool ok = false;
        const Matrix own = Matrix::scale(s, s);
        const Matrix back = device * Matrix::scale(1 / s, 1 / s);
        const Matrix there = back.inverse(&ok);
        if (ok) {
            open.space = own;
            open.place = back;
            base_ = own * now_.matrix.inverse();
            now_.clip.bounds = there.map(Rect::of(now_.clip.bounds)).roundOut();
        }
    }
    // What the filter needs to show all that the clip leaves.
    IRect bounds = now_.clip.bounds;
    if (layer.filter) {
        const Rect seen = open.space.inverse().map(Rect::of(bounds));
        bounds = open.space.map(layer.filter->needs(seen, 1 / std::max(open.space.meanScale(), 1e-3f))).roundOut();
    }
    if (layer.bounds && !erases(layer.blend)) bounds = bounds.intersect(toPixels().map(*layer.bounds).roundOut());
    if (bounds.empty()) bounds = {};
    Op op;
    op.shape = Op::Shape::BeginLayer;
    op.bounds = bounds;
    op.filter = open.how.backdrop;
    op.space = open.space;
    list_.ops.push_back(std::move(op));
    layers_.push_back(std::move(open));
    // The clip is for the layer as a whole, when it goes back.
    now_.clip = Clip{bounds, false, false, {}, nullptr};
    clipListed_ = false;
    return count;
}

void Canvas::restoreAs(Blend b) {
    if (!stack_.empty() && stack_.back().layer >= 0) layers_.back().how.blend = b;
    restore();
}

void Canvas::restore() {
    if (stack_.empty()) return;
    const Saved saved = std::move(stack_.back());
    stack_.pop_back();
    if (saved.layer >= 0) {
        const Open open = std::move(layers_.back());
        layers_.pop_back();
        base_ = open.base;
        now_ = saved.state;
        clipListed_ = false;
        closeLayer(open);
    } else {
        now_ = saved.state;
        clipListed_ = false;
    }
}

void Canvas::closeLayer(const Open& open) {
    const Layer& how = open.how;
    Op& begin = list_.ops[open.op];
    // No larger than what was drawn in it.
    if (!how.backdrop) {
        IRect drawn;
        int depth = 0;
        for (size_t k = open.op + 1; k < list_.ops.size(); ++k) {
            const Op& op = list_.ops[k];
            if (op.shape == Op::Shape::BeginLayer) ++depth;
            if (op.shape == Op::Shape::EndLayer) --depth;
            if (depth == 0) drawn = drawn.join(op.bounds);
        }
        begin.bounds = begin.bounds.intersect(drawn);
        if (begin.bounds.empty()) begin.bounds = {};
    }
    const bool plain = !how.filter && !how.luminance && how.blend == Blend::SrcOver;
    if ((begin.bounds.empty() && !how.filter && !erases(how.blend)) || (plain && !(how.alpha > 0)) ||
        now_.clip.bounds.empty()) {
        list_.ops.resize(open.op);
        return;
    }
    // One shape made fainter needs no layer.
    if (plain && !how.backdrop && list_.ops.size() == open.op + 2) {
        Op only = list_.ops.back();
        const bool single = only.shape != Op::Shape::Glyphs && only.shape != Op::Shape::EndLayer;
        if (single && only.blend == Blend::SrcOver && !now_.clip.rounded && !now_.clip.coverage) {
            Fill f = list_.fills[only.fill];
            f.color.a *= how.alpha;
            list_.fills.push_back(std::move(f));
            only.fill = static_cast<uint32_t>(list_.fills.size() - 1);
            list_.ops.resize(open.op);
            list_.ops.push_back(std::move(only));
            return;
        }
    }
    Op op;
    op.shape = Op::Shape::EndLayer;
    op.blend = how.blend;
    op.luminance = how.luminance;
    op.alpha = how.alpha;
    op.filter = how.filter;
    op.space = open.space;
    op.place = open.place;
    op.bounds = now_.clip.bounds;
    if (!erases(how.blend)) {
        Rect out = Rect::of(begin.bounds);
        if (how.filter) out = open.space.map(how.filter->reach(open.space.inverse().map(out)));
        op.bounds = op.bounds.intersect(open.place.map(out).roundOut());
    }
    if (op.bounds.empty()) {
        list_.ops.resize(open.op);
        return;
    }
    if (now_.clip.coverage) {
        op.coverage = now_.clip.coverage;
        op.bounds = op.bounds.intersect(op.coverage->bounds());
    }
    op.clip = clipIndex();
    list_.ops.push_back(std::move(op));
}

// ---- Clips -------------------------------------------------------------------

bool Canvas::culls(const Rect& r) const { return toPixels().map(r).roundOut().intersect(now_.clip.bounds).empty(); }

void Canvas::clipTo(const RRect& r, bool outside) {
    Clip& c = now_.clip;
    clipListed_ = false;
    if (!outside) {
        c.bounds = c.bounds.intersect(r.rect.empty() ? IRect{} : r.rect.roundOut());
        if (c.bounds.empty()) {
            c = {};
            return;
        }
        if (holds(r, Rect::of(c.bounds)) || (c.rounded && !c.outside && holds(r, c.rrect.rect))) return;
        if (c.rounded && !c.outside && holds(c.rrect, r.rect)) c.rounded = false;
    } else {
        if (r.rect.empty() || r.rect.roundOut().intersect(c.bounds).empty()) return;
        if (r.isRect() && onPixels(r.rect) && r.rect.round().contains(c.bounds)) {
            c = {};
            return;
        }
    }
    if (!c.rounded) {
        c.rounded = true;
        c.outside = outside;
        c.rrect = r;
        return;
    }
    Coverage k = Coverage::fill(pathOf(r), {}, c.bounds);
    clipTo(outside ? k.inverse(c.bounds) : k);
}

void Canvas::clipTo(const Coverage& k) {
    Clip& c = now_.clip;
    clipListed_ = false;
    auto both = std::make_shared<Coverage>(c.coverage ? c.coverage->intersect(k) : k.intersect(c.bounds));
    c.bounds = both->empty() ? IRect{} : c.bounds.intersect(both->bounds());
    if (c.bounds.empty()) {
        c = {};
    } else {
        c.coverage = std::move(both);
    }
}

void Canvas::clipRect(const Rect& r, bool smooth, bool outside) {
    const Matrix m = toPixels();
    if (!m.keepsRects()) {
        Path p;
        p.addRect(r.sorted());
        return clipPath(p, outside);
    }
    const Rect d = m.map(r);
    clipTo(RRect::of(smooth ? d : Rect::of(d.round())), outside);
}

void Canvas::clipRRect(const RRect& r, bool outside) {
    const Matrix m = toPixels();
    if (m.keepsRects()) return clipTo(mapped(r, m), outside);
    clipPath(pathOf(r), outside);
}

void Canvas::clipPath(const Path& p, bool outside) {
    if (now_.clip.bounds.empty()) return;
    const Matrix m = toPixels();
    if (m.keepsRects()) {
        if (const auto r = asRect(p)) return clipTo(RRect::of(m.map(*r)), outside);
    }
    const Coverage k = Coverage::fill(p, m, now_.clip.bounds);
    clipTo(outside ? k.inverse(now_.clip.bounds) : k);
}

uint32_t Canvas::clipIndex() {
    if (!clipListed_) {
        list_.clips.push_back({now_.clip.bounds, now_.clip.rounded, now_.clip.outside, now_.clip.rrect, nullptr});
        clipListed_ = true;
    }
    return static_cast<uint32_t>(list_.clips.size() - 1);
}

// ---- Paths -------------------------------------------------------------------

const Coverage& PathShape::coverage() const {
    std::call_once(once_, [this] {
        const IRect from = blur > 0 ? within.outset(int(std::ceil(3 * blur)) + 1) : within;
        Coverage c = Coverage::fill(stroke ? strokeOutline(path, *stroke, toPixels.maxScale()) : path, toPixels, from);
        if (blur > 0) c = blurred(c, blur, blur, within);
        done_ = clip ? c.intersect(*clip) : std::move(c);
    });
    return done_;
}

void settle(const DisplayList& list) {
    std::vector<const PathShape*> all;
    for (const Op& op : list.ops)
        if (op.path) {
            // One of very many lines is spread over the cores by itself.
            if (op.path->path.points().size() > 1000) op.path->coverage();
            else all.push_back(op.path.get());
        }
    util::parallelFor(all.size(), 4, [&](size_t k) { all[k]->coverage(); });
}

// ---- Shapes ------------------------------------------------------------------

uint32_t Canvas::fillIndex(const Paint& p, const Matrix& toPixels) {
    if (!list_.format.plain()) {
        const Color c = inFormat(p.color, list_.format);
        if (!p.shader) list_.fills.push_back({c, nullptr, {}});
        else list_.fills.push_back({c, inFormat(p.shader, list_.format), (toPixels * p.shader->local).inverse()});
    } else if (!p.shader) {
        if (!list_.fills.empty() && !list_.fills.back().shader && list_.fills.back().color == p.color) {
            return static_cast<uint32_t>(list_.fills.size() - 1);
        }
        list_.fills.push_back({p.color, nullptr, {}});
    } else {
        list_.fills.push_back({p.color, p.shader, (toPixels * p.shader->local).inverse()});
    }
    return static_cast<uint32_t>(list_.fills.size() - 1);
}

Op* Canvas::add(Op::Shape shape, const IRect& bounds, const Paint& p, const Matrix& toPixels) {
    const IRect b = bounds.intersect(now_.clip.bounds);
    if (b.empty() || (!(p.color.a > 0) && !erases(p.blend))) return nullptr;
    Op op;
    op.shape = shape;
    op.blend = p.blend;
    op.bounds = b;
    op.clip = clipIndex();
    op.fill = fillIndex(p, toPixels);
    list_.ops.push_back(std::move(op));
    return &list_.ops.back();
}

void Canvas::addCoverage(Coverage&& c, const Paint& p, const Matrix& toPixels) {
    if (now_.clip.coverage) c = c.intersect(*now_.clip.coverage);
    if (c.empty()) return;
    if (Op* op = add(Op::Shape::Mask, c.bounds(), p, toPixels)) op->coverage = std::make_shared<Coverage>(std::move(c));
}

void Canvas::addRRect(const RRect& d, const RRect* inner, const Paint& p) {
    const Matrix m = toPixels();
    const IRect out = d.rect.roundOut().intersect(now_.clip.bounds);
    if (out.empty()) return;
    if (now_.clip.coverage) {
        Path path = pathOf(d);
        if (inner) path.addPath(pathOf(*inner)).rule = FillRule::EvenOdd;
        return addCoverage(Coverage::fill(path, {}, now_.clip.bounds), p, m);
    }
    if (!inner && holds(d, Rect::of(out))) {
        add(Op::Shape::Pixels, out, p, m);
        return;
    }
    if (Op* op = add(inner ? Op::Shape::Ring : Op::Shape::RRect, out, p, m)) {
        op->outer = d;
        if (inner) op->inner = *inner;
    }
}

void Canvas::addSoft(const RRect& r, const Paint& p, bool inverse) {
    const Matrix m = toPixels();
    bool ok = false;
    const Matrix back = m.inverse(&ok);
    if (!ok) return;
    const IRect out = inverse ? now_.clip.bounds
                              : m.map(r.rect.outset(3 * p.blur, 3 * p.blur)).roundOut().intersect(now_.clip.bounds);
    if (out.empty()) return;
    if (now_.clip.coverage) return addCoverage(softCoverage(r, p.blur, back, inverse, out), p, m);
    if (Op* op = add(Op::Shape::Soft, out, p, m)) {
        op->outer = r;
        op->blur = p.blur;
        op->toShape = back;
        op->inverse = inverse;
    }
}

void Canvas::clear(const Color& c) {
    Paint p;
    p.color = c;
    p.blend = c.a > 0 ? Blend::Src : Blend::Clear;
    drawAll(p);
}

void Canvas::drawAll(const Paint& p) {
    if (now_.clip.coverage) return addCoverage(Coverage(*now_.clip.coverage), p, toPixels());
    add(Op::Shape::Pixels, now_.clip.bounds, p, toPixels());
}

void Canvas::drawRect(const Rect& r, const Paint& p) { drawRRect(RRect::of(r), p); }

void Canvas::drawRRect(const RRect& r, const Paint& p) {
    if (!r.rect.finite()) return;
    const Matrix m = toPixels();
    if (!p.stroke) {
        if (r.rect.empty()) return;
        if (p.blur > 0) return addSoft(r, p, false);
        if (m.keepsRects()) {
            const RRect d = mapped(r, m);
            return addRRect(!p.smooth && r.isRect() ? RRect::of(Rect::of(d.rect.round())) : d, nullptr, p);
        }
    } else if (m.keepsRects() && !(p.blur > 0) && p.stroke->dash.empty() && !r.rect.empty() &&
               (r.isRect() ? p.stroke->join == Stroke::Join::Miter : round(r))) {
        const float sx = std::fabs(m.a + m.c), sy = std::fabs(m.b + m.d);
        const bool hair = !(p.stroke->width > 0);
        if (hair || std::fabs(sx - sy) <= 1e-4f * sx) {
            RRect d = mapped(r, m);
            if (hair && !p.smooth && r.isRect()) {
                // The pixels its line runs through.
                d.rect = Rect{std::floor(d.rect.left), std::floor(d.rect.top), std::floor(d.rect.right), std::floor(d.rect.bottom)}
                             .offset(0.5f, 0.5f);
            }
            const float h = hair ? 0.5f : p.stroke->width * sx * 0.5f;
            RRect outer = d, inner = d;
            outer.rect = d.rect.outset(h, h);
            inner.rect = d.rect.outset(-h, -h);
            for (int k = 0; k < 4; ++k) {
                const Point q = d.radii[k];
                if (q.x <= 0 || q.y <= 0) continue;
                outer.radii[k] = {q.x + h, q.y + h};
                inner.radii[k] = q.x > h && q.y > h ? Point{q.x - h, q.y - h} : Point{};
            }
            return addRRect(outer, inner.rect.empty() ? nullptr : &inner, p);
        }
    }
    drawPath(pathOf(r), p);
}

void Canvas::drawOval(const Rect& r, const Paint& p) {
    drawRRect(RRect::make(r, r.width() * 0.5f, r.height() * 0.5f), p);
}

void Canvas::drawAround(const RRect& r, const Paint& p) {
    if (p.blur > 0) return addSoft(r, p, true);
    save();
    clipRRect(r, true);
    drawAll(p);
    restore();
}

void Canvas::drawPath(const Path& path, const Paint& p) {
    if (path.empty() || now_.clip.bounds.empty()) return;
    const Matrix m = toPixels();
    const float soft = p.blur > 0 ? p.blur * m.meanScale() : 0;
    const IRect clip = soft > 0 ? now_.clip.bounds.outset(int(std::ceil(3 * soft)) + 1) : now_.clip.bounds;
    if (!path.finite()) return;
    auto shape = std::make_shared<PathShape>();
    float reach = 0;   // of the stroke, about the path
    if (!p.stroke) {
        if (!(p.blur > 0) && m.keepsRects()) {
            if (const auto r = asRect(path)) return addRRect(RRect::of(m.map(*r)), nullptr, p);
        }
        shape->path = path;
        shape->toPixels = m;
    } else if (!(p.stroke->width > 0)) {
        Stroke hair = *p.stroke;
        hair.width = 1;
        const float s = m.meanScale();
        for (float& d : hair.dash) d *= s;
        hair.dashOffset *= s;
        shape->path = path.transformed(m);
        shape->stroke = std::move(hair);
    } else {
        shape->path = path;
        shape->stroke = p.stroke;
        shape->toPixels = m;
    }
    if (shape->stroke) {
        reach = shape->stroke->width * 0.5f;
        if (shape->stroke->join == Stroke::Join::Miter) reach *= std::max(shape->stroke->miterLimit, 1.5f);
        else if (shape->stroke->cap == Stroke::Cap::Square) reach *= 1.5f;
    }
    IRect bounds = clip;
    if (!shape->toPixels.perspective()) {
        bounds = bounds.intersect(shape->toPixels.map(shape->path.controlBounds().outset(reach, reach)).roundOut());
        if (soft > 0) bounds = bounds.outset(int(std::ceil(3 * soft)) + 1);
    }
    if (now_.clip.coverage) bounds = bounds.intersect(now_.clip.coverage->bounds());
    shape->blur = soft;
    shape->within = now_.clip.bounds;
    shape->clip = now_.clip.coverage;
    if (Op* op = add(Op::Shape::Mask, bounds, p, m)) op->path = std::move(shape);
}

void Canvas::drawLine(Point a, Point b, const Paint& paint) {
    Paint p = paint;
    if (!p.stroke) p.stroke = Stroke{};
    const float h = p.stroke->width * 0.5f;
    if (h > 0 && p.stroke->dash.empty() && p.stroke->cap == Stroke::Cap::Butt && (a.x == b.x || a.y == b.y) && !(a == b)) {
        p.stroke.reset();
        Rect r = Rect{a.x, a.y, b.x, b.y}.sorted();
        return drawRect(a.y == b.y ? r.outset(0, h) : r.outset(h, 0), p);
    }
    Path path;
    path.moveTo(a).lineTo(b);
    drawPath(path, p);
}

void Canvas::drawImage(const ImageRef& image, const Rect& src, const Rect& dst, Sampling sampling, const Paint& paint,
                       bool within) {
    if (!image || src.empty() || dst.empty()) return;
    const float kx = dst.width() / src.width(), ky = dst.height() / src.height();
    const int iw = image->width(), ih = image->height();
    if ((iw > Image::kMostSide || ih > Image::kMostSide) && image->pixels()) {
        // Cut where pixels meet, so that no seam is half covered by both
        // sides. Each part has some of its neighbours, for what a sample at
        // its edge or a smaller level reads.
        constexpr int kBeside = 128;
        const Matrix m = toPixels();
        auto cuts = [&](int size, float from, float to, float at, float k, float scale, float shift) {
            std::vector<float> out{from};
            for (int c = Image::kPartSide; c < size; c += Image::kPartSide) {
                float cut = float(c);
                const float grow = k * scale;
                if (m.isScaleTranslate() && grow != 0) {
                    const float zero = (at - from * k) * scale + shift;
                    cut = (std::round(cut * grow + zero) - zero) / grow;
                }
                if (cut > from && cut < to) out.push_back(cut);
            }
            out.push_back(to);
            return out;
        };
        const auto xs = cuts(iw, src.left, src.right, dst.left, kx, m.a, m.e);
        const auto ys = cuts(ih, src.top, src.bottom, dst.top, ky, m.d, m.f);
        auto span = [](float a, float b, int size, int& from, int& length) {
            const int part = std::clamp(int((a + b) * 0.5f), 0, size - 1) / Image::kPartSide;
            from = std::max(part * Image::kPartSide - kBeside, 0);
            length = std::min((part + 1) * Image::kPartSide + kBeside, size) - from;
        };
        for (size_t j = 0; j + 1 < ys.size(); ++j) {
            for (size_t i = 0; i + 1 < xs.size(); ++i) {
                int x, y, w, h;
                span(xs[i], xs[i + 1], iw, x, w);
                span(ys[j], ys[j + 1], ih, y, h);
                drawImage(image->part(x, y, w, h),
                          {xs[i] - float(x), ys[j] - float(y), xs[i + 1] - float(x), ys[j + 1] - float(y)},
                          {dst.left + (xs[i] - src.left) * kx, dst.top + (ys[j] - src.top) * ky,
                           dst.left + (xs[i + 1] - src.left) * kx, dst.top + (ys[j + 1] - src.top) * ky},
                          sampling, paint, false);
            }
        }
        return;
    }
    auto s = std::make_shared<Shader>();
    s->kind = Shader::Kind::Image;
    s->image = image;
    s->sampling = sampling;
    s->local = {kx, 0, 0, ky, dst.left - src.left * kx, dst.top - src.top * ky};
    if (within) s->within = src;
    Paint p = paint;
    p.shader = std::move(s);
    p.stroke.reset();
    drawRect(dst, p);
}

void Canvas::drawImage(const ImageRef& image, float x, float y, const Paint& p) {
    if (!image) return;
    const float w = float(image->width()), h = float(image->height());
    drawImage(image, {0, 0, w, h}, Rect::xywh(x, y, w, h), {Sampling::Filter::Nearest, false}, p);
}

void Canvas::drawGlyphs(std::span<const DisplayList::Glyph> glyphs, std::shared_ptr<const void> keep, const Paint& p) {
    if (now_.clip.coverage && std::any_of(glyphs.begin(), glyphs.end(), [](const auto& g) { return g.mask->color; })) {
        // Colours are cut to a shape as a layer is.
        saveLayer(Layer{});
        drawGlyphs(glyphs, std::move(keep), p);
        restore();
        return;
    }
    const IRect clip = now_.clip.bounds;
    const uint32_t first = static_cast<uint32_t>(list_.glyphs.size());
    IRect all;
    for (const DisplayList::Glyph& g : glyphs) {
        const IRect b{g.mask->bounds.left + g.x, g.mask->bounds.top + g.y, g.mask->bounds.right + g.x,
                      g.mask->bounds.bottom + g.y};
        if (b.empty() || b.intersect(clip).empty()) continue;
        if (now_.clip.coverage) {
            addCoverage(Coverage::mask(g.mask->pixels.data(), size_t(b.width()), b, clip), p, toPixels());
            continue;
        }
        list_.glyphs.push_back(g);
        all = all.join(b);
    }
    const uint32_t count = static_cast<uint32_t>(list_.glyphs.size()) - first;
    if (count == 0) return;
    if (Op* op = add(Op::Shape::Glyphs, all, p, toPixels())) {
        op->first = first;
        op->count = count;
        if (keep && (list_.keep.empty() || list_.keep.back() != keep)) list_.keep.push_back(std::move(keep));
    } else {
        list_.glyphs.resize(first);
    }
}

} // namespace bro::gfx
