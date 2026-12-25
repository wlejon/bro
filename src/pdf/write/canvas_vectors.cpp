#include "pdf/write/canvas_vectors.h"

#include "gfx/filter.h"
#include "pdf/write/pdf_renderer.h"

#include <algorithm>

namespace bro::pdf::write {

namespace {

using Cmd = canvas::CanvasCmd;

bool draws(Cmd::Type t) {
    switch (t) {
    case Cmd::kFillRect:
    case Cmd::kStrokeRect:
    case Cmd::kStrokePath:
    case Cmd::kFillPath:
    case Cmd::kFillText:
    case Cmd::kStrokeText:
    case Cmd::kDrawImage: return true;
    default: return false;
    }
}

// Whether PDF can say all of it, near enough to what the canvas shows.
bool expressible(const canvas::CanvasScene::Drawing& drawing) {
    size_t layered = 0;
    for (const Cmd& c : drawing.commands) {
        if (c.type == Cmd::kPutImageData || c.type == Cmd::kAdoptImage || c.type == Cmd::kClearRect || c.type == Cmd::kReset)
            return false;
        if (!draws(c.type)) continue;
        for (const gfx::Blend b : {c.paint.blend, c.layerBlend})
            if (!blendName(b) || b == gfx::Blend::Src || b == gfx::Blend::SrcATop || b == gfx::Blend::Plus) return false;
        if (c.filter || c.shadow) ++layered;
    }
    return layered <= 200;   // each becomes a picture: past that, one of it all is less
}

gfx::Rect boundsOf(const Cmd& c) {
    gfx::Rect r;
    switch (c.type) {
    case Cmd::kFillRect:
    case Cmd::kStrokeRect: r = gfx::Rect::xywh(c.p[0], c.p[1], c.p[2], c.p[3]).sorted(); break;
    case Cmd::kStrokePath:
    case Cmd::kFillPath: r = c.path.controlBounds(); break;
    case Cmd::kFillText:
    case Cmd::kStrokeText:
        if (!c.blob) break;
        r = c.blob->bounds.offset(c.p[0], c.p[1]);
        if (c.p[2] > 0 && c.p[2] < 1) r = {r.left * c.p[2] + c.p[3], r.top, r.right * c.p[2] + c.p[3], r.bottom};
        break;
    default: r = c.dst.sorted(); break;
    }
    const float out = c.paint.stroke ? std::max(1.0f, c.paint.stroke->width) * std::max(1.0f, c.paint.stroke->miterLimit) : 1.0f;
    return r.outset(out, out);
}

void one(Painter& p, const Cmd& c, const gfx::Paint& paint, const gfx::Matrix& base, bool selectable = true) {
    const gfx::Matrix given{c.p[0], c.p[1], c.p[2], c.p[3], c.p[4], c.p[5]};
    switch (c.type) {
    case Cmd::kFillRect:
    case Cmd::kStrokeRect: p.drawRect(gfx::Rect::xywh(c.p[0], c.p[1], c.p[2], c.p[3]).sorted(), paint); break;
    case Cmd::kStrokePath:
    case Cmd::kFillPath: p.drawPath(c.path, paint); break;
    case Cmd::kClipPath: p.clipPath(c.path); break;
    case Cmd::kFillText:
    case Cmd::kStrokeText: {
        if (!c.blob) break;
        const bool narrowed = c.p[2] > 0 && c.p[2] < 1;
        if (narrowed) {
            p.save();
            p.concat(gfx::Matrix::translate(c.p[3], 0) * gfx::Matrix::scale(c.p[2], 1));
        }
        p.drawText(*c.blob, textsOf(c.text, c.clusters), c.p[0], c.p[1], paint, selectable);
        if (narrowed) p.restore();
        break;
    }
    case Cmd::kDrawImage: p.drawImage(c.img, c.src, c.dst, c.samp, paint); break;
    case Cmd::kTranslate: p.concat(gfx::Matrix::translate(c.p[0], c.p[1])); break;
    case Cmd::kRotate: p.concat(gfx::Matrix::rotate(c.p[0])); break;
    case Cmd::kScale: p.concat(gfx::Matrix::scale(c.p[0], c.p[1])); break;
    case Cmd::kSetTransform: p.setMatrix(base * given); break;
    case Cmd::kResetTransform: p.setMatrix(base); break;
    case Cmd::kConcatTransform: p.concat(given); break;
    default: break;
    }
}

// The command through a filter, whose lengths are the canvas's pixels.
void through(Painter& p, const Cmd& c, const gfx::FilterRef& filter, const gfx::Matrix& base, bool selectable) {
    const gfx::Matrix drawn = p.matrix();
    bool ok = false;
    const gfx::Matrix toCanvas = base.inverse(&ok) * drawn;
    if (!ok) return;
    p.save();
    p.setMatrix(base);
    gfx::Layer layer;
    layer.alpha = c.layerAlpha;
    layer.blend = c.layerBlend;
    layer.filter = filter;
    layer.bounds = filter->reach(toCanvas.map(boundsOf(c)));
    p.saveLayer(layer);
    p.setMatrix(drawn);
    one(p, c, c.paint, base, selectable);
    p.restore();
    p.restore();
}

} // namespace

bool drawCanvas(Painter& p, const canvas::CanvasScene::Drawing& drawing, const gfx::Rect& dst) {
    if (drawing.width <= 0 || drawing.height <= 0 || dst.empty() || !expressible(drawing)) return false;
    const int count = p.saveCount();
    p.save();
    p.clipRect(dst);
    p.concat(gfx::Matrix::translate(dst.left, dst.top) *
             gfx::Matrix::scale(dst.width() / float(drawing.width), dst.height() / float(drawing.height)));
    p.saveLayer({});   // it blends with itself, not with the page
    const gfx::Matrix base = p.matrix();
    const int floor = p.saveCount();
    for (const Cmd& c : drawing.commands) {
        if (c.type == Cmd::kSave) {
            p.save();
        } else if (c.type == Cmd::kRestore) {
            if (p.saveCount() > floor) p.restore();
        } else if (draws(c.type) && (c.filter || c.shadow)) {
            if (c.shadow) through(p, c, c.shadow, base, false);
            if (c.filter) {
                through(p, c, c.filter, base, true);
            } else {
                gfx::Paint paint = c.paint;
                paint.color.a *= c.layerAlpha;
                paint.blend = c.layerBlend;
                one(p, c, paint, base);
            }
        } else {
            one(p, c, c.paint, base);
        }
    }
    p.restoreToCount(count);
    return true;
}

} // namespace bro::pdf::write
