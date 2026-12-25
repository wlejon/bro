// VideoFrame, as WebCodecs has it: a picture in memory with a time, made from a
// canvas, an image, a video or bytes, and given by the decoders. The pixels are
// shared by its clones and by the encoders it is handed to, and never change.
// docs/webcodecs-api.js has the page.

#include "bronze_host/host_video_frame.h"

#include "bronze_host/host_builder.h"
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
#include "webgl/webgl2_context.h"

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

constexpr std::pair<const char*, PictureFormat> kFormats[] = {
    {"I420", PictureFormat::I420}, {"I420A", PictureFormat::I420A}, {"NV12", PictureFormat::NV12},
    {"RGBA", PictureFormat::RGBA}, {"RGBX", PictureFormat::RGBX},   {"BGRA", PictureFormat::BGRA},
    {"BGRX", PictureFormat::BGRX},
};

const char* formatName(PictureFormat f) {
    for (const auto& [name, format] : kFormats)
        if (format == f) return name;
    return "";
}

bool given(Value v) { return !ev::isUndefined(v) && !ev::isNull(v); }

std::optional<double> number(Value from, const char* key) {
    if (!ev::isObject(from)) return std::nullopt;
    const Value v = ev::getProperty(from, key);
    if (!given(v) || ev::isObject(v)) return std::nullopt;
    const double d = ev::toDouble(v);
    if (!std::isfinite(d)) ev::throwTypeError(std::string("VideoFrame: ") + key + " is not a number");
    return d;
}

std::string text(Value from, const char* key) {
    const Value v = ev::isObject(from) ? ev::getProperty(from, key) : ev::undefined();
    return given(v) && !ev::isObject(v) ? ev::toUtf8(v) : std::string();
}

Value member(Value from, const char* key) { return ev::isObject(from) ? ev::getProperty(from, key) : ev::undefined(); }

struct Rect {
    int x = 0, y = 0, width = 0, height = 0;
};

/// `v` as a DOMRectInit inside `picture`; its chroma whole.
Rect rectWithin(Value v, const Picture& picture, const char* what) {
    Rect r;
    r.x = satCast<int>(number(v, "x").value_or(0));
    r.y = satCast<int>(number(v, "y").value_or(0));
    r.width = satCast<int>(number(v, "width").value_or(0));
    r.height = satCast<int>(number(v, "height").value_or(0));
    if (r.x < 0 || r.y < 0 || r.width <= 0 || r.height <= 0 || r.width > picture.width - r.x ||
        r.height > picture.height - r.y)
        ev::throwTypeError(std::string("VideoFrame: ") + what + " is not inside the picture");
    if (!video::pictureIsRgb(picture.format) && ((r.x | r.y) & 1))
        ev::throwTypeError(std::string("VideoFrame: ") + what + " begins between two samples of colour");
    return r;
}

