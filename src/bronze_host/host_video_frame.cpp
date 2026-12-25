// VideoFrame, as WebCodecs has it: a picture in memory with a time, made from a
// canvas, an image, a video or bytes, and given by the decoders. The pixels are
// shared by its clones and by the encoders it is handed to, and never change.
// docs/webcodecs-api.js has the page.

#include "bronze_host/host_video_frame.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_canvas_source.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_natives.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "bronze_host/host_values.h"
#include "bronze_host/webgpu_bindings.h"
#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include "layout/el_video.h"
#include "video/picture_shape.h"
#include "webgl/webgl2_context.h"
#include "webgpu/gpu/descriptors.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

using video::Picture;
using video::PictureFormat;
using video::PicturePlane;
using video::PictureRef;

HostClass g_videoFrameClass;

PictureRef rgbaPicture(const uint8_t* px, int w, int h) {
    if (!px || w <= 0 || h <= 0) return nullptr;
    auto p = std::make_shared<Picture>();
    p->width = w;
    p->height = h;
    p->bytes.assign(px, px + static_cast<size_t>(w) * h * 4);
    return p;
}

[[noreturn]] void throwState(const std::string& message) { ev::throwValue(hostMakeDomError("InvalidStateError", message)); }

/// The pixels of a CanvasImageSource; null for a value that is none.
PictureRef pictureOfSource(Value source) {
    if (const HostImageBitmap* bmp = hostImageBitmapOf(source)) {
        if (!bmp->rgba()) throwState("VideoFrame: the ImageBitmap is closed");
        return rgbaPicture(bmp->rgba(), bmp->width, bmp->height);
    }
    if (canvas::CanvasScene* off = offscreenSceneOf(source)) {
        const int w = offscreenCanvasOf(source)->width, h = offscreenCanvasOf(source)->height;
        PictureRef p = w > 0 && h > 0 ? rgbaPicture(off->snapshotPixels(w, h), w, h) : nullptr;
        if (!p) throwState("VideoFrame: the canvas has no pixels");
        return p;
    }
    if (onWorkerThread()) return nullptr;
    if (const HostImage* img = hostImageOf(source)) {
        if (!img->rgba()) throwState("VideoFrame: the image has no pixels");
        return rgbaPicture(img->rgba(), img->width, img->height);
    }
    dom::Element* el = hostElementOf(source);
    if (!el) return nullptr;
    if (auto* scene = static_cast<canvas::CanvasScene*>(el->canvasScene()); scene && !el->sceneGraph() && !el->webglContext()) {
        const int w = scene->width(), h = scene->height();
        PictureRef p = rgbaPicture(scene->snapshotPixels(w, h), w, h);
        if (!p) throwState("VideoFrame: the canvas has no pixels");
        return p;
    }
    if (auto* gl = static_cast<webgl::WebGL2RenderingContext*>(el->webglContext())) {
        std::vector<uint8_t> px;
        const int w = gl->canvasWidth(), h = gl->canvasHeight();
        if (w <= 0 || h <= 0 || !gl->readCanvasStraight(px) || px.size() < static_cast<size_t>(w) * h * 4)
            throwState("VideoFrame: the canvas has no pixels");
        return rgbaPicture(px.data(), w, h);
    }
    if (el->webgpuContext() || el->sceneGraph()) {
        std::vector<uint8_t> px;
        int w = 0, h = 0;
        if (!(el->sceneGraph() ? readSceneCanvas(el, px, w, h) : readWebGPUCanvas(el, px, w, h)))
            throwState("VideoFrame: the canvas has no pixels");
        return rgbaPicture(px.data(), w, h);
    }
    if (auto* v = el->videoControl()) {
        int w = 0, h = 0;
        PictureRef p = rgbaPicture(v->currentFrameRgba(&w, &h), w, h);
        if (!p) throwState("VideoFrame: the video has no picture yet");
        return p;
    }
    return nullptr;
}

struct Copy {
    PictureRef from;              // what is copied, as it goes out, whole
    PicturePlane planes[4];
    int count = 0;
    std::vector<PlaneLayout> layout;
    size_t total = 0;
};

