// Painting: colours, paths, patterns, shadings, images and soft masks.

#include "gfx/cpu.h"
#include "pdf/read/image.h"
#include "pdf/read/interp.h"
#include "pdf/read/shading.h"
#include "pdf/read/vectors.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bro::pdf::read {

// ---- Colours ---------------------------------------------------------------

void Interpreter::setDevice(Ink& ink, ColorSpace::Kind kind, const std::vector<Object>& a, const Object& resources) {
    if (fixedInk_) return;
    ink.space = ColorSpace::device(doc_, kind, resources);
    ink.pattern = {};
    ink.c = ink.space->initial();
    for (size_t i = 0; i < static_cast<size_t>(ink.space->components); ++i) ink.c[i] = number(a, i);
    ink.rgb = ink.space->rgb(ink.c.data(), s_.how);
}

void Interpreter::setRendering(const Rendering& how) {
    if (fixedInk_ || how == s_.how) return;
    s_.how = how;
    for (Ink* const ink : {&s_.fill, &s_.line}) {
        const ColorSpaceRef space = ink->space->kind == ColorSpace::Kind::Pattern ? ink->space->base : ink->space;
        if (space) ink->rgb = space->rgb(ink->c.data(), how);
    }
}

gfx::Blend Interpreter::mixing(const Ink& ink, bool over) const {
    return over && overprint_ && s_.blend == gfx::Blend::SrcOver && ink.space->leavesInks(ink.c.data(), s_.overMode) ? gfx::Blend::Multiply : s_.blend;
}

void Interpreter::setSpace(Ink& ink, const Object& name, const Object& resources) {
    if (fixedInk_) return;
    ColorSpaceRef s = ColorSpace::load(doc_, name, resources);
    if (!s) {
        doc_.problem("a colour space cannot be read: " + name.text());
        s = ColorSpace::device(ColorSpace::Kind::Gray);
    }
    ink.space = std::move(s);
    ink.pattern = {};
    ink.c = ink.space->initial();
    ink.rgb = ink.space->kind == ColorSpace::Kind::Pattern ? gfx::Color{0, 0, 0, 0} : ink.space->rgb(ink.c.data(), s_.how);
}

void Interpreter::setColour(Ink& ink, const std::vector<Object>& a, const Object& resources) {
    if (fixedInk_ || a.empty()) return;
    const bool pattern = ink.space->kind == ColorSpace::Kind::Pattern;
    if (a.back().isName()) {
        if (!pattern) ink.space = ColorSpace::device(ColorSpace::Kind::Pattern);
        const Object patterns = doc_.at(resources, "Pattern");
        ink.pattern = patterns.dict()[a.back().text()];
        if (!ink.pattern.isRef()) ink.pattern = doc_.resolve(ink.pattern);
    }
    const ColorSpaceRef under = pattern ? ink.space->base : ink.space;
    const size_t given = a.size() - (a.back().isName() ? 1 : 0);
    if (!under || under->kind == ColorSpace::Kind::Pattern || !given) return;
    for (size_t i = 0; i < given && i < ink.c.size(); ++i) ink.c[i] = number(a, i);
    ink.rgb = under->rgb(ink.c.data(), s_.how);
}

// ---- As shapes -------------------------------------------------------------

void Interpreter::recordClip(const gfx::Path& p, const gfx::Matrix& toPoints) {
    if (vectors_) s_.clip = vectors_->clip(p.transformed(toPoints), s_.clip);
}

int Interpreter::maskNumber() {
    if (!s_.mask) return -1;
    Mask& mask = *s_.mask;
    if (mask.number >= 0) return mask.number;
    const gfx::ImageRef image = maskImage(mask);
    if (!image) return -1;
    vectors_->masks.push_back({image, view_.inverse()});
    return mask.number = static_cast<int>(vectors_->masks.size()) - 1;
}

void Interpreter::recordPath(const gfx::Path& p, const gfx::Paint& paint) {
    if (!vectors_) return;
    Vectors::Item item;
    item.clip = s_.clip;
    item.mask = maskNumber();
    item.blend = s_.blend;
    item.color = paint.color;
    item.place = s_.ctm;
    item.path = p;
    item.stroke = paint.stroke;
    if (item.stroke && s_.stroke.width > 0) item.stroke->width = s_.stroke.width;   // as thin as it is, not a pixel
    item.shader = paint.shader;
    vectors_->add(std::move(item));
}

