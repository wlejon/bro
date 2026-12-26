#include "pdf/write/painter.h"

#include "pdf/write/content.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::pdf::write {

const char* blendName(gfx::Blend b) {
    using B = gfx::Blend;
    switch (b) {
    case B::Src:
    case B::SrcOver:
    case B::SrcATop: return "/Normal";   // (paper is opaque)
    case B::Plus:                        // the nearest there is, and the same over paper
    case B::Screen: return "/Screen";
    case B::Multiply: return "/Multiply";
    case B::Overlay: return "/Overlay";
    case B::Darken: return "/Darken";
    case B::Lighten: return "/Lighten";
    case B::ColorDodge: return "/ColorDodge";
    case B::ColorBurn: return "/ColorBurn";
    case B::HardLight: return "/HardLight";
    case B::SoftLight: return "/SoftLight";
    case B::Difference: return "/Difference";
    case B::Exclusion: return "/Exclusion";
    case B::Hue: return "/Hue";
    case B::Saturation: return "/Saturation";
    case B::Color: return "/Color";
    case B::Luminosity: return "/Luminosity";
    default: return nullptr;
    }
}

Painter::Painter(Pool& pool, float width, float height, bool backdrops, float bleed)
    : pool_(pool), width_(width), height_(height), bleed_(bleed) {
    streams_.emplace_back();
    now_.clip = {-bleed, -bleed, width + bleed, height + bleed};
    if (backdrops) startUnder();
}

Painter::~Painter() = default;

// ---- State ------------------------------------------------------------------------

void Painter::openState() {
    if (now_.open) return;
    now_.open = true;
    now_.before = stream().ink;
    out() += "q\n";
}

void Painter::save() {
    mirror([](gfx::Canvas& c) { c.save(); });
    stack_.push_back(now_);
    now_.open = false;
    now_.layer = false;
}

void Painter::saveLayer(const gfx::Layer& layer) {
    const bool mask = layer.luminance || layer.blend == gfx::Blend::DstIn;
    if (raster_) raster_->canvas->saveLayer(layer);
    if (shadow_) shadow_->canvas->saveLayer(layer);
    if (under_ && stack_.size() <= under_->mutedAbove) {
        under_->canvas->save();
        if (mask) under_->mutedAbove = std::min(under_->mutedAbove, stack_.size());
    }
    stack_.push_back(now_);
    now_.open = false;
    now_.layer = false;
    if (raster_) return;

    const gfx::Rect bounds = layer.bounds ? now_.matrix.map(*layer.bounds).intersect(now_.clip) : now_.clip;
    gfx::Layer kept = layer;
    if (now_.recolour && !mask && layer.blend != gfx::Blend::SrcOver) wantedPictures_ = true;
    if (layer.filter && !keepsVectors(kept, bounds)) {
        if (now_.recolour) wantedPictures_ = true;
        raster_ = makeRaster(bounds, pool_.dpi / 96);
        now_.clip = bounds;
        if (!raster_) {
            now_.clip = {};
            return;
        }
        raster_->level = stack_.size();
        raster_->alpha = layer.alpha;
        raster_->blend = layer.blend;
        raster_->canvas->setMatrix(raster_->base * now_.matrix);
        gfx::Layer inner;
        inner.filter = layer.filter;
        inner.bounds = layer.bounds;
        raster_->canvas->saveLayer(inner);
        return;
    }
    streams_.emplace_back();
    now_.layer = true;
    now_.how = kept;
    if (mask) {
        ++masked_;
        now_.recolour = nullptr;   // how light it is, not what it looks like
    }
    if (layer.bounds) {
        gfx::Path p;
        p.addRect(*layer.bounds);
        clipTo(p, false);
        now_.clip = bounds;
    }
}

void Painter::restore() {
    if (stack_.empty()) return;
    State done = std::move(now_);
    now_ = std::move(stack_.back());
    stack_.pop_back();
    if (under_ && stack_.size() <= under_->mutedAbove) {
        under_->canvas->restore();
        if (stack_.size() == under_->mutedAbove) under_->mutedAbove = SIZE_MAX;
    }
    if (raster_) {
        if (stack_.size() >= raster_->level) {
            raster_->canvas->restore();
        } else {
            // Its last level is gone: what was drawn goes where that was.
            const std::unique_ptr<Raster> r = std::move(raster_);
            placeRaster(*r);
        }
    }
    std::unique_ptr<Raster> cast;
    if (shadow_) {
        if (stack_.size() >= shadow_->level) shadow_->canvas->restore();
        else cast = std::move(shadow_);
    }
    if (done.open) {
        out() += "Q\n";
        stream().ink = done.before;
    }
    if (done.layer) closeLayer(done.how, cast.get());
}