Copy planCopy(const HostVideoFrame& f, Value given, bool pixels) {
    if (!f.picture) throwState("VideoFrame: it is closed");
    const ev::Persistent options(given);
    const PictureRef picture = f.picture;   // (a getter of the page's may close the frame)
    Copy c;
    FrameRect r{f.x, f.y, f.width, f.height};
    if (const Value rect = frameMember(options.get(), "rect"); frameGiven(rect)) r = frameRectWithin(rect, *picture, "rect");
    const FrameFormat own{picture->format, picture->colour.depth};
    FrameFormat as = own;
    if (const std::string wanted = frameText(options.get(), "format"); !wanted.empty()) {
        const std::optional<FrameFormat> named = frameFormatNamed(wanted);
        if (!named) ev::throwTypeError("VideoFrame: there is no format '" + wanted + "'");
        as = *named;
    }
    bool p3 = false;
    if (const std::string space = frameText(options.get(), "colorSpace"); !space.empty()) {
        if (space != "srgb" && space != "display-p3")
            ev::throwTypeError("VideoFrame: '" + space + "' is not a colour space it is copied in");
        p3 = space == "display-p3" && video::pictureIsRgb(as.format);
    }
    const bool same = as.format == own.format && (video::pictureIsRgb(as.format) || as.depth == own.depth);
    if (!same && !video::pictureIsRgb(as.format))
        ev::throwValue(hostMakeDomError("NotSupportedError",
                                        "VideoFrame: it is not copied as " + frameFormatName(as.format, as.depth)));
    c.count = video::picturePlanes(as.format, r.width, r.height, c.planes, as.depth);
    c.layout = frameLayout(frameMember(options.get(), "layout"), c.planes, c.count, c.total);
    if (!pixels) return c;

    c.from = r.width == picture->width && r.height == picture->height
                 ? picture
                 : video::croppedPicture(*picture, r.x, r.y, r.width, r.height);
    if (!same || p3) {
        auto made = std::make_shared<Picture>();
        made->format = as.format;
        made->width = r.width;
        made->height = r.height;
        made->bytes = video::pictureRgba(*c.from);
        if (p3) webgpu::toDisplayP3(made->bytes.data(), made->bytes.size() / 4);
        if (as.format == PictureFormat::BGRA || as.format == PictureFormat::BGRX)
            for (size_t i = 0; i + 3 < made->bytes.size(); i += 4) std::swap(made->bytes[i], made->bytes[i + 2]);
        c.from = std::move(made);
    }
    return c;
}

HostVideoFrame* frameOf(Value v) { return static_cast<HostVideoFrame*>(g_videoFrameClass.unwrap(v)); }

const HostVideoFrame& self(Value v) {
    const HostVideoFrame* f = frameOf(v);
    if (!f) ev::throwTypeError("Illegal invocation");
    return *f;
}

/// The picture that bytes are, of which the page sees only the visibleRect.
void readBytes(HostVideoFrame& f, const ev::Persistent& source, const ev::Persistent& init) {
    const std::string name = frameText(init.get(), "format");
    if (name.empty()) ev::throwTypeError("VideoFrame: bytes need a format");
    const std::optional<FrameFormat> format = frameFormatNamed(name);
    if (!format) ev::throwTypeError("VideoFrame: there is no format '" + name + "'");
    const int w = satCast<int>(frameNumber(init.get(), "codedWidth").value_or(0));
    const int h = satCast<int>(frameNumber(init.get(), "codedHeight").value_or(0));
    if (w <= 0 || h <= 0 || !rgbaBufferFits(w, h))
        ev::throwTypeError("VideoFrame: codedWidth and codedHeight are not a picture's size");

    auto p = std::make_shared<Picture>();
    p->format = format->format;
    p->width = w;
    p->height = h;
    if (const Value space = frameMember(init.get(), "colorSpace"); ev::isObject(space)) f.space = frameSpaceOf(space);
    if (!video::pictureIsRgb(p->format)) p->colour = f.space ? frameColourOf(*f.space) : video::encodedColour();
    p->colour.depth = format->depth;
    f.width = w;
    f.height = h;
    if (const Value rect = frameMember(init.get(), "visibleRect"); frameGiven(rect)) {
        const FrameRect r = frameRectWithin(rect, *p, "visibleRect");
        f.x = r.x;
        f.y = r.y;
        f.width = r.width;
        f.height = r.height;
    }
    PicturePlane planes[4];
    const int n = video::picturePlanes(p->format, w, h, planes, p->colour.depth);
    size_t total = 0;
    const std::vector<PlaneLayout> layout = frameLayout(frameMember(init.get(), "layout"), planes, n, total);

    // Nothing of the page's runs between the address and the copy.
    uint8_t* data = nullptr;
    size_t size = 0;
    if (!frameBuffer(source.get(), data, size) || !data || size < total)
        ev::throwTypeError("VideoFrame: " + std::to_string(size) + " bytes, where the picture has " + std::to_string(total));
    p->bytes.resize(video::pictureBytes(p->format, w, h, p->colour.depth));
    for (int i = 0; i < n; ++i) {
        const PlaneLayout& l = layout[static_cast<size_t>(i)];
        for (int row = 0; row < planes[i].rows; ++row)
            std::memcpy(p->bytes.data() + planes[i].offset + static_cast<size_t>(row) * planes[i].rowBytes,
                        data + l.offset + static_cast<size_t>(row) * l.stride, static_cast<size_t>(planes[i].rowBytes));
    }
    f.picture = f.width == w && f.height == h ? PictureRef(std::move(p))
                                              : video::croppedPicture(*p, f.x, f.y, f.width, f.height);
    f.x = f.y = 0;
}

