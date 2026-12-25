#include "bronze_host/host_canvas_pattern.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_runtime.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_video_frame.h"
#include "bronze_host/webgpu_bindings.h"
#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "layout/el_video.h"


#include <cmath>
#include <cstdlib>
#include <string>

namespace bro::bronze_host {

namespace {

HostClass g_canvasPatternClass;

void hostCanvasPatternDtor(void* p) {
    delete static_cast<HostCanvasPattern*>(p);
}

// DOMMatrix2DInit: a..f, with m11/m12/m21/m22/m41/m42 as the aliases. A
// member missing from the dictionary takes its identity default; when both
// spellings are present they must agree (the spec's "validate and fixup").
// Returns false (and throws) on a non-finite or contradictory member.
bool readMatrix2DInit(Value initIn, gfx::Matrix& out) {
    const Rooted init(initIn);
    double v[6] = {1, 0, 0, 1, 0, 0};
    static const char* kShort[6] = {"a", "b", "c", "d", "e", "f"};
    static const char* kLong[6] = {"m11", "m12", "m21", "m22", "m41", "m42"};
    if (ev::isObject(init)) {
        for (int i = 0; i < 6; ++i) {
            const bool hasShort = !ev::isUndefined(ev::getProperty(init, kShort[i]));
            const double s = hasShort ? ev::toDouble(ev::getProperty(init, kShort[i])) : 0.0;
            const bool hasLong = !ev::isUndefined(ev::getProperty(init, kLong[i]));
            const double l = hasLong ? ev::toDouble(ev::getProperty(init, kLong[i])) : 0.0;
            if ((hasShort && !std::isfinite(s)) || (hasLong && !std::isfinite(l))) {
                ev::throwTypeError("CanvasPattern.setTransform: matrix members must be finite");
                return false;
            }
            if (hasShort && hasLong && s != l) {
                ev::throwTypeError(std::string("CanvasPattern.setTransform: '") + kShort[i] +
                                   "' and '" + kLong[i] + "' disagree");
                return false;
            }
            if (hasShort) v[i] = s;
            else if (hasLong) v[i] = l;
        }
    } else if (!ev::isUndefined(init) && !ev::isNull(init)) {
        ev::throwTypeError("CanvasPattern.setTransform: argument is not a DOMMatrix2DInit");
        return false;
    }
    out = {static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]),
           static_cast<float>(v[3]), static_cast<float>(v[4]), static_cast<float>(v[5])};
    return true;
}

void decorateCanvasPatternProto(ObjectBuilder& b) {
    b.def("setTransform", 0, [](Value self, std::span<const Value> a) {
        auto* p = hostCanvasPatternOf(self);
        if (!p || !p->data) return ev::undefined();
        gfx::Matrix m;
        if (!readMatrix2DInit(a.empty() ? ev::undefined() : a[0], m)) return ev::undefined();
        p->data->transform = m;
        return ev::undefined();
    });
}

void installCanvasPatternClass() {
    if (!firstInRealm(&g_canvasPatternClass)) return;
    g_canvasPatternClass.install("CanvasPattern", 0, nullptr, decorateCanvasPatternProto);
}

gfx::ImageRef imageFromRgba(const uint8_t* rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0) return nullptr;
    return gfx::Image::copy(rgba, w, h, static_cast<size_t>(w) * 4, false);
}

// What createPattern's image argument resolves to. `bad` is the spec's
// "not usable yet" answer, which makes createPattern return null; a thrown
// error has already been raised when `threw` is set.
struct PatternSource {
    gfx::ImageRef image;
    bool bad = false;
    bool threw = false;
};