bool Painter::restoreAs(gfx::Blend b) {
    using B = gfx::Blend;
    const bool said = b == B::DstIn || (blendName(b) && b != B::Src && b != B::SrcATop && b != B::Plus);
    if (now_.layer) {
        now_.how.blend = b;
        if (b == B::DstIn) ++masked_;
    }
    restore();
    return said;
}

void Painter::setMatrix(const gfx::Matrix& m) {
    now_.matrix = m;
    if (m.perspective() && !raster_) {
        // The rest of this level is seen at an angle.
        raster_ = makeRaster(now_.clip, pool_.dpi / 96);
        if (raster_) raster_->level = stack_.size();
        else now_.clip = {};
    }
    if (raster_) raster_->canvas->setMatrix(raster_->base * m);
    if (shadow_) shadow_->canvas->setMatrix(shadow_->base * m);
    if (under_ && stack_.size() <= under_->mutedAbove) under_->canvas->setMatrix(under_->base * m);
}

// ---- Clips ------------------------------------------------------------------------

void Painter::clipTo(const gfx::Path& p, bool evenOdd) {
    openState();
    if (!putPath(out(), p, now_.matrix)) out() += "0 0 0 0 re\n";
    out() += evenOdd ? "W* n\n" : "W n\n";
}

void Painter::clipPath(const gfx::Path& p, bool outside) {
    mirror([&](gfx::Canvas& c) { c.clipPath(p, outside); });
    if (!rastering()) {
        if (outside) {
            openState();
            gfx::Path all;
            all.addRect(now_.clip.outset(2, 2));
            all.addPath(p, now_.matrix);
            putPath(out(), all, {});
            out() += "W* n\n";
        } else {
            clipTo(p, p.rule == gfx::FillRule::EvenOdd);
        }
    }
    if (!outside) now_.clip = now_.clip.intersect(p.empty() ? gfx::Rect{} : now_.matrix.map(p.controlBounds()));
}

void Painter::clipRect(const gfx::Rect& r) {
    gfx::Path p;
    if (!r.empty()) p.addRect(r);
    clipPath(p);
}

void Painter::clipRRect(const gfx::RRect& r, bool outside) {
    gfx::Path p;
    if (!r.rect.empty()) {
        if (r.isRect()) p.addRect(r.rect);
        else p.addRRect(r);
    } else if (outside) {
        return;
    }
    clipPath(p, outside);
}

bool Painter::shows(const gfx::Rect& user) const {
    if (now_.clip.empty()) return false;
    return !now_.matrix.map(user.outset(0.01f, 0.01f)).outset(1, 1).intersect(now_.clip).empty();
}

// ---- Ink --------------------------------------------------------------------------

void Painter::useState(float alpha, gfx::Blend blend) {
    const char* mode = blendName(blend);
    if (!mode) mode = "/Normal";
    const std::string a = num(std::clamp(alpha, 0.0f, 1.0f), 4);
    const int id = pool_.once("<< /Type /ExtGState /ca " + a + " /CA " + a + " /BM " + mode + " >>");
    Stream& s = stream();
    if (std::string_view(mode) != "/Normal") s.blends = true;
    if (s.ink.state == id) return;
    s.ink.state = id;
    s.states.insert(id);
    s.out += "/G" + std::to_string(id) + " gs\n";
}

void Painter::useFill(const gfx::Color& c) {
    Stream& s = stream();
    const gfx::Color solid{c.r, c.g, c.b, 1};
    if (s.ink.fill && *s.ink.fill == solid) return;
    s.ink.fill = solid;
    putNums(s.out, {c.r, c.g, c.b}, 4);
    s.out += "rg\n";
}

void Painter::useStroke(const gfx::Color& c) {
    Stream& s = stream();
    const gfx::Color solid{c.r, c.g, c.b, 1};
    if (s.ink.stroke && *s.ink.stroke == solid) return;
    s.ink.stroke = solid;
    putNums(s.out, {c.r, c.g, c.b}, 4);
    s.out += "RG\n";
}