/// Without its alpha, where it has any.
PictureRef opaque(const PictureRef& p) {
    if (!video::pictureHasAlpha(p->format)) return p;
    auto out = std::make_shared<Picture>(*p);
    switch (p->format) {
        case PictureFormat::RGBA: out->format = PictureFormat::RGBX; break;
        case PictureFormat::BGRA: out->format = PictureFormat::BGRX; break;
        case PictureFormat::I420A: out->format = PictureFormat::I420; break;
        case PictureFormat::I422A: out->format = PictureFormat::I422; break;
        default: out->format = PictureFormat::I444; break;
    }
    out->bytes.resize(video::pictureBytes(out->format, out->width, out->height, out->colour.depth));
    return out;
}

int displaySize(double d) {
    if (!(d >= 1) || d > 4294967295.0) ev::throwTypeError("VideoFrame: a display size is from 1 to 4294967295");
    return satCast<int>(d);
}

Value videoFrameCtor(Value, std::span<const Value> a) {
    constexpr const char* kNeeds = "VideoFrame: needs a canvas, an image, a video, a VideoFrame or bytes";
    if (!ev::isObject(argAt(a, 0))) return ev::throwTypeError(kNeeds);
    const ev::Persistent source(argAt(a, 0)), init(argAt(a, 1));
    auto f = std::make_unique<HostVideoFrame>();
    std::optional<double> timestamp = frameNumber(init.get(), "timestamp");
    const std::optional<double> duration = frameNumber(init.get(), "duration");
    if (duration && *duration < 0) return ev::throwTypeError("VideoFrame: duration is less than 0");
    if (duration) f->duration = satCast<int64_t>(*duration);
    const std::string alpha = frameText(init.get(), "alpha");
    if (!alpha.empty() && alpha != "keep" && alpha != "discard")
        return ev::throwTypeError("VideoFrame: alpha is 'keep' or 'discard'");
    const int turn = video::quarterTurn(frameNumber(init.get(), "rotation").value_or(0));
    const bool flip = ev::toBool(frameMember(init.get(), "flip"));

    // The display size before anything is turned.
    double shownWidth = 0, shownHeight = 0;
    uint8_t* data = nullptr;
    size_t size = 0;
    if (const HostVideoFrame* from = frameOf(source.get())) {
        if (!from->picture) throwState("VideoFrame: the VideoFrame is closed");
        f->picture = from->picture;
        f->x = from->x;
        f->y = from->y;
        f->width = from->width;
        f->height = from->height;
        f->space = from->space;
        f->metadata = from->metadata;
        // It is turned as its source was, and then as it is told to.
        f->rotation = (from->rotation + (from->flip ? 360 - turn : turn)) % 360;
        f->flip = from->flip != flip;
        const bool aside = from->rotation % 180 != 0;
        shownWidth = aside ? from->displayHeight : from->displayWidth;
        shownHeight = aside ? from->displayWidth : from->displayHeight;
        if (!timestamp) timestamp = static_cast<double>(from->timestamp);
        if (!duration) f->duration = from->duration;
    } else {
        f->rotation = turn;
        f->flip = flip;
        dom::Element* const el = onWorkerThread() ? nullptr : hostElementOf(source.get());
        if (!el && frameBuffer(source.get(), data, size)) {
            if (!timestamp) return ev::throwTypeError("VideoFrame: a timestamp is needed");
            readBytes(*f, source, init);
        } else {
            f->picture = pictureOfSource(source.get());
            if (!f->picture) return ev::throwTypeError(kNeeds);
            f->width = f->picture->width;
            f->height = f->picture->height;
            if (auto* v = el ? el->videoControl() : nullptr) {
                f->rotation = video::quarterTurn(v->videoRotation() + turn);   // (its pixels are as they are stored)
                if (!timestamp) timestamp = v->currentTime() * 1e6;
            }
            if (!timestamp) return ev::throwTypeError("VideoFrame: a timestamp is needed");
        }
        shownWidth = f->width;
        shownHeight = f->height;
    }
    const bool bytes = data || size;
    f->timestamp = satCast<int64_t>(*timestamp);

    if (const Value rect = frameMember(init.get(), "visibleRect"); !bytes && frameGiven(rect)) {
        const FrameRect r = frameRectWithin(rect, *f->picture, "visibleRect");
        shownWidth = std::round(r.width * shownWidth / f->width);
        shownHeight = std::round(r.height * shownHeight / f->height);
        f->x = r.x;
        f->y = r.y;
        f->width = r.width;
        f->height = r.height;
    }
    if (f->rotation % 180) std::swap(shownWidth, shownHeight);
    const std::optional<double> dw = frameNumber(init.get(), "displayWidth"), dh = frameNumber(init.get(), "displayHeight");
    if (dw.has_value() != dh.has_value())
        return ev::throwTypeError("VideoFrame: displayWidth and displayHeight go together");
    f->displayWidth = displaySize(std::trunc(dw.value_or(shownWidth)));
    f->displayHeight = displaySize(std::trunc(dh.value_or(shownHeight)));

    if (const Value metadata = frameMember(init.get(), "metadata"); ev::isObject(metadata))
        f->metadata = frameMetadataOf(metadata);
    const std::vector<ev::Persistent> transfer = bytes ? frameTransferList(init.get()) : std::vector<ev::Persistent>();
    if (!bytes && alpha == "discard") f->picture = opaque(f->picture);
    // Only now, when nothing is left to go wrong.
    detachFrameBuffers(transfer);
    return wrapVideoFrame(std::move(f));
}