void Interpreter::recordPicture(const gfx::ImageRef& image) {
    if (!vectors_) return;
    Vectors::Item item;
    item.kind = Vectors::Item::Kind::Picture;
    item.clip = s_.clip;
    item.mask = maskNumber();
    item.blend = s_.blend;
    item.color.a = s_.fillAlpha;
    item.place = s_.ctm * gfx::Matrix{1 / static_cast<float>(image->width()), 0, 0, -1 / static_cast<float>(image->height()), 0, 1};
    item.image = image;
    vectors_->add(std::move(item));
}

void Interpreter::recordGroup(float alpha, gfx::Blend blend) {
    if (!vectors_) return;
    Vectors::Item item;
    item.clip = s_.clip;
    item.mask = maskNumber();
    item.blend = blend;
    item.color.a = alpha;
    vectors_->open(std::move(item));
}

void Interpreter::recordGroupEnd() {
    if (vectors_) vectors_->close();
}

// ---- Paths -----------------------------------------------------------------

void Interpreter::finishPath(bool fill, bool stroke, gfx::FillRule rule) {
    path_.rule = rule;
    if (!path_.empty() && path_.finite()) {
        // What is seen: a path that only clips is no line of a table.
        const bool filled = fill && s_.fillAlpha > 0, stroked = stroke && s_.lineAlpha > 0;
        if (collected_ && !hidden_ && (filled || stroked)) {
            const gfx::Color& c = s_.fill.rgb;
            const bool paper = !stroked && s_.fill.space->kind != ColorSpace::Kind::Pattern && std::min({c.r, c.g, c.b}) > 0.98f;
            noteRules(path_, !filled, paper);
            if (const gfx::Rect r = s_.ctm.map(path_.bounds()); !paper && r.finite()) {
                noteDrawn(r);
                if (collected_->drawings.size() < 200'000) collected_->drawings.push_back(r);
            }
        }
        if (drawing()) {
            if (fill) fillPath(path_, Object());
            if (stroke) strokePath(path_, Object());
        }
    }
    if (clip_) {
        gfx::Path p = path_;
        p.rule = *clip_;
        recordClip(p, s_.ctm);
        if (canvas_) {
            if (p.empty()) canvas_->clipRect({0, 0, 0, 0});
            else canvas_->clipPath(p);
        }
        clip_.reset();
    }
    path_.clear();
}

void Interpreter::fillPath(const gfx::Path& p, const Object&) {
    const gfx::Blend blend = std::exchange(s_.blend, mixing(s_.fill, s_.overFill));
    paint(p, s_.fill, s_.fillAlpha, nullptr);
    s_.blend = blend;
}

void Interpreter::strokePath(const gfx::Path& p, const Object&) {
    gfx::Stroke stroke = s_.stroke;
    // A line thinner than a pixel is drawn a pixel wide, as other viewers do.
    const float scale = (view_ * s_.ctm).meanScale();
    if (stroke.width * scale < 1) stroke.width = scale > 1e-6f ? 1 / scale : 0;
    const gfx::Blend blend = std::exchange(s_.blend, mixing(s_.line, s_.overLine));
    paint(p, s_.line, s_.lineAlpha, &stroke);
    s_.blend = blend;
}

void Interpreter::paint(const gfx::Path& p, const Ink& ink, float alpha, const gfx::Stroke* stroke) {
    gfx::Paint paint;
    paint.color = ink.rgb.withAlpha(alpha);
    if (stroke) paint.stroke = *stroke;
    if (ink.space->kind == ColorSpace::Kind::Pattern) {
        const Object pattern = doc_.resolve(ink.pattern);
        const Dict& d = pattern.dict();
        paint.color = {0, 0, 0, alpha};
        if (doc_.at(d, "PatternType").integer() == 2) {
            std::vector<float> m;
            for (const double v : doc_.numbers(d["Matrix"])) m.push_back(static_cast<float>(v));
            const gfx::Matrix own = m.size() >= 6 ? gfx::Matrix{m[0], m[1], m[2], m[3], m[4], m[5]} : gfx::Matrix{};
            bool ok = false;
            const gfx::Matrix back = (view_ * s_.ctm).inverse(&ok);
            if (!ok) return;
            const Shading s = makeShading(doc_, d["Shading"], Object(), view_ * parent_ * own, back, canvas_->clipBounds(), s_.how);
            if (s.background) {
                gfx::Paint under = paint;
                under.color = s.background->withAlpha(alpha);
                recordPath(p, under);
                masked([&](gfx::Blend b) {
                    under.blend = b;
                    canvas_->drawPath(p, under);
                });
            }
            if (!s.shader) return;
            paint.shader = s.shader;
        } else {
            bool done = false;
            gfx::Path area = p;
            if (stroke) area = gfx::strokeOutline(p, *stroke, (view_ * s_.ctm).meanScale());
            if (!tiled(area, ink, pattern, paint, done) || done) return;
        }
    }
    if (!(paint.color.a > 0)) return;
    recordPath(p, paint);
    masked([&](gfx::Blend b) {
        paint.blend = b;
        canvas_->drawPath(p, paint);
    });
}

void Interpreter::noteDrawn(const gfx::Rect& r) {
    if (mark_ < 0 || !r.finite()) return;
    Mark& m = collected_->marks[static_cast<size_t>(mark_)];
    m.box = m.drawn ? gfx::Rect{std::min(m.box.left, r.left), std::min(m.box.top, r.top), std::max(m.box.right, r.right), std::max(m.box.bottom, r.bottom)} : r;
    m.drawn = true;
}

void Interpreter::noteRules(const gfx::Path& p, bool stroked, bool paper) {
    if (collected_->rules.size() > 200'000) return;
    const gfx::Matrix m = s_.ctm;
    const float half = stroked ? std::max(0.25f, s_.stroke.width * m.meanScale() / 2) : 0;
    const auto add = [&](gfx::Rect r) {
        if (std::min(r.width(), r.height()) <= 4 && std::max(r.width(), r.height()) >= 4) collected_->rules.push_back(r);
    };
    const auto points = p.points();
    if (stroked) {
        gfx::Point at, start;
        size_t k = 0;
        for (const gfx::Path::Verb v : p.verbs()) {
            gfx::Point to = at;
            bool line = false;
            switch (v) {
            case gfx::Path::Verb::Move: at = start = m.map(points[k++]); continue;
            case gfx::Path::Verb::Line: to = m.map(points[k++]); line = true; break;
            case gfx::Path::Verb::Quad: k += 2; to = m.map(points[k - 1]); break;
            case gfx::Path::Verb::Cubic: k += 3; to = m.map(points[k - 1]); break;
            case gfx::Path::Verb::Close: to = start; line = true; break;
            }
            if (line && (std::fabs(to.x - at.x) < 0.5f || std::fabs(to.y - at.y) < 0.5f))
                add(gfx::Rect{at.x, at.y, to.x, to.y}.sorted().outset(half, half));
            at = to;
        }
        return;
    }
    // Filled boxes: a thin one is a line; a large one has edges a table can go by, unless it is as white as the paper.
    size_t k = 0;
    gfx::Rect box;
    size_t corners = 0;
    bool square = true;
    const auto finish = [&] {
        if (square && corners >= 4 && corners <= 5) {
            if (std::min(box.width(), box.height()) <= 4) add(box);
            else if (!paper && (box.width() < page_.width() * 0.98f || box.height() < page_.height() * 0.98f)) {
                add({box.left, box.top, box.right, box.top + 0.5f});
                add({box.left, box.bottom - 0.5f, box.right, box.bottom});
                add({box.left, box.top, box.left + 0.5f, box.bottom});
                add({box.right - 0.5f, box.top, box.right, box.bottom});
            }
        }
        corners = 0;
        square = true;
    };
    gfx::Point last;
    for (const gfx::Path::Verb v : p.verbs()) {
        if (v == gfx::Path::Verb::Move) finish();
        if (v == gfx::Path::Verb::Quad || v == gfx::Path::Verb::Cubic) {
            k += v == gfx::Path::Verb::Quad ? 2 : 3;
            square = false;
            continue;
        }
        if (v == gfx::Path::Verb::Close) continue;
        const gfx::Point q = m.map(points[k++]);
        if (!corners) box = {q.x, q.y, q.x, q.y};
        else {
            if (std::fabs(q.x - last.x) > 0.5f && std::fabs(q.y - last.y) > 0.5f) square = false;
            box = {std::min(box.left, q.x), std::min(box.top, q.y), std::max(box.right, q.x), std::max(box.bottom, q.y)};
        }
        last = q;
        ++corners;
    }
    finish();
}

// ---- Patterns and shadings -------------------------------------------------

/// A tiling pattern over `p`: as a shader that repeats its cell, or, where the
/// cell is large on the canvas, drawn there and then (`done`).
bool Interpreter::tiled(const gfx::Path& p, const Ink& ink, const Object& pattern, gfx::Paint& paint, bool& done) {
    if (!pattern.isStream() || depth_ >= 8) return false;
    const auto numbers = [&](const char* key) {
        std::vector<float> out;
        for (const double v : doc_.numbers(pattern.dict()[key])) out.push_back(static_cast<float>(std::clamp(v, -1e9, 1e9)));
        return out;
    };
    const std::vector<float> m = numbers("Matrix"), b = numbers("BBox");
    if (b.size() < 4) return false;
    const gfx::Rect box = gfx::Rect{b[0], b[1], b[2], b[3]}.sorted();
    float dx = std::fabs(static_cast<float>(doc_.at(pattern, "XStep").number())), dy = std::fabs(static_cast<float>(doc_.at(pattern, "YStep").number()));
    if (!(dx > 0)) dx = box.width();
    if (!(dy > 0)) dy = box.height();
    if (box.empty() || !(dx > 0) || !(dy > 0)) return false;
    const gfx::Matrix toPoints = parent_ * (m.size() >= 6 ? gfx::Matrix{m[0], m[1], m[2], m[3], m[4], m[5]} : gfx::Matrix{});
    const gfx::Matrix toPixels = view_ * toPoints;
    bool ok = false, invertible = false;
    const gfx::Matrix toUser = s_.ctm.inverse(&ok) * toPoints, back = toPixels.inverse(&invertible);
    if (!ok || !invertible) return false;

    const Bytes code = doc_.bytes(pattern);
    const Object resources = doc_.at(pattern, "Resources");
    const bool uncoloured = doc_.at(pattern, "PaintType").integer() == 2;
    const Ink outer = ink;
    int within = -1;   // the clip of a cell that is drawn where it lies
    // The cell's contents, with the pattern's space moved by whole steps.
    const auto cell = [&](float x, float y) {
        pushState();
        State fresh;
        fresh.ctm = toPoints * gfx::Matrix::translate(x, y);
        fresh.clip = within;
        if (uncoloured) {
            fresh.fill.rgb = fresh.line.rgb = outer.rgb.withAlpha(1);
            fresh.fill.space = fresh.line.space = ColorSpace::device(ColorSpace::Kind::Rgb);
        }
        s_ = fresh;
        const gfx::Matrix parent = std::exchange(parent_, s_.ctm);
        const int fixed = fixedInk_;
        if (uncoloured) ++fixedInk_;
        Collected* const collected = std::exchange(collected_, nullptr);
        toCanvas();
        canvas_->clipRect(box);
        recordClip(gfx::Path().addRect(box), s_.ctm);
        run(code, resources);
        collected_ = collected;
        fixedInk_ = fixed;
        parent_ = parent;
        popState();
    };

    const float wide = dx * std::hypot(toPixels.a, toPixels.b), high = dy * std::hypot(toPixels.c, toPixels.d);
    if (!(wide > 0.01f) || !(high > 0.01f)) return false;
    // The steps whose cells reach into `r`, of the pattern's space.
    const auto reach = [&](const gfx::Rect& r, int most, int (&x)[2], int (&y)[2]) {
        const auto held = [&](float v) { return static_cast<int>(std::clamp(v, -1e6f, 1e6f)); };
        x[0] = held(std::floor((r.left - box.right) / dx)) + 1;
        x[1] = std::min(held(std::ceil((r.right - box.left) / dx)), x[0] + most);
        y[0] = held(std::floor((r.top - box.bottom) / dy)) + 1;
        y[1] = std::min(held(std::ceil((r.bottom - box.top) / dy)), y[0] + most);
    };
    if (wide > 512 || high > 512) {
        done = true;
        masked([&](gfx::Blend blend) {
            gfx::Layer layer;
            layer.alpha = paint.color.a;
            layer.blend = blend;
            const int depth = canvas_->save();
            canvas_->clipPath(p);
            const gfx::Rect seen = back.map(gfx::Rect::of(canvas_->clipBounds()));
            const bool plain = layer.alpha >= 1 && blend == gfx::Blend::SrcOver;
            if (!plain) canvas_->saveLayer(layer);
            recordGroup(layer.alpha, s_.blend);
            if (vectors_) within = vectors_->clip(p.transformed(s_.ctm), s_.clip);
            int x[2], y[2];
            reach(seen, 40, x, y);
            for (int j = y[0]; j < y[1]; ++j)
                for (int i = x[0]; i < x[1] && !doc_.budget.spent(); ++i) cell(static_cast<float>(i) * dx, static_cast<float>(j) * dy);
            recordGroupEnd();
            canvas_->restoreToCount(depth);
        });
        return true;
    }

    const int num = ink.pattern.ref().num;
    const gfx::Color colour = uncoloured ? outer.rgb : gfx::Color{};
    gfx::ImageRef picture;
    for (const Cell& c : cells_) if (num && c.num == num && c.toPixels == toPixels && c.color == colour) picture = c.image;
    const int w = std::clamp(static_cast<int>(std::ceil(wide - 0.01f)), 1, 512), h = std::clamp(static_cast<int>(std::ceil(high - 0.01f)), 1, 512);
    const gfx::Matrix fromCell = gfx::Matrix::scale(dx / static_cast<float>(w), dy / static_cast<float>(h));   // of its pixels to the pattern's space
    if (!picture) {
        // The canvas's points are the page's: `view` takes them back to the pattern's space and on to the cell's pixels.
        const gfx::Matrix view = fromCell.inverse() * toPoints.inverse();
        picture = raster(w, h, view, nullptr, [&] {
            int x[2], y[2];
            reach({0, 0, dx, dy}, 8, x, y);
            for (int j = y[0]; j < y[1]; ++j) for (int i = x[0]; i < x[1]; ++i) cell(static_cast<float>(i) * dx, static_cast<float>(j) * dy);
        });
        if (!picture) return false;
        if (cells_.size() >= 32) cells_.erase(cells_.begin());
        cells_.push_back({num, toPixels, colour, picture});
    }
    paint.shader = gfx::Shader::picture(picture, gfx::Tile::Repeat, gfx::Tile::Repeat, {}, toUser * fromCell);
    return true;
}

void Interpreter::shade(const Object& shading, const Object& resources) {
    if (!drawing()) return;
    bool ok = false;
    const gfx::Matrix toPixels = view_ * s_.ctm, back = toPixels.inverse(&ok);
    if (!ok) return;
    const Shading s = makeShading(doc_, shading, resources, toPixels, back, canvas_->clipBounds(), s_.how);
    if (!s.shader) {
        doc_.problem("a shading cannot be read");
        return;
    }
    gfx::Paint paint;
    paint.shader = s.shader;
    paint.color.a = s_.fillAlpha;
    if (vectors_) recordPath(gfx::Path().addRect(s.box ? *s.box : back.map(gfx::Rect::of(canvas_->clipBounds()))), paint);
    masked([&](gfx::Blend b) {
        paint.blend = b;
        const int depth = canvas_->save();
        if (s.box) canvas_->clipRect(*s.box);
        canvas_->drawAll(paint);
        canvas_->restoreToCount(depth);
    });
}

// ---- Images ----------------------------------------------------------------

void Interpreter::image(const Object& o, const Object& resources) {
    if (hidden_) return;
    const gfx::Matrix m = view_ * s_.ctm;
    if (collected_) {
        const int w = doc_.at(o, o.dict().has("Width") ? "Width" : "W").integer(), h = doc_.at(o, o.dict().has("Height") ? "Height" : "H").integer();
        const gfx::Rect r = s_.ctm.map(gfx::Rect{0, 0, 1, 1});
        noteDrawn(r);
        if (collected_->pictures.size() < 100'000) collected_->pictures.push_back({r, w, h});
    }
    if (!canvas_ || canvas_->culls({0, 0, 1, 1})) return;
    const float wide = std::hypot(m.a, m.b), high = std::hypot(m.c, m.d);
    if (!std::isfinite(wide) || !std::isfinite(high)) return;
    const bool stencil = doc_.at(o, o.dict().has("ImageMask") ? "ImageMask" : "IM").boolean();
    const int num = !stencil && o.stream() ? o.stream()->id.num : 0;
    Picture p;
    const auto kept = num ? doc_.images.find(num) : doc_.images.end();
    // One kept from a smaller drawing may be too coarse now.
    if (kept != doc_.images.end() && (static_cast<float>(kept->second->width()) >= wide * 0.99f || kept->second->width() >= doc_.at(o, "Width").integer())) {
        p.image = kept->second;
        p.smooth = doc_.at(o, "Interpolate").boolean();
    } else {
        p = loadImage(doc_, o, resources, s_.fill.rgb, wide, high, s_.how);
        if (num && p.image) {
            const size_t bytes = static_cast<size_t>(p.image->width()) * static_cast<size_t>(p.image->height()) * 4;
            if (doc_.imageBytes + bytes > size_t{256} << 20) {
                doc_.images.clear();
                doc_.imageBytes = 0;
            }
            doc_.images[num] = p.image;
            doc_.imageBytes += bytes;
        }
    }
    if (!p.image) return;
    recordPicture(p.image);
    const float w =static_cast<float>(p.image->width()), h = static_cast<float>(p.image->height());
    gfx::Sampling sampling;
    sampling.mipmaps = wide < w || high < h;
    if (wide >= w * 2 && high >= h * 2) sampling.filter = p.smooth ? gfx::Sampling::Filter::Cubic : gfx::Sampling::Filter::Nearest;
    const bool patterned = stencil && s_.fill.space->kind == ColorSpace::Kind::Pattern;
    gfx::Paint paint;
    paint.color.a = s_.fillAlpha;
    const auto place = [&] { canvas_->setMatrix(m * gfx::Matrix{1 / w, 0, 0, -1 / h, 0, 1}); };
    if (patterned) {   // the pattern where the stencil is
        masked([&](gfx::Blend b) {
            gfx::Layer layer;
            layer.blend = b;
            canvas_->saveLayer(layer);
            const State outer = s_;
            s_.mask = nullptr;
            s_.blend = gfx::Blend::SrcOver;
            Vectors* const vectors = std::exchange(vectors_, nullptr);   // the stencil is there already
            fillPath(gfx::Path().addRect({0, 0, 1, 1}), Object());
            vectors_ = vectors;
            s_ = outer;
            place();
            gfx::Layer keep;
            keep.blend = gfx::Blend::DstIn;
            canvas_->saveLayer(keep);
            canvas_->drawImage(p.image, {0, 0, w, h}, {0, 0, w, h}, sampling);
            canvas_->restore();
            canvas_->restore();
        });
        toCanvas();
        return;
    }
    gfx::Blend mixed = s_.blend;
    if (overprint_ && s_.overFill) {   // all of CMYK's inks are in a picture, but only its own in one of spot colours
        const ColorSpaceRef space = stencil ? nullptr : ColorSpace::load(doc_, o.dict()["ColorSpace"], resources);
        if (stencil) mixed = mixing(s_.fill, true);
        else if (space && mixed == gfx::Blend::SrcOver && space->leavesInks(s_.fill.c.data(), 0)) mixed = gfx::Blend::Multiply;
    }
    const gfx::Blend blend = std::exchange(s_.blend, mixed);
    masked([&](gfx::Blend b) {
        paint.blend = b;
        place();
        canvas_->drawImage(p.image, {0, 0, w, h}, {0, 0, w, h}, sampling, paint);
    });
    s_.blend = blend;
    toCanvas();
}

// ---- Masks -----------------------------------------------------------------

/// Draws as the state says things are mixed: `draw` is told with which blend.
/// Under a soft mask it draws into a layer, which the mask then cuts.
void Interpreter::masked(const std::function<void(gfx::Blend)>& draw) {
    if (!canvas_) return;
    const std::shared_ptr<Mask> mask = s_.mask;
    if (!mask) {
        draw(s_.blend);
        return;
    }
    const gfx::ImageRef image = maskImage(*mask);
    if (!image) {
        draw(s_.blend);
        return;
    }
    gfx::Layer layer;
    layer.blend = s_.blend;
    const gfx::Matrix matrix = canvas_->matrix();
    canvas_->setMatrix({});
    canvas_->saveLayer(layer);
    canvas_->setMatrix(matrix);
    draw(gfx::Blend::SrcOver);
    canvas_->setMatrix({});
    gfx::Paint cut;
    cut.blend = gfx::Blend::DstIn;
    const gfx::Rect all{0, 0, static_cast<float>(image->width()), static_cast<float>(image->height())};
    canvas_->drawImage(image, all, all, {gfx::Sampling::Filter::Nearest, false}, cut);
    canvas_->restore();
    canvas_->setMatrix(matrix);
}

gfx::ImageRef Interpreter::maskImage(Mask& mask) {
    if (mask.made) return mask.image;
    mask.made = true;   // also while it is being made: one within itself does nothing
    const Object group = doc_.at(mask.dict, "G");
    if (!group.isStream() || depth_ >= 12) return nullptr;
    const bool luminosity = !doc_.at(mask.dict, "S").isName("Alpha");
    gfx::Color under{0, 0, 0, 1};
    if (luminosity) {
        const std::vector<double> b = doc_.numbers(mask.dict.dict()["BC"]);
        const ColorSpaceRef space = ColorSpace::load(doc_, doc_.at(group, "Group").dict()["CS"], doc_.at(group, "Resources"));
        if (space && space->components > 0 && b.size() >= static_cast<size_t>(space->components)) {
            float c[kMostComponents] = {};
            for (size_t i = 0; i < b.size() && i < static_cast<size_t>(kMostComponents); ++i) c[i] = static_cast<float>(b[i]);
            under = space->rgb(c);
        }
    }
    FunctionRef transfer = Function::load(doc_, mask.dict.dict()["TR"]);
    if (transfer && (transfer->inputs() != 1 || transfer->outputs() != 1)) transfer = nullptr;
    const gfx::ImageRef drawn = raster(canvas_->width(), canvas_->height(), view_, luminosity ? &under : nullptr, [&] {
        State fresh;
        fresh.ctm = mask.ctm;
        s_ = fresh;
        Collected* const collected = std::exchange(collected_, nullptr);
        toCanvas();
        form(group, Object(), gfx::Matrix());
        collected_ = collected;
    });
    if (!drawn) return nullptr;
    uint8_t curve[256];
    for (int i = 0; i < 256; ++i) {
        float v = static_cast<float>(i) / 255, out[kMostComponents] = {v};
        if (transfer) (*transfer)(&v, out);
        curve[i] = static_cast<uint8_t>(std::clamp(out[0], 0.0f, 1.0f) * 255 + 0.5f);
    }
    const size_t n = static_cast<size_t>(drawn->width()) * static_cast<size_t>(drawn->height());
    auto px = std::make_shared<Bytes>(n * 4, uint8_t{0});
    const uint8_t* from = drawn->pixels();
    for (size_t i = 0; i < n; ++i, from += 4) {
        const int v = luminosity ? (from[0] * 77 + from[1] * 151 + from[2] * 28) >> 8 : from[3];
        (*px)[4 * i + 3] = curve[v];
    }
    mask.image = gfx::Image::wrap(px->data(), drawn->width(), drawn->height(), true, px);
    return mask.image;
}

gfx::ImageRef Interpreter::raster(int w, int h, const gfx::Matrix& view, const gfx::Color* under, const std::function<void()>& draw) {
    const uint64_t bytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4;
    if (w < 1 || h < 1) return nullptr;
    doc_.budget.take(bytes);
    if (doc_.budget.spent()) return nullptr;
    gfx::DisplayList list;
    auto px = std::make_shared<Bytes>(static_cast<size_t>(bytes), uint8_t{0});
    {
        gfx::Canvas canvas(list, w, h);
        if (under) canvas.clear(under->withAlpha(1));
        gfx::Canvas* const outerCanvas = std::exchange(canvas_, &canvas);
        const gfx::Matrix outerView = std::exchange(view_, view), parent = parent_;
        const State outer = s_;
        Vectors* const vectors = std::exchange(vectors_, nullptr);
        draw();
        vectors_ = vectors;
        s_ = outer;
        parent_ = parent;
        view_ = outerView;
        canvas_ = outerCanvas;
    }
    gfx::draw(list, {px->data(), static_cast<size_t>(w) * 4, gfx::IRect::xywh(0, 0, w, h)});
    return gfx::Image::wrap(px->data(), w, h, true, px);
}

} // namespace bro::pdf::read
