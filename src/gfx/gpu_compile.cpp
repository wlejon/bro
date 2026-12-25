// A DisplayList made into the records, words and passes the GPU draws.

#include "gfx/gpu_frame.h"

#include "gfx/canvas.h"
#include "gfx/filter_run.h"

#include <bit>
#include <cstring>

namespace bro::gfx {

namespace {

// draw.bk's numbers.
enum : uint32_t { kAll, kRRect, kRing, kMask, kEmoji, kSoft, kSoftAround };
constexpr uint32_t kLuminance = 0x10000, kKeep = 0x20000;
constexpr uint32_t kPaintImage = 3, kPaintExact = 4;
constexpr uint32_t kWideImage = 64;   // color.bk's CODE_WIDE, beside Conversion::code()

// Whether no pixel of `r` is near a corner or an edge of it.
bool wellWithin(const RRect& k, const IRect& r) {
    const Rect b = Rect::of(r), &o = k.rect;
    if (!o.contains(b)) return false;
    const float left = std::max(k.radii[0].x, k.radii[3].x), right = std::max(k.radii[1].x, k.radii[2].x);
    const float top = std::max(k.radii[0].y, k.radii[1].y), bottom = std::max(k.radii[2].y, k.radii[3].y);
    return (b.left >= o.left + left && b.right <= o.right - right) || (b.top >= o.top + top && b.bottom <= o.bottom - bottom);
}

bool wellOutside(const RRect& k, const IRect& r) { return Rect::of(r).intersect(k.rect).empty(); }

} // namespace

TextureRef GpuFrame::borrow(VkFormat format, int width, int height) {
    for (size_t k = 0; k < spare_.size(); ++k) {
        const TextureRef& t = spare_[k];
        if (t->format() != format || t->width() < width || t->height() < height) continue;
        TextureRef out = t;
        spare_.erase(spare_.begin() + ptrdiff_t(k));
        return out;
    }
    TextureRef out = take(format, width, height);
    if (out) keep.push_back(out);
    return out;
}

void GpuFrame::add(const DisplayList& list, const TextureRef& to, const IRect& only) {
    if (!to || list.empty()) return;
    settle(list);
    GpuCompiler(*this, list).run(to, only);
}

// ---- Words ----------------------------------------------------------------------

void GpuCompiler::word(float v) { word(std::bit_cast<uint32_t>(v)); }

void GpuCompiler::words(const Matrix& m) {
    for (float v : {m.a, m.b, m.c, m.d, m.e, m.f, m.g, m.h, m.i}) word(v);
}

uint32_t GpuCompiler::rrectWords(const RRect& r) {
    const uint32_t at = here();
    for (float v : {r.rect.left, r.rect.top, r.rect.right, r.rect.bottom}) word(v);
    for (Point q : r.radii) word(q.x), word(q.y);
    return at;
}

uint32_t GpuCompiler::clipWords(uint32_t k, const IRect& r) {
    const Clip& c = list_.clips[k];
    if (!c.rounded || (c.outside ? wellOutside(c.rrect, r) : wellWithin(c.rrect, r))) return 0;
    uint32_t& at = clips_[k];
    if (!at) {
        at = here();
        word(c.outside ? 1u : 0u);
        rrectWords(c.rrect);
    }
    return at;
}

uint32_t GpuCompiler::bytes(const uint8_t* p, size_t n) {
    const uint32_t at = here();
    frame_.words.resize(at + (n + 3) / 4);
    std::memcpy(&frame_.words[at], p, n);
    return at;
}

// ---- What fills a shape -----------------------------------------------------------

GpuCompiler::Source GpuCompiler::sourceOf(const Fill& fill) {
    Source out;
    auto flat = [&out](const Px& c) {
        out.color[0] = c.r, out.color[1] = c.g, out.color[2] = c.b, out.color[3] = c.a;
        out.opaque = c.a >= 1;
        return out;
    };
    const Shader* s = fill.shader.get();
    if (!s) return flat(premultiplied(fill.color));
    const Matrix& m = fill.toShader;
    if (s->kind == Shader::Kind::Image) {
        const Image& image = *s->image;
        uint32_t level = 0;
        if (s->sampling.mipmaps && !m.perspective()) {
            const float step = std::max(std::hypot(m.a, m.b), std::hypot(m.c, m.d));
            level = step > 1 ? uint32_t(std::max(0l, std::lround(std::log2(step) - 0.5f))) : 0;
        }
        out.texture = frame_.textureOf(image, level > 0);
        if (!out.texture) return flat({});
        level = std::min(level, out.texture->levels() - 1);
        const int w = std::max(1, image.width() >> level), h = std::max(1, image.height() >> level);
        const float kx = float(w) / float(image.width()), ky = float(h) / float(image.height());
        const uint32_t change = Conversion{image.format(), list_.format}.code() | (image.format().wide ? kWideImage : 0u);
        out.paint = here();
        word(kPaintImage | uint32_t(s->tileX) << 4 | uint32_t(s->tileY) << 6 | uint32_t(s->sampling.filter) << 8 |
             (s->within ? 1024u : 0u) | (change ? 2048u : 0u) | level << 12);
        words(Matrix::scale(kx, ky) * m);
        word(w), word(h), word(0), word(0);
        const Rect r = s->within.value_or(Rect{});
        const int x0 = int(std::floor(r.left * kx)), y0 = int(std::floor(r.top * ky));
        word(x0), word(y0);
        word(std::max(x0, int(std::ceil(r.right * kx)) - 1)), word(std::max(y0, int(std::ceil(r.bottom * ky)) - 1));
        if (change) word(change);
    } else {
        out.paint = here();
        word(uint32_t(s->kind) | uint32_t(s->tile) << 4 | (s->straightMix ? 256u : 0u));
        words(m);
        word(s->p0.x), word(s->p0.y), word(s->p1.x), word(s->p1.y);
        word(s->r0), word(s->r1), word(s->t0), word(s->t1);
        word(uint32_t(s->stops.size()));
        for (const GradientStop& g : s->stops) {
            const Color c = s->straightMix ? g.color : g.color.premultiplied();
            word(g.at), word(c.r), word(c.g), word(c.b), word(c.a);
        }
    }
    for (float& v : out.color) v = fill.color.a;
    return out;
}

const GpuCompiler::Source& GpuCompiler::source(uint32_t fill) {
    auto it = sources_.find(fill);
    if (it == sources_.end()) it = sources_.emplace(fill, sourceOf(list_.fills[fill])).first;
    return it->second;
}

uint32_t GpuCompiler::exactPaint(const GpuPicture& p) {
    const uint32_t at = here();
    word(kPaintExact);
    word(p.cornerX), word(p.cornerY);
    word(p.at.left), word(p.at.top), word(p.at.right), word(p.at.bottom);
    return at;
}

// ---- Targets --------------------------------------------------------------------

void GpuCompiler::open(const IRect& at) {
    Target t;
    if (!at.empty()) {
        t.to = frame_.borrow(list_.format.wide ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM, at.width(), at.height());
        if (t.to) {
            t.at = at;
            t.cornerX = at.left;
            t.cornerY = at.top;
            t.pass.clear = true;
        }
    }
    targets_.push_back(std::move(t));
}

void GpuCompiler::flush(Target& t) {
    if (t.to && (t.pass.clear || !t.pass.draws.empty())) {
        t.pass.to = t.to;
        t.pass.origin = {float(t.cornerX), float(t.cornerY)};
        // A layer's texture may be larger than the layer.
        t.pass.width = std::min(t.to->width(), t.at.right - t.cornerX);
        t.pass.height = std::min(t.to->height(), t.at.bottom - t.cornerY);
        frame_.passes.push_back(std::move(t.pass));
    }
    t.pass = {};
    for (TextureRef& r : t.read) frame_.give(std::move(r));
    t.read.clear();
}

GpuPicture GpuCompiler::close() {
    Target t = std::move(targets_.back());
    targets_.pop_back();
    flush(t);
    return {t.to, t.cornerX, t.cornerY, t.at};
}

GpuCompiler::How GpuCompiler::how(Blend mode, const Source& s, bool partial, const IRect& r) {
    How h;
    switch (mode) {
        case Blend::SrcOver: h.mix = GpuMix::Over; return h;
        case Blend::DstOver: h.mix = GpuMix::Under; return h;
        case Blend::DstOut: h.mix = GpuMix::Out; return h;
        case Blend::SrcATop: h.mix = GpuMix::Atop; return h;
        case Blend::Xor: h.mix = GpuMix::Xor; return h;
        case Blend::Plus:
            // The blend unit leaves half floats' alpha above 1.
            if (list_.format.wide) break;
            h.mix = GpuMix::Plus;
            return h;
        case Blend::Screen: h.mix = GpuMix::Screen; return h;
        case Blend::Dst: h.nothing = true; return h;
        case Blend::DstIn: h.mix = GpuMix::Keep, h.flags = kKeep; return h;
        case Blend::Clear: h.mix = GpuMix::Out, h.blank = true; return h;
        case Blend::Src:
            if (!partial) h.mix = GpuMix::Replace;
            if (!partial || s.opaque) return h;
            break;
        default: break;
    }
    h.stage = GpuStage::Mix;
    h.mix = GpuMix::Replace;
    Target& t = target();
    const IRect b = r.intersect(t.at);
    if (!t.to || b.empty()) {
        h.nothing = true;
        return h;
    }
    flush(t);
    const TextureRef copy = frame_.borrow(t.to->format(), b.width(), b.height());
    if (!copy) {
        h.nothing = true;
        return h;
    }
    t.pass.under = copy;
    t.pass.copy = {b.left - t.cornerX, b.top - t.cornerY, b.right - t.cornerX, b.bottom - t.cornerY};
    t.read.push_back(copy);
    return h;
}

bool GpuCompiler::setRect(GpuQuad& q, const Target& t, const IRect& r) {
    const IRect b = r.intersect(t.at);
    if (b.empty() || !t.to) return false;
    q.lo = uint32_t(b.left - t.cornerX) | uint32_t(b.top - t.cornerY) << 16;
    q.hi = uint32_t(b.right - t.cornerX) | uint32_t(b.bottom - t.cornerY) << 16;
    return true;
}

void GpuCompiler::push(const GpuQuad& quad, const How& h, const TextureRef& texture) {
    Target& t = target();
    const Texture* first = texture.get();
    const Texture* second = h.stage == GpuStage::Mix ? t.pass.under.get() : nullptr;
    GpuQuad q = quad;
    if (second) q.under = uint32_t(t.pass.copy.left) | uint32_t(t.pass.copy.top) << 16;
    const uint32_t at = uint32_t(frame_.quads.size());
    frame_.quads.push_back(q);
    if (!t.pass.draws.empty()) {
        GpuDraw& d = t.pass.draws.back();
        const bool same = d.stage == h.stage && d.mix == h.mix && d.second == second && d.quad + d.count == at;
        if (same && (d.first == first || !first || !d.first)) {
            if (first) d.first = first;
            ++d.count;
            return;
        }
    }
    t.pass.draws.push_back({h.stage, h.mix, first, second, at, 1});
}

// ---- Shapes -----------------------------------------------------------------------

void GpuCompiler::shape(const Op& op) {
    Target& t = target();
    IRect r = op.bounds.intersect(t.at);
    if (op.path) r = op.path->coverage().empty() ? IRect{} : r.intersect(op.path->coverage().bounds());
    if (r.empty() || !t.to) return;
    const Source& s = source(op.fill);
    GpuQuad q;
    q.clip = clipWords(op.clip, r);
    const How h = how(op.blend, s, op.shape != Op::Shape::Pixels || q.clip, r);
    if (h.nothing) return;
    q.kind = uint32_t(op.blend) << 8 | h.flags;
    q.paint = s.paint;
    std::copy(s.color, s.color + 4, q.color);
    if (h.blank) q.paint = 0, q.color[3] = 1;
    const TextureRef& texture = h.blank ? nullptr : s.texture;
    if (op.shape == Op::Shape::Mask) return mask(op.path ? op.path->coverage() : *op.coverage, r, q, h, texture);
    switch (op.shape) {
        case Op::Shape::RRect:
            if (wellWithin(op.outer, r)) break;
            q.kind |= kRRect;
            q.shape = rrectWords(op.outer);
            break;
        case Op::Shape::Ring:
            q.kind |= kRing;
            q.shape = rrectWords(op.outer);
            rrectWords(op.inner);
            // Not the middle: four sides, where that is worth it.
            if (const IRect in = op.inner.rect.roundOut(); in.width() > 32 && in.height() > 32) {
                const float w = std::max({op.inner.radii[0].x, op.inner.radii[1].x, op.inner.radii[2].x, op.inner.radii[3].x});
                const float v = std::max({op.inner.radii[0].y, op.inner.radii[1].y, op.inner.radii[2].y, op.inner.radii[3].y});
                const int x0 = in.left + int(std::ceil(w)) + 1, x1 = in.right - int(std::ceil(w)) - 1;
                const int y0 = in.top + 1, y1 = in.bottom - 1;
                const int cut = int(std::ceil(v));
                if (x0 < x1 && y0 + cut < y1 - cut) {
                    const IRect parts[4] = {{r.left, r.top, r.right, y0 + cut},
                                            {r.left, y1 - cut, r.right, r.bottom},
                                            {r.left, y0 + cut, in.left + 1, y1 - cut},
                                            {in.right - 1, y0 + cut, r.right, y1 - cut}};
                    for (const IRect& part : parts)
                        if (setRect(q, t, part.intersect(r))) push(q, h, texture);
                    return;
                }
            }
            break;
        case Op::Shape::Soft:
            q.kind |= op.inverse ? kSoftAround : kSoft;
            q.shape = rrectWords(op.outer);
            word(op.blur);
            words(op.toShape);
            break;
        default: break;
    }
    if (setRect(q, t, r)) push(q, h, texture);
}

// Bands of eight rows, each cut into the stretches that are all covered and
// those of which the GPU reads a mask. A stretch all covered goes on through
// the bands below while it can.
void GpuCompiler::mask(const Coverage& c, const IRect& bounds, GpuQuad q, const How& h, const TextureRef& texture) {
    constexpr int kRows = 8, kCell = 4;
    Target& t = target();
    const IRect r = c.bounds().intersect(bounds).intersect(t.at);
    if (r.empty() || !t.to) return;
    const uint32_t kind = q.kind;
    const int cells = (r.width() + kCell - 1) / kCell;
    std::vector<uint8_t> count(size_t(cells), 0);     // pixels all covered
    std::vector<uint8_t> any(size_t(cells), 0);
    std::vector<uint8_t> px;
    struct Solid { int x0, x1, top, bottom; };
    std::vector<Solid> open, next;
    auto solid = [&](const Solid& s) {
        q.kind = kind | kAll;
        q.shape = q.stride = 0;
        if (setRect(q, t, {s.x0, s.top, s.x1, s.bottom})) push(q, h, texture);
    };
    for (int top = r.top; top < r.bottom; top += kRows) {
        const int bottom = std::min(r.bottom, top + kRows), rows = bottom - top;
        std::fill(count.begin(), count.end(), uint8_t{0});
        std::fill(any.begin(), any.end(), uint8_t{0});
        for (int y = top; y < bottom; ++y) {
            for (const Coverage::Run& run : c.row(y)) {
                const int x0 = std::max(run.x, r.left), x1 = std::min(run.x + int(run.len), r.right);
                if (x0 >= x1) continue;
                for (int k = (x0 - r.left) / kCell; k <= (x1 - 1 - r.left) / kCell; ++k) {
                    any[size_t(k)] = 1;
                    if (run.at != Coverage::kSolid) continue;
                    const int left = r.left + k * kCell;
                    count[size_t(k)] = uint8_t(count[size_t(k)] + std::min(x1, left + kCell) - std::max(x0, left));
                }
            }
        }
        next.clear();
        size_t seen[kRows] = {};   // runs of each row left of where we are
        for (int k = 0; k < cells;) {
            if (!any[size_t(k)]) {
                ++k;
                continue;
            }
            auto full = [&](int j) {
                return count[size_t(j)] == rows * (std::min(r.right, r.left + (j + 1) * kCell) - (r.left + j * kCell));
            };
            const bool whole = full(k);
            int e = k + 1;
            while (e < cells && any[size_t(e)] && full(e) == whole) ++e;
            const int x0 = r.left + k * kCell, x1 = std::min(r.right, r.left + e * kCell);
            k = e;
            if (whole) {
                Solid s{x0, x1, top, bottom};
                for (Solid& o : open) {
                    if (o.x0 == x0 && o.x1 == x1 && o.bottom == top) {
                        s.top = o.top;
                        o.bottom = o.top;   // carried on
                        break;
                    }
                }
                next.push_back(s);
                continue;
            }
            const size_t w = size_t(x1 - x0);
            px.assign(w * size_t(rows), 0);
            for (int y = top; y < bottom; ++y) {
                const std::span<const Coverage::Run> row = c.row(y);
                size_t& j = seen[y - top];
                while (j < row.size() && row[j].x + int(row[j].len) <= x0) ++j;
                for (size_t n = j; n < row.size() && row[n].x < x1; ++n) {
                    const Coverage::Run& run = row[n];
                    const int a = std::max(run.x, x0), b = std::min(run.x + int(run.len), x1);
                    uint8_t* out = &px[size_t(y - top) * w + size_t(a - x0)];
                    if (run.at == Coverage::kSolid) std::memset(out, 255, size_t(b - a));
                    else std::memcpy(out, c.alpha().data() + run.at + (a - run.x), size_t(b - a));
                }
            }
            q.kind = kind | kMask;
            q.shape = bytes(px.data(), px.size()) * 4;
            q.stride = uint32_t(w);
            if (setRect(q, t, {x0, top, x1, bottom})) push(q, h, texture);
        }
        for (const Solid& o : open)
            if (o.bottom > o.top) solid(o);
        std::swap(open, next);
    }
    for (const Solid& o : open) solid(o);
}

void GpuCompiler::glyphs(const Op& op) {
    Target& t = target();
    const IRect r = op.bounds.intersect(t.at);
    if (r.empty() || !t.to) return;
    const Source& s = source(op.fill);
    GpuQuad q;
    q.clip = clipWords(op.clip, r);
    const How h = how(op.blend, s, true, r);
    if (h.nothing) return;
    const float alpha = list_.fills[op.fill].color.a;
    const uint32_t change = Conversion{{}, list_.format}.code();   // a font's own colours are sRGB
    for (uint32_t k = op.first; k < op.first + op.count; ++k) {
        const DisplayList::Glyph& g = list_.glyphs[k];
        const IRect b{g.mask->bounds.left + g.x, g.mask->bounds.top + g.y, g.mask->bounds.right + g.x,
                      g.mask->bounds.bottom + g.y};
        const IRect seen = b.intersect(r);
        if (seen.empty() || g.mask->pixels.empty()) continue;
        auto [it, fresh] = masks_.try_emplace(g.mask, 0);
        if (fresh) it->second = bytes(g.mask->pixels.data(), g.mask->pixels.size());
        q.stride = uint32_t(b.width());
        const uint32_t skip = uint32_t(seen.top - b.top) * q.stride + uint32_t(seen.left - b.left);
        q.kind = uint32_t(op.blend) << 8 | h.flags;
        q.paint = 0;
        const bool own = g.mask->color && !h.blank;
        if (g.mask->color) {
            q.kind |= h.blank ? kAll : kEmoji;
            q.shape = it->second + skip;
            if (!h.blank) q.paint = change;
            for (float& v : q.color) v = h.blank ? 1 : alpha;
        } else {
            q.kind |= kMask;
            q.shape = it->second * 4 + skip;
            std::copy(s.color, s.color + 4, q.color);
            if (h.blank) q.color[3] = 1;
            else q.paint = s.paint;
        }
        if (setRect(q, t, seen)) push(q, h, own || h.blank ? nullptr : s.texture);
    }
}

// ---- Layers ------------------------------------------------------------------------

void GpuCompiler::put(const GpuPicture& p, Blend mode, const IRect& r) {
    Target& t = target();
    if (!p.texture || !t.to) return;
    Source s;
    s.paint = exactPaint(p);
    const IRect b = (erases(mode) ? r : r.intersect(p.at)).intersect(t.at);
    if (b.empty()) return;
    const How h = how(mode, s, false, b);
    if (h.nothing) return;
    GpuQuad q;
    q.kind = uint32_t(mode) << 8 | h.flags;
    q.paint = s.paint;
    for (float& v : q.color) v = 1;
    if (setRect(q, t, b)) push(q, h, p.texture);
}

void GpuCompiler::beginLayer(const Op& op) {
    GpuPicture under;
    if (op.filter && !op.bounds.empty() && target().to) {
        Target& t = target();
        flush(t);
        const Matrix back = op.space.inverse();
        const IRect seen =
            op.space.map(op.filter->needs(back.map(Rect::of(op.bounds)), 1 / std::max(op.space.meanScale(), 1e-3f))).roundOut();
        under = runFilter(*this, frame_, *op.filter, {t.to, t.cornerX, t.cornerY, seen.intersect(t.at)}, op.space, op.bounds);
    }
    const TextureRef from = target().to;
    open(op.bounds);
    put(under, Blend::Src, op.bounds);
    if (under.texture && under.texture != from) target().read.push_back(under.texture);
}

void GpuCompiler::endLayer(const Op& op) {
    GpuPicture made = close();
    const TextureRef own = made.texture;
    const Matrix back = op.place.inverse();
    if (op.filter) made = runFilter(*this, frame_, *op.filter, made, op.space, back.map(Rect::of(op.bounds)).roundOut());
    Target& t = target();
    const IRect r = op.bounds.intersect(t.at);
    if (!r.empty() && t.to && (made.texture || erases(op.blend))) {
        Source s;
        s.texture = made.texture;
        GpuQuad q;
        if (!made.texture) {
            // Nothing in it, but it takes away what it lies on.
        } else if (op.place.isIdentity()) {
            q.paint = exactPaint(made);
        } else {
            q.paint = here();
            word(kPaintImage | uint32_t(Sampling::Filter::Linear) << 8);
            words(Matrix::translate(-float(made.at.left), -float(made.at.top)) * back);
            word(made.at.width()), word(made.at.height());
            word(made.at.left - made.cornerX), word(made.at.top - made.cornerY);
            word(0), word(0), word(0), word(0);
        }
        q.clip = clipWords(op.clip, r);
        const How h = how(op.blend, s, q.clip || op.coverage, r);
        if (!h.nothing) {
            q.kind = uint32_t(op.blend) << 8 | h.flags | (op.luminance ? kLuminance : 0);
            for (float& v : q.color) v = q.paint ? op.alpha : 0;
            if (h.blank) q.paint = 0, q.color[3] = 1, q.kind &= ~kLuminance;
            const TextureRef& texture = q.paint ? s.texture : nullptr;
            if (op.coverage) mask(*op.coverage, r, q, h, texture);
            else if (setRect(q, target(), r)) push(q, h, texture);
        }
    }
    if (own) target().read.push_back(own);
    if (made.texture && made.texture != own) target().read.push_back(made.texture);
}

void GpuCompiler::run(const TextureRef& to, const IRect& only) {
    const IRect all{0, 0, std::min(list_.width, to->width()), std::min(list_.height, to->height())};
    Target t;
    t.to = to;
    t.at = only.empty() ? all : all.intersect(only);
    targets_.push_back(std::move(t));
    for (const Op& op : list_.ops) {
        switch (op.shape) {
            case Op::Shape::BeginLayer: beginLayer(op); break;
            case Op::Shape::EndLayer: endLayer(op); break;
            case Op::Shape::Glyphs: glyphs(op); break;
            default: shape(op); break;
        }
    }
    while (!targets_.empty()) close();
}

} // namespace bro::gfx