Value copyTo(const HostVideoFrame& f, const ev::Persistent& to, Value options) {
    const Copy c = planCopy(f, options, true);
    uint8_t* data = nullptr;
    size_t size = 0;
    if (!frameBuffer(to.get(), data, size)) ev::throwTypeError("VideoFrame.copyTo: needs an ArrayBuffer or a view of one");
    if (!data || size < c.total)
        ev::throwTypeError("VideoFrame.copyTo: needs a buffer of " + std::to_string(c.total) + " bytes");
    for (int i = 0; i < c.count; ++i) {
        const PlaneLayout& l = c.layout[static_cast<size_t>(i)];
        for (int row = 0; row < c.planes[i].rows; ++row)
            std::memcpy(data + l.offset + static_cast<size_t>(row) * l.stride,
                        c.from->bytes.data() + c.planes[i].offset + static_cast<size_t>(row) * c.planes[i].rowBytes,
                        static_cast<size_t>(c.planes[i].rowBytes));
    }
    return hostArrayOf(c.layout.size(), [&c](size_t i) {
        ObjectBuilder o;
        o.set("offset", ev::fromDouble(static_cast<double>(c.layout[i].offset)));
        o.set("stride", ev::fromDouble(static_cast<double>(c.layout[i].stride)));
        return o.get();
    });
}

void decorate(ObjectBuilder& b) {
    b.accessor("format", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        return f.picture ? ev::fromUtf8(frameFormatName(f.picture->format, f.picture->colour.depth)) : ev::null();
    });
    b.accessor("codedWidth", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        return ev::fromDouble(f.picture ? f.picture->width : 0);
    });
    b.accessor("codedHeight", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        return ev::fromDouble(f.picture ? f.picture->height : 0);
    });
    b.accessor("codedRect", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        return f.picture ? makeHostRectValue(0, 0, f.picture->width, f.picture->height) : ev::null();
    });
    b.accessor("visibleRect", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        return f.picture ? makeHostRectValue(f.x, f.y, f.width, f.height) : ev::null();
    });
    b.accessor("rotation", [](Value t, std::span<const Value>) { return ev::fromDouble(self(t).rotation); });
    b.accessor("flip", [](Value t, std::span<const Value>) { return ev::fromBool(self(t).flip); });
    b.accessor("displayWidth", [](Value t, std::span<const Value>) { return ev::fromDouble(self(t).displayWidth); });
    b.accessor("displayHeight", [](Value t, std::span<const Value>) { return ev::fromDouble(self(t).displayHeight); });
    b.accessor("timestamp", [](Value t, std::span<const Value>) {
        return ev::fromDouble(static_cast<double>(self(t).timestamp));
    });
    b.accessor("duration", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        return f.duration ? ev::fromDouble(static_cast<double>(*f.duration)) : ev::null();
    });
    b.accessor("colorSpace", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        if (!f.picture) return frameSpaceValue(nullptr);
        const FrameSpace space = f.space ? *f.space : frameSpaceOfPicture(*f.picture);
        return frameSpaceValue(&space);
    });

    b.def("metadata", 0, [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        if (!f.picture) throwState("VideoFrame: it is closed");
        return frameMetadataValue(f.metadata);
    });
    b.def("allocationSize", 0, [](Value t, std::span<const Value> a) {
        return ev::fromDouble(static_cast<double>(planCopy(self(t), argAt(a, 0), false).total));
    });
    b.def("copyTo", 1, [](Value t, std::span<const Value> a) {
        const ev::Persistent frame(t), to(argAt(a, 0)), options(argAt(a, 1));
        const ev::Persistent promise(ev::createPromise());
        // What is wrong is told by the promise.
        const ev::CallResult r = ev::catchThrow([&]() -> Value { return copyTo(self(frame.get()), to, options.get()); });
        if (r.thrown) ev::rejectPromise(promise.get(), r.value);
        else ev::resolvePromise(promise.get(), r.value);
        return promise.get();
    });
    b.def("clone", 0, [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        if (!f.picture) throwState("VideoFrame: it is closed");
        auto copy = copyVideoFrame(f);
        copy->drawn = f.drawn;
        return wrapVideoFrame(std::move(copy));
    });
    b.def("close", 0, [](Value t, std::span<const Value>) {
        if (HostVideoFrame* f = frameOf(t)) f->close();
        return ev::undefined();
    });
}

}  // namespace