PatternSource resolvePatternSource(Value srcIn) {
    const Rooted src(srcIn);
    PatternSource out;
    if (auto* bmp = hostImageBitmapOfMut(src)) {
        if (bmp->closed) {
            ev::throwValue(hostMakeDomError("InvalidStateError",
                "createPattern: the ImageBitmap has been closed or transferred"));
            out.threw = true;
            return out;
        }
        out.image = bmp->image();
        if (!out.image) out.bad = true;
        return out;
    }
    if (const HostVideoFrame* frame = hostVideoFrameOf(src)) {
        out.image = frame->image();
        if (!out.image) {
            ev::throwValue(hostMakeDomError("InvalidStateError", "createPattern: the VideoFrame is closed"));
            out.threw = true;
        }
        return out;
    }
    if (const HostImage* img = hostImageOf(src)) {
        if (!img->complete) { out.bad = true; return out; }
        if (!img->ok || !img->rgba()) {
            if (img->src.empty()) { out.bad = true; return out; }
            ev::throwValue(hostMakeDomError("InvalidStateError",
                "createPattern: the image is broken"));
            out.threw = true;
            return out;
        }
        out.image = img->picture();
        if (!out.image) out.bad = true;
        return out;
    }
    if (offscreenCanvasOf(src)) {
        if (canvas::CanvasScene* off = offscreenSceneOf(src)) out.image = off->snapshotImage();
        if (!out.image) out.bad = true;
        return out;
    }
    if (dom::Element* el = hostElementOf(src)) {
        std::string tag = el->tagName();
        for (char& c : tag) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (tag == "canvas") {
            const std::string& wa = el->getAttribute("width");
            const std::string& ha = el->getAttribute("height");
            if ((!wa.empty() && std::atoi(wa.c_str()) == 0) ||
                (!ha.empty() && std::atoi(ha.c_str()) == 0)) {
                ev::throwValue(hostMakeDomError("InvalidStateError",
                    "createPattern: the canvas has a zero width or height"));
                out.threw = true;
                return out;
            }
            if (el->webgpuContext()) {
                std::vector<uint8_t> px;
                int w = 0, h = 0;
                if (readWebGPUCanvas(el, px, w, h)) out.image = imageFromRgba(px.data(), w, h);
                if (!out.image) out.bad = true;
                return out;
            }
            if (!el->canvasScene()) {
                if (auto* eng = hostEngine()) eng->createCanvasContext(el);
            }
            // The snapshot is a copy, so the pattern keeps the canvas as
            // it was at createPattern time, as the spec requires, whatever is
            // drawn on the canvas afterwards.
            if (auto* cs = static_cast<canvas::CanvasScene*>(el->canvasScene())) {
                out.image = cs->snapshotImage();
            }
            if (!out.image) out.bad = true;
            return out;
        }
        // An <img> that has never been given a source carries no decoded
        // image at all (st->image is made on the first src): its request is
        // "unavailable", which is not usable yet — null, not a TypeError.
        if (tag == "img") {
            out.bad = true;
            return out;
        }
        if (auto* vc = el->videoControl()) {
            int vw = 0, vh = 0;
            const uint8_t* px = vc->currentFrameRgba(&vw, &vh);
            out.image = imageFromRgba(px, vw, vh);
            if (!out.image) out.bad = true;  // HAVE_NOTHING: no frame yet
            return out;
        }
    }
    ev::throwTypeError("createPattern: argument is not a CanvasImageSource "
                       "(HTMLImageElement, HTMLCanvasElement, HTMLVideoElement or ImageBitmap)");
    out.threw = true;
    return out;
}

}  // namespace

HostCanvasPattern* hostCanvasPatternOf(Value v) {
    return static_cast<HostCanvasPattern*>(g_canvasPatternClass.unwrap(v));
}

Value createCanvasPatternValue(std::span<const Value> a) {
    installCanvasPatternClass();
    if (a.empty()) return ev::throwTypeError("createPattern requires an image argument");

    // Repetition first: a bad one is a SyntaxError even when the image would
    // have answered null. null and "" both mean "repeat".
    gfx::Tile tx = gfx::Tile::Repeat, ty = gfx::Tile::Repeat;
    if (a.size() >= 2 && !ev::isNull(a[1]) && !ev::isUndefined(a[1])) {
        std::string rep = ev::toUtf8(a[1]);
        if (rep.empty() || rep == "repeat") {
        } else if (rep == "repeat-x") {
            ty = gfx::Tile::None;
        } else if (rep == "repeat-y") {
            tx = gfx::Tile::None;
        } else if (rep == "no-repeat") {
            tx = ty = gfx::Tile::None;
        } else {
            return ev::throwValue(hostMakeDomError("SyntaxError",
                "createPattern: '" + rep + "' is not a valid repetition"));
        }
    } else if (a.size() < 2) {
        return ev::throwTypeError("createPattern requires a repetition argument");
    }

    PatternSource s = resolvePatternSource(a[0]);
    if (s.threw) return ev::undefined();
    if (s.bad || !s.image) return ev::null();

    auto* p = new HostCanvasPattern();
    p->data = std::make_shared<canvas::CanvasPatternData>();
    p->data->image = std::move(s.image);
    p->data->tileX = tx;
    p->data->tileY = ty;
    return g_canvasPatternClass.make(p, hostCanvasPatternDtor);
}

}  // namespace bro::bronze_host