// ---- Shapes -----------------------------------------------------------------------

void Painter::strokePath(const gfx::Path& path, const gfx::Stroke& s) {
    const gfx::Matrix& m = now_.matrix;
    const float along = std::hypot(m.a, m.b), across = std::hypot(m.c, m.d);
    const bool even = std::fabs(along - across) <= along * 1e-3f && std::fabs(m.a * m.c + m.b * m.d) <= along * along * 1e-3f;
    if (m.determinant() == 0) return;
    // A stroke that is the same width all round goes in the page's own px.
    const bool plain = even || !(s.width > 0);
    const float k = !(s.width > 0) ? 1.0f : plain ? along : 1.0f;
    std::string& o = out();
    o += "q\n";
    if (!plain) {
        putMatrix(o, m);
        o += "cm\n";
    }
    o += num(s.width > 0 ? s.width * k : 1.0) + " w\n";
    if (s.cap != gfx::Stroke::Cap::Butt) o += s.cap == gfx::Stroke::Cap::Round ? "1 J\n" : "2 J\n";
    if (s.join != gfx::Stroke::Join::Miter) o += s.join == gfx::Stroke::Join::Round ? "1 j\n" : "2 j\n";
    else o += num(std::max(1.0f, s.miterLimit)) + " M\n";
    float total = 0;
    for (float d : s.dash) total += d;
    if (total > 0) {
        o += "[ ";
        for (float d : s.dash) o += num(std::max(0.0f, d) * k) + " ";
        float phase = std::fmod(s.dashOffset, total);
        if (phase < 0) phase += total;
        o += "] " + num(phase * k) + " d\n";
    }
    if (putPath(o, path, plain ? m : gfx::Matrix{})) o += "S\n";
    o += "Q\n";
}

/// Whether each contour lies along a line. Filled it covers nothing, but a PDF
/// reader gives such a shape the thickness of one device pixel.
static bool flat(const gfx::Path& path) {
    std::span<const gfx::Point> p = path.points();
    size_t start = 0, i = 0;
    const auto alongLine = [&](size_t end) {
        size_t far = start;
        float reach = 0;
        for (size_t k = start; k < end; ++k)
            if (const float d = std::hypot(p[k].x - p[start].x, p[k].y - p[start].y); d > reach) reach = d, far = k;
        if (reach == 0) return true;
        const float dx = (p[far].x - p[start].x) / reach, dy = (p[far].y - p[start].y) / reach;
        for (size_t k = start; k < end; ++k)
            if (std::fabs((p[k].x - p[start].x) * dy - (p[k].y - p[start].y) * dx) > reach * 1e-6f) return false;
        return true;
    };
    for (const gfx::Path::Verb v : path.verbs()) {
        if (v == gfx::Path::Verb::Move) {
            if (!alongLine(i)) return false;
            start = i;
        }
        i += v == gfx::Path::Verb::Close ? 0 : v == gfx::Path::Verb::Cubic ? 3 : v == gfx::Path::Verb::Quad ? 2 : 1;
    }
    return alongLine(i);
}

void Painter::draw(const gfx::Path& path, const gfx::Paint& paint) {
    if (path.empty() || paint.color.a <= 0) return;
    if (!paint.stroke && flat(path)) return;
    gfx::Rect bounds = path.controlBounds();
    if (paint.stroke) {
        const gfx::Stroke& s = *paint.stroke;
        const float reach = std::max(s.width, 1.0f) * (s.join == gfx::Stroke::Join::Miter ? std::max(1.0f, s.miterLimit) : 1.5f);
        bounds = bounds.outset(reach, reach);
    }
    bounds = bounds.outset(paint.blur * 3, paint.blur * 3);
    if (!shows(bounds)) return;
    const Marked mark(*this, subject_);
    if (paint.blur > 0) {
        picture(now_.matrix.map(bounds), blurScale(paint.blur), paint,
                [&](gfx::Canvas& c, const gfx::Paint& p) { c.drawPath(path, p); });
        return;
    }
    if (paint.shader) {
        const gfx::Path shape = paint.stroke ? gfx::strokeOutline(path, *paint.stroke, now_.matrix.maxScale()) : path;
        const Ink was = stream().ink;
        std::string clip = "q\n";
        if (!putPath(clip, shape, now_.matrix)) return;
        out() += clip + (shape.rule == gfx::FillRule::EvenOdd ? "W* n\n" : "W n\n");
        shade(*paint.shader, bounds, paint.color.a, paint.blend);
        out() += "Q\n";
        stream().ink = was;
        return;
    }
    useState(paint.color.a, paint.blend);
    if (paint.stroke) {
        useStroke(paint.color);
        strokePath(path, *paint.stroke);
    } else {
        useFill(paint.color);
        if (putPath(out(), path, now_.matrix)) out() += path.rule == gfx::FillRule::EvenOdd ? "f*\n" : "f\n";
    }
}