HostVideoFrame::~HostVideoFrame() {
    if (counted) ev::adjustExternalMemory(-counted);
}

void HostVideoFrame::close() {
    if (counted) ev::adjustExternalMemory(-counted);
    counted = 0;
    picture.reset();
    drawn.reset();
    space.reset();
    metadata = {};
    x = y = width = height = displayWidth = displayHeight = rotation = 0;
    flip = false;
}

PictureRef HostVideoFrame::visible() const {
    if (!picture || whole()) return picture;
    return video::croppedPicture(*picture, x, y, width, height);
}

PictureRef HostVideoFrame::upright() const { return video::turnedPicture(visible(), rotation, flip); }

const gfx::ImageRef& HostVideoFrame::image() const {
    if (drawn || !picture) return drawn;
    const PictureRef p = upright();
    if (p->format == PictureFormat::I420) {
        drawn = gfx::Image::video(p->bytes.data(), p->width, p->height, p->colour, p);
    } else if (p->format == PictureFormat::RGBA) {
        drawn = gfx::Image::wrap(p->bytes.data(), p->width, p->height, false, p);
    } else {
        const std::vector<uint8_t> rgba = video::pictureRgba(*p);
        drawn = gfx::Image::copy(rgba.data(), p->width, p->height, static_cast<size_t>(p->width) * 4, false);
    }
    return drawn;
}

void installVideoFrameGlobal() { g_videoFrameClass.install("VideoFrame", 1, videoFrameCtor, decorate); }

const HostVideoFrame* hostVideoFrameOf(Value v) { return frameOf(v); }
HostVideoFrame* hostVideoFrameOfMut(Value v) { return frameOf(v); }

Value makeVideoFrame(PictureRef picture, int64_t timestamp, std::optional<int64_t> duration) {
    auto f = std::make_unique<HostVideoFrame>();
    f->width = f->displayWidth = picture ? picture->width : 0;
    f->height = f->displayHeight = picture ? picture->height : 0;
    f->picture = std::move(picture);
    f->timestamp = timestamp;
    f->duration = duration;
    return wrapVideoFrame(std::move(f));
}

std::unique_ptr<HostVideoFrame> copyVideoFrame(const HostVideoFrame& f) {
    auto copy = std::make_unique<HostVideoFrame>();
    copy->picture = f.picture;
    copy->timestamp = f.timestamp;
    copy->duration = f.duration;
    copy->x = f.x;
    copy->y = f.y;
    copy->width = f.width;
    copy->height = f.height;
    copy->displayWidth = f.displayWidth;
    copy->displayHeight = f.displayHeight;
    copy->rotation = f.rotation;
    copy->flip = f.flip;
    copy->space = f.space;
    copy->metadata = f.metadata;
    return copy;
}

Value wrapVideoFrame(std::unique_ptr<HostVideoFrame> f) {
    if (f->picture) {
        f->counted = static_cast<int64_t>(f->picture->bytes.size());
        ev::adjustExternalMemory(f->counted);
    }
    return g_videoFrameClass.createInstance(std::move(f));
}

}  // namespace bro::bronze_host