/// Part of a picture, in its own format.
PictureRef cropped(const Picture& p, const Rect& r) {
    auto out = std::make_shared<Picture>();
    out->format = p.format;
    out->colour = p.colour;
    out->width = r.width;
    out->height = r.height;
    out->bytes.resize(video::pictureBytes(p.format, r.width, r.height));
    PicturePlane from[4], to[4];
    const int n = video::picturePlanes(p.format, p.width, p.height, from);
    video::picturePlanes(p.format, r.width, r.height, to);
    for (int i = 0; i < n; ++i)
        for (int row = 0; row < to[i].rows; ++row)
            std::memcpy(out->bytes.data() + to[i].offset + static_cast<size_t>(row) * to[i].rowBytes,
                        p.bytes.data() + from[i].offset +
                            static_cast<size_t>((r.y >> from[i].downShift) + row) * from[i].rowBytes +
                            static_cast<size_t>(r.x >> from[i].acrossShift) * from[i].sampleBytes,
                        static_cast<size_t>(to[i].rowBytes));
    return out;
}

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
        return rgbaPicture(off->snapshotPixels(w, h), w, h);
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
        if (w <= 0 || h <= 0 || !gl->readCanvasPixels(px) || px.size() < static_cast<size_t>(w) * h * 4)
            throwState("VideoFrame: the canvas has no pixels");
        return rgbaPicture(px.data(), w, h);
    }
    if (el->webgpuContext()) {
        std::vector<uint8_t> px;
        int w = 0, h = 0;
        if (!readWebGPUCanvas(el, px, w, h)) throwState("VideoFrame: the canvas has no pixels");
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

util::YuvColour colourOf(Value space) {
    util::YuvColour c = video::encodedColour();
    if (!ev::isObject(space)) return c;
    const std::string matrix = text(space, "matrix"), primaries = text(space, "primaries"), transfer = text(space, "transfer");
    if (matrix == "smpte170m" || matrix == "bt470bg") c.matrix = util::YuvColour::Matrix::Bt601;
    if (matrix == "bt2020-ncl") c.matrix = util::YuvColour::Matrix::Bt2020;
    if (transfer == "pq") c.transfer = util::YuvColour::Transfer::Pq;
    if (transfer == "hlg") c.transfer = util::YuvColour::Transfer::Hlg;
    c.wide = primaries == "bt2020";
    c.full = ev::toBool(ev::getProperty(space, "fullRange"));
    return c;
}

struct PlaneLayout {
    size_t offset = 0, stride = 0;
};

/// The page's PlaneLayouts for `planes`, or, without any, one after another.
std::vector<PlaneLayout> layoutOf(Value v, const PicturePlane* planes, int n, size_t& total) {
    std::vector<PlaneLayout> out(static_cast<size_t>(n));
    const bool said = ev::isObject(v);
    if (said && satCast<int>(ev::toDouble(ev::getProperty(v, "length"))) != n)
        ev::throwTypeError("VideoFrame: the layout is not of " + std::to_string(n) + " planes");
    total = 0;
    size_t at = 0;
    for (int i = 0; i < n; ++i) {
        PlaneLayout& l = out[static_cast<size_t>(i)];
        l.offset = at;
        l.stride = static_cast<size_t>(planes[i].rowBytes);
        if (said) {
            const Value e = ev::getElement(v, static_cast<uint32_t>(i));
            const double offset = number(e, "offset").value_or(-1), stride = number(e, "stride").value_or(-1);
            if (offset < 0 || offset > 2147483647.0 || stride < static_cast<double>(planes[i].rowBytes) || stride > 2147483647.0)
                ev::throwTypeError("VideoFrame: the layout's plane " + std::to_string(i) + " cannot hold its rows");
            l.offset = static_cast<size_t>(offset);
            l.stride = static_cast<size_t>(stride);
        }
        const size_t end = l.offset + l.stride * static_cast<size_t>(planes[i].rows - 1) + static_cast<size_t>(planes[i].rowBytes);
        at += static_cast<size_t>(planes[i].rowBytes) * static_cast<size_t>(planes[i].rows);
        total = std::max(total, end);
    }
    return out;
}

struct Copy {
    PictureRef from;              // what is copied, as it goes out, whole
    PicturePlane planes[4];
    int count = 0;
    std::vector<PlaneLayout> layout;
    size_t total = 0;
};

Copy planCopy(const HostVideoFrame& f, Value options, bool pixels) {
    if (!f.picture) throwState("VideoFrame: it is closed");
    Copy c;
    Rect r{f.x, f.y, f.width, f.height};
    if (const Value rect = member(options, "rect"); given(rect)) r = rectWithin(rect, *f.picture, "rect");
    PictureFormat format = f.picture->format;
    if (const std::string wanted = text(options, "format"); !wanted.empty() && wanted != formatName(format)) {
        const auto* it = std::find_if(std::begin(kFormats), std::end(kFormats),
                                      [&](const auto& k) { return wanted == k.first; });
        if (it == std::end(kFormats) || !video::pictureIsRgb(it->second))
            ev::throwValue(hostMakeDomError("NotSupportedError", "VideoFrame: it is not copied as " + wanted));
        format = it->second;
    }
    c.count = video::picturePlanes(format, r.width, r.height, c.planes);
    c.layout = layoutOf(member(options, "layout"), c.planes, c.count, c.total);
    if (!pixels) return c;

    c.from = r.width == f.picture->width && r.height == f.picture->height ? f.picture : cropped(*f.picture, r);
    if (format != c.from->format) {
        auto as = std::make_shared<Picture>();
        as->format = format;
        as->width = r.width;
        as->height = r.height;
        as->bytes = video::pictureRgba(*c.from);
        if (format == PictureFormat::BGRA || format == PictureFormat::BGRX)
            for (size_t i = 0; i + 3 < as->bytes.size(); i += 4) std::swap(as->bytes[i], as->bytes[i + 2]);
        c.from = std::move(as);
    }
    return c;
}

HostVideoFrame* frameOf(Value v) { return static_cast<HostVideoFrame*>(g_videoFrameClass.unwrap(v)); }

const HostVideoFrame& self(Value v) {
    const HostVideoFrame* f = frameOf(v);
    if (!f) ev::throwTypeError("Illegal invocation");
    return *f;
}

Value wrap(std::unique_ptr<HostVideoFrame> f) {
    if (f->picture) {
        f->counted = static_cast<int64_t>(f->picture->bytes.size());
        ev::adjustExternalMemory(f->counted);
    }
    return g_videoFrameClass.createInstance(std::move(f));
}

PictureRef pictureOfBytes(Value source, Value init) {
    const std::string name = text(init, "format");
    const auto* format =
        std::find_if(std::begin(kFormats), std::end(kFormats), [&](const auto& k) { return name == k.first; });
    if (name.empty()) ev::throwTypeError("VideoFrame: bytes need a format");
    if (format == std::end(kFormats))
        ev::throwValue(hostMakeDomError("NotSupportedError", "VideoFrame: pictures are not held as " + name));
    const int w = satCast<int>(number(init, "codedWidth").value_or(0));
    const int h = satCast<int>(number(init, "codedHeight").value_or(0));
    if (w <= 0 || h <= 0 || !rgbaBufferFits(w, h))
        ev::throwTypeError("VideoFrame: codedWidth and codedHeight are not a picture's size");

    auto p = std::make_shared<Picture>();
    p->format = format->second;
    p->width = w;
    p->height = h;
    if (!video::pictureIsRgb(p->format)) p->colour = colourOf(member(init, "colorSpace"));
    p->bytes.resize(video::pictureBytes(p->format, w, h));
    PicturePlane planes[4];
    const int n = video::picturePlanes(p->format, w, h, planes);
    size_t total = 0;
    const std::vector<PlaneLayout> layout = layoutOf(member(init, "layout"), planes, n, total);

    // Nothing is allocated between the address and the copy.
    const uint8_t* data = nullptr;
    size_t size = 0, element = 0;
    if (!bufferBytes(source, &data, &size, &element) || size < total)
        ev::throwTypeError("VideoFrame: " + std::to_string(size) + " bytes, where the picture has " + std::to_string(total));
    for (int i = 0; i < n; ++i)
        for (int row = 0; row < planes[i].rows; ++row)
            std::memcpy(p->bytes.data() + planes[i].offset + static_cast<size_t>(row) * planes[i].rowBytes,
                        data + layout[static_cast<size_t>(i)].offset + static_cast<size_t>(row) * layout[static_cast<size_t>(i)].stride,
                        static_cast<size_t>(planes[i].rowBytes));
    return p;
}

Value videoFrameCtor(Value, std::span<const Value> a) {
    const Value source = argAt(a, 0), init = argAt(a, 1);
    if (!ev::isObject(source)) return ev::throwTypeError("VideoFrame: needs a canvas, an image, a video, a VideoFrame or bytes");
    auto f = std::make_unique<HostVideoFrame>();
    std::optional<double> timestamp = number(init, "timestamp");
    const std::optional<double> duration = number(init, "duration");
    if (duration) f->duration = satCast<int64_t>(*duration);

    const bool bytes = ev::typedArrayInfo(source) || ev::arrayBufferInfo(source);
    if (const HostVideoFrame* from = frameOf(source)) {
        if (!from->picture) throwState("VideoFrame: the VideoFrame is closed");
        f->picture = from->picture;
        f->x = from->x;
        f->y = from->y;
        f->width = from->width;
        f->height = from->height;
        f->displayWidth = from->displayWidth;
        f->displayHeight = from->displayHeight;
        if (!timestamp) timestamp = static_cast<double>(from->timestamp);
        if (!duration) f->duration = from->duration;
    } else {
        f->picture = bytes ? pictureOfBytes(source, init) : pictureOfSource(source);
        if (!f->picture) return ev::throwTypeError("VideoFrame: needs a canvas, an image, a video, a VideoFrame or bytes");
        f->width = f->displayWidth = f->picture->width;
        f->height = f->displayHeight = f->picture->height;
        if (!timestamp && !onWorkerThread())
            if (dom::Element* el = hostElementOf(source))
                if (auto* v = el->videoControl()) timestamp = v->currentTime() * 1e6;
        if (!timestamp) return ev::throwTypeError("VideoFrame: a timestamp is needed");
    }
    f->timestamp = satCast<int64_t>(*timestamp);

    if (const Value rect = member(init, "visibleRect"); given(rect)) {
        const Rect r = rectWithin(rect, *f->picture, "visibleRect");
        f->x = r.x;
        f->y = r.y;
        f->width = f->displayWidth = r.width;
        f->height = f->displayHeight = r.height;
    }
    const std::optional<double> dw = number(init, "displayWidth"), dh = number(init, "displayHeight");
    if (dw.has_value() != dh.has_value() || (dw && (*dw < 1 || *dh < 1)))
        return ev::throwTypeError("VideoFrame: displayWidth and displayHeight go together, and are not 0");
    if (dw) {
        f->displayWidth = satCast<int>(*dw);
        f->displayHeight = satCast<int>(*dh);
    }
    if (!bytes && text(init, "alpha") == "discard" && f->picture->format == PictureFormat::RGBA) {
        auto opaque = std::make_shared<Picture>(*f->picture);
        opaque->format = PictureFormat::RGBX;
        f->picture = std::move(opaque);
    }
    return wrap(std::move(f));
}

Value colourSpaceValue(const HostVideoFrame& f) {
    const char* primaries = "bt709";
    const char* transfer = "iec61966-2-1";
    const char* matrix = "rgb";
    bool full = true;
    if (f.picture && !video::pictureIsRgb(f.picture->format)) {
        using C = util::YuvColour;
        const C& c = f.picture->colour;
        matrix = c.matrix == C::Matrix::Bt601 ? "smpte170m" : c.matrix == C::Matrix::Bt2020 ? "bt2020-ncl" : "bt709";
        primaries = c.wide ? "bt2020" : c.matrix == C::Matrix::Bt601 ? "smpte170m" : "bt709";
        transfer = c.transfer == C::Transfer::Pq ? "pq" : c.transfer == C::Transfer::Hlg ? "hlg" : "bt709";
        full = c.full;
    }
    ObjectBuilder init;
    if (f.picture) {
        init.set("primaries", primaries);
        init.set("transfer", transfer);
        init.set("matrix", matrix);
        init.set("fullRange", full);
    }
    const ev::GlobalValue ctor = ev::globalValue("VideoColorSpace");
    if (!ctor.found || !ev::isFunction(ctor.value)) return init.get();
    const Value arg = init.get();
    const ev::CallResult made = ev::construct(ctor.value, std::span<const Value>(&arg, 1));
    return made.thrown ? init.get() : made.value;
}

void decorate(ObjectBuilder& b) {
    b.accessor("format", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        return f.picture ? ev::fromUtf8(formatName(f.picture->format)) : ev::null();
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
    b.accessor("displayWidth", [](Value t, std::span<const Value>) { return ev::fromDouble(self(t).displayWidth); });
    b.accessor("displayHeight", [](Value t, std::span<const Value>) { return ev::fromDouble(self(t).displayHeight); });
    b.accessor("timestamp", [](Value t, std::span<const Value>) {
        return ev::fromDouble(static_cast<double>(self(t).timestamp));
    });
    b.accessor("duration", [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        return f.duration ? ev::fromDouble(static_cast<double>(*f.duration)) : ev::null();
    });
    b.accessor("colorSpace", [](Value t, std::span<const Value>) { return colourSpaceValue(self(t)); });

    b.def("allocationSize", 0, [](Value t, std::span<const Value> a) {
        return ev::fromDouble(static_cast<double>(planCopy(self(t), argAt(a, 0), false).total));
    });
    b.def("copyTo", 1, [](Value t, std::span<const Value> a) {
        const ev::Persistent promise(ev::createPromise());
        const Value to = argAt(a, 0);
        const Copy c = planCopy(self(t), argAt(a, 1), true);
        uint8_t* data = nullptr;
        size_t size = 0;
        if (const auto view = ev::typedArrayInfo(to)) {
            data = view.data;
            size = view.byteLength;
        } else if (const auto buffer = ev::arrayBufferInfo(to)) {
            data = buffer.data;
            size = buffer.byteLength;
        }
        if (!data || size < c.total)
            return ev::throwTypeError("VideoFrame.copyTo: needs a buffer of " + std::to_string(c.total) + " bytes");
        for (int i = 0; i < c.count; ++i) {
            const PlaneLayout& l = c.layout[static_cast<size_t>(i)];
            for (int row = 0; row < c.planes[i].rows; ++row)
                std::memcpy(data + l.offset + static_cast<size_t>(row) * l.stride,
                            c.from->bytes.data() + c.planes[i].offset + static_cast<size_t>(row) * c.planes[i].rowBytes,
                            static_cast<size_t>(c.planes[i].rowBytes));
        }
        const Value layout = hostArrayOf(c.layout.size(), [&c](size_t i) {
            ObjectBuilder o;
            o.set("offset", ev::fromDouble(static_cast<double>(c.layout[i].offset)));
            o.set("stride", ev::fromDouble(static_cast<double>(c.layout[i].stride)));
            return o.get();
        });
        ev::resolvePromise(promise.get(), layout);
        return promise.get();
    });
    b.def("clone", 0, [](Value t, std::span<const Value>) {
        const HostVideoFrame& f = self(t);
        if (!f.picture) throwState("VideoFrame: it is closed");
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
        copy->drawn = f.drawn;
        return wrap(std::move(copy));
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
    x = y = width = height = displayWidth = displayHeight = 0;
}

PictureRef HostVideoFrame::visible() const {
    if (!picture || whole()) return picture;
    return cropped(*picture, {x, y, width, height});
}

const gfx::ImageRef& HostVideoFrame::image() const {
    if (drawn || !picture) return drawn;
    const PictureRef p = visible();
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

Value makeVideoFrame(PictureRef picture, int64_t timestamp, std::optional<int64_t> duration) {
    auto f = std::make_unique<HostVideoFrame>();
    f->width = f->displayWidth = picture ? picture->width : 0;
    f->height = f->displayHeight = picture ? picture->height : 0;
    f->picture = std::move(picture);
    f->timestamp = timestamp;
    f->duration = duration;
    return wrap(std::move(f));
}

}  // namespace bro::bronze_host