void Painter::drawPath(const gfx::Path& path, const gfx::Paint& given) {
    const gfx::Paint paint = inked(given);
    mirror([&](gfx::Canvas& c) { c.drawPath(path, paint); });
    if (!rastering()) draw(path, paint);
}

void Painter::drawRect(const gfx::Rect& r, const gfx::Paint& given) {
    const gfx::Paint paint = inked(given);
    mirror([&](gfx::Canvas& c) { c.drawRect(r, paint); });
    if (rastering() || (r.empty() && !paint.stroke)) return;
    gfx::Path p;
    p.addRect(r);
    draw(p, paint);
}

void Painter::drawRRect(const gfx::RRect& r, const gfx::Paint& given) {
    if (r.isRect()) {
        drawRect(r.rect, given);
        return;
    }
    const gfx::Paint paint = inked(given);
    mirror([&](gfx::Canvas& c) { c.drawRRect(r, paint); });
    if (rastering() || r.rect.empty()) return;
    gfx::Path p;
    p.addRRect(r);
    draw(p, paint);
}

void Painter::drawAround(const gfx::RRect& r, const gfx::Paint& given) {
    const gfx::Paint paint = inked(given);
    mirror([&](gfx::Canvas& c) { c.drawAround(r, paint); });
    if (rastering() || now_.clip.empty() || paint.color.a <= 0) return;
    const Marked mark(*this, subject_);
    if (paint.blur > 0) {
        picture(now_.clip, blurScale(paint.blur), paint, [&](gfx::Canvas& c, const gfx::Paint& p) { c.drawAround(r, p); });
        return;
    }
    gfx::Path all;
    all.addRect(now_.clip.outset(2, 2));
    gfx::Path hole;
    if (r.isRect()) hole.addRect(r.rect);
    else hole.addRRect(r);
    all.addPath(hole, now_.matrix);
    useState(paint.color.a, paint.blend);
    useFill(paint.color);
    if (putPath(out(), all, {})) out() += "f*\n";
}

// ---- Images -----------------------------------------------------------------------

void Painter::placeImage(int object, const gfx::Matrix& unitToPage) {
    stream().xobjects.insert(object);
    std::string& o = out();
    o += "q\n";
    putMatrix(o, unitToPage);
    o += "cm\n/X" + std::to_string(object) + " Do\nQ\n";
}

void Painter::drawImage(const gfx::ImageRef& given, const gfx::Rect& src, const gfx::Rect& dst, gfx::Sampling sampling,
                        const gfx::Paint& paint) {
    if (!given || src.empty() || dst.empty()) return;
    if (now_.recolour && paint.blend != gfx::Blend::SrcOver) wantedPictures_ = true;
    const gfx::ImageRef image = inkedImage(given);
    if (raster_ || shadow_ || under_) {
        if (const gfx::ImageRef r = pool_.images.readable(image))
            mirror([&](gfx::Canvas& c) { c.drawImage(r, src, dst, sampling, paint, true); });
    }
    if (rastering() || !shows(dst) || paint.color.a <= 0) return;
    const Images::Placed placed = pool_.images.of(image, sampling.filter != gfx::Sampling::Filter::Nearest);
    if (placed.object == 0) return;
    const gfx::Rect whole{0, 0, float(image->width()), float(image->height())};
    const float sx = dst.width() / src.width(), sy = dst.height() / src.height();
    const gfx::Matrix toPage = now_.matrix * gfx::Matrix::translate(dst.left - src.left * sx, dst.top - src.top * sy) *
                               gfx::Matrix::scale(whole.width() * sx, whole.height() * sy) * placed.picture *
                               gfx::Matrix{1, 0, 0, -1, 0, 1};
    const Marked mark(*this, subject_);
    useState(paint.color.a, paint.blend);
    const bool part = !src.contains(whole);
    if (part) {
        const Ink was = stream().ink;
        gfx::Path p;
        p.addRect(dst);
        out() += "q\n";
        putPath(out(), p, now_.matrix);
        out() += "W n\n";
        placeImage(placed.object, toPage);
        out() += "Q\n";
        stream().ink = was;
    } else {
        placeImage(placed.object, toPage);
    }
}

// ---- Groups -----------------------------------------------------------------------

std::string Painter::resourcesOf(const Stream& s) {
    std::string r = "<<";
    const auto list = [&](const char* kind, char letter, const std::set<int>& ids) {
        if (ids.empty()) return;
        r += std::string(" ") + kind + " <<";
        for (int id : ids) r += std::string(" /") + letter + std::to_string(id) + " " + Doc::ref(id);
        r += " >>";
    };
    list("/Font", 'F', s.fonts);
    list("/XObject", 'X', s.xobjects);
    list("/ExtGState", 'G', s.states);
    list("/Shading", 'S', s.shadings);
    return r + " >>";
}

int Painter::form(Stream& s, const char* colourSpace) {
    std::string dict = "/Type /XObject /Subtype /Form /BBox [" + num(-bleed_) + " " + num(-bleed_) + " " + num(width_ + bleed_) + " " +
                       num(height_ + bleed_) + "] /Group << /S /Transparency /CS " + colourSpace + " /I true >> /Resources " + resourcesOf(s);
    if (!tags_ || s.marks.empty()) return pool_.doc.addStream(dict, s.out);
    const int key = tags_->newKey();
    const int object = pool_.doc.addStream(dict + " /StructParents " + std::to_string(key), s.out);
    forms_.push_back({key, object, std::exchange(s.marks, {})});
    return object;
}

void Painter::closeLayer(const gfx::Layer& how, Raster* shadow) {
    Stream s = std::move(streams_.back());
    streams_.pop_back();
    for (const int mask : std::exchange(s.masks, {})) {
        const int inner = form(s);
        Stream seen;
        seen.states.insert(mask);
        seen.xobjects.insert(inner);
        seen.out = "/G" + std::to_string(mask) + " gs\n/X" + std::to_string(inner) + " Do\n";
        s = std::move(seen);
    }
    if (how.luminance || how.blend == gfx::Blend::DstIn) {
        --masked_;
        const int group = form(s);
        stream().masks.push_back(pool_.once("<< /Type /ExtGState /SMask << /Type /Mask /S " +
                                            std::string(how.luminance ? "/Luminosity" : "/Alpha") + " /G " + Doc::ref(group) +
                                            " >> >>"));
        return;
    }
    if (shadow) placeRaster(*shadow);
    if (s.out.empty() || how.alpha <= 0) return;
    if (how.alpha >= 1 && how.blend == gfx::Blend::SrcOver && !s.blends) {
        // Nothing about it needs a group.
        Stream& to = stream();
        to.out += "q\n" + s.out + "Q\n";
        to.fonts.merge(s.fonts);
        to.xobjects.merge(s.xobjects);
        to.states.merge(s.states);
        to.shadings.merge(s.shadings);
        to.marks.insert(to.marks.end(), s.marks.begin(), s.marks.end());
        return;
    }
    const int group = form(s);
    useState(how.alpha, how.blend);
    stream().xobjects.insert(group);
    out() += "/X" + std::to_string(group) + " Do\n";
}

Painter::Content Painter::finish(int over) {
    restoreToCount(1);
    if (raster_) {
        const std::unique_ptr<Raster> r = std::move(raster_);
        placeRaster(*r);
    }
    if (now_.open) out() += "Q\n";
    now_.open = false;
    Stream& s = stream();
    if (over != 0) {
        s.xobjects.insert(over);
        s.out += "/Artifact << /Type /Pagination >> BDC\nq\n/X" + std::to_string(over) + " Do\nQ\nEMC\n";
    }
    return {std::move(s.out), resourcesOf(s), std::move(s.marks), std::move(forms_)};
}

} // namespace bro::pdf::write
