#include "bronze_host/host_globals_internal.h"
#include "gfx/gpu.h"
#include "bronze_host/bitmap_shape.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_canvas_source.h"
#include "bronze_host/host_canvas_wide.h"
#include "bronze_host/host_class.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "bronze_host/host_values.h"
#include "bronze_host/host_video_frame.h"
#include "bronze_host/webgpu_bindings.h"
#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include "engine/engine.h"
#include "layout/el_video.h"
#include "render/image_store.h"
#include "video/picture_shape.h"
#include "webgl/webgl2_context.h"
#include "broimage/decode.h"
#include <api/api.h>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

namespace bro::bronze_host {

namespace {

static HostClass g_imageBitmapClass;
static HostClass g_imageDataClass;

static Value makeTypeError(const std::string& msg) {
    // The message string is made first: made after the constructor was read,
    // its allocation would leave `ctor` naming a pre-collection address.
    ev::Persistent msgVal(ev::fromUtf8(msg));
    Value ctor = ev::globalValue("TypeError").value;
    if (ev::isFunction(ctor)) {
        Value arg = msgVal.get();
        auto res = ev::construct(ctor, std::span<const Value>(&arg, 1));
        if (!res.thrown) return res.value;
    }
    return msgVal.get();
}

static void hostImageBitmapDtor(void* p) {
    delete static_cast<HostImageBitmap*>(p);
}

static Value makeBitmapValue(std::shared_ptr<const render::DecodedImage> px,
                             gfx::PreloadRef upload = nullptr, bool straight = false);

// The one place a bitmap is made. In the page realm a big bitmap starts its texture upload now —
// staging written and copy submitted on the uploader thread — so the frame
// that first draws it does not pay it (gfx::Gpu::preload). A worker's
// bitmaps do not: they are on their way to the page.
static bool wantsEagerUpload(const render::DecodedImage& px) {
    return int64_t(px.width) * px.height >= gfx::kWorthPreloading;
}

static Value makeBitmapValue(std::shared_ptr<const render::DecodedImage> px, gfx::PreloadRef upload, bool straight) {
    auto* bmp = new HostImageBitmap();
    bmp->straight = straight;
    if (px && !px->rgba.empty() && px->width > 0 && px->height > 0) {
        bmp->width = px->width;
        bmp->height = px->height;
        if (onHostImageMainThread() && wantsEagerUpload(*px)) {
            bmp->upload = upload ? std::move(upload) : gfx::Gpu::preload(render::pictureOf(px));
        }
        bmp->pixels = std::move(px);
        // A handle is a few words of heap over megabytes of pixels: counted,
        // so a page that drops its bitmaps without close() still collects
        // them (an image viewer stepping through photos held 40 GB without).
        const int64_t bytes = static_cast<int64_t>(bmp->pixels->rgba.size());
        bmp->externalBytes = bmp->upload ? 2 * bytes : bytes;
        ev::adjustExternalMemory(bmp->externalBytes);
    }
    return g_imageBitmapClass.make(bmp, hostImageBitmapDtor);
}

} // namespace

const uint8_t* HostImageBitmap::rgba() const {
    return !closed && pixels && !pixels->rgba.empty() ? pixels->rgba.data() : nullptr;
}

HostImageBitmap::~HostImageBitmap() {
    if (externalBytes) ev::adjustExternalMemory(-externalBytes);
}

void HostImageBitmap::detach() {
    if (externalBytes) ev::adjustExternalMemory(-externalBytes);
    externalBytes = 0;
    closed = true;
    width = 0;
    height = 0;
    // Let the pixels and the texture go now, not when the wrapper is
    // collected: a page that closes its bitmaps allocates too little JS to
    // bring a collection round for a long time (an image viewer: a full-size
    // picture held per picture shown). Pixels a clone still shares stay
    // with it.
    pixels.reset();
    upload.reset();
}

gfx::ImageRef HostImageBitmap::image(bool deep) const {
    if (!rgba()) return nullptr;
    return deep ? render::deepPictureOf(pixels) : render::pictureOf(pixels);
}

const HostImageBitmap* hostImageBitmapOf(Value v) {
    return static_cast<const HostImageBitmap*>(g_imageBitmapClass.unwrap(v));
}

HostImageBitmap* hostImageBitmapOfMut(Value v) {
    return static_cast<HostImageBitmap*>(g_imageBitmapClass.unwrap(v));
}

Value wrapHostImageBitmap(const uint8_t* rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0) return makeBitmapValue(nullptr);
    std::string err;
    return makeBitmapValue(shapeBitmap(rgba, w, h, {}, err));
}

Value wrapHostImageBitmap(std::shared_ptr<const render::DecodedImage> pixels,
                          gfx::PreloadRef upload, bool straight) {
    return makeBitmapValue(std::move(pixels), std::move(upload), straight);
}

gfx::PreloadRef startTransferUpload(const HostImageBitmap& bmp) {
    if (bmp.upload) return bmp.upload;
    if (onHostImageMainThread() || !bmp.pixels || !wantsEagerUpload(*bmp.pixels)) return nullptr;
    return gfx::Gpu::preload(render::pictureOf(bmp.pixels));
}

Value makeImageDataValue(int width, int height, Value dataArr, CanvasColorSpace space) {
    // `dataArr` is current only at entry, and building the object allocates.
    const bool halves = ev::typedArrayInfo(dataArr).elementKind == bronze::embed::elements::Float16;
    ev::Persistent data(dataArr);
    ObjectBuilder b;
    b.set("width", ev::fromDouble(width));
    b.set("height", ev::fromDouble(height));
    b.set("data", data.get());
    b.set("colorSpace", ev::fromUtf8(colorSpaceName(space)));
    b.set("pixelFormat", ev::fromUtf8(halves ? "rgba-float16" : "rgba-unorm8"));
    ev::Persistent proto(g_imageDataClass.prototype());
    if (!ev::isUndefined(proto.get())) {
        ev::GlobalValue objCtor = ev::globalValue("Object");
        if (objCtor.found) {
            Value setProto = ev::getProperty(objCtor.value, "setPrototypeOf");
            if (ev::isFunction(setProto)) {
                const Value args[2] = { b.get(), proto.get() };
                ev::call(setProto, ev::undefined(), std::span<const Value>(args, 2));
            }
        }
    }
    return b.get();
}

Value makeImageDataValue(int width, int height, const uint8_t* pixels, CanvasColorSpace space) {
    // Every caller has bounded width*height*4 to one buffer (rgbaBufferFits);
    // an engine-sized source (a frame capture) stays far below it.
    size_t sz = static_cast<size_t>(width) * height * 4;
    Value dataArr = ev::createTypedArray(bronze::embed::elements::Uint8Clamped, static_cast<uint32_t>(sz));
    if (pixels && sz > 0) {
        ev::fillTypedArray(dataArr, std::span<const uint8_t>(pixels, sz));
    }
    return makeImageDataValue(width, height, dataArr, space);
}

static Value js_imageData_ctor(Value, std::span<const Value> a) {
    if (a.empty()) return ev::throwTypeError("ImageData requires arguments");

    auto info0 = ev::typedArrayInfo(a[0]);
    bool dataFirst = info0.data != nullptr;
    int width = 0, height = 0;
    // The settings come last. (Read before an array is made: a getter of
    // theirs may collect.)
    const size_t settingsAt = dataFirst ? 3 : 2;
    const CanvasColorSpace space =
        a.size() > settingsAt ? readColorSpace(a[settingsAt], CanvasColorSpace::Srgb) : CanvasColorSpace::Srgb;
    const bool float16 = a.size() > settingsAt && readFloat16(a[settingsAt]);
    if (dataFirst) info0 = ev::typedArrayInfo(a[0]);
    Value dataArr = ev::undefined();

    if (dataFirst) {
        if ((info0.elementKind == bronze::embed::elements::Float16) != float16)
            return ev::throwValue(hostMakeDomError("InvalidStateError", "ImageData: the array is not one of its pixelFormat"));
        if (a.size() < 2) return ev::throwTypeError("ImageData(data, width[, height]) requires a width");
        int32_t w = satCast<int32_t>(ev::toDouble(a[1]));
        if (w <= 0) return ev::throwRangeError("ImageData width must be positive");
        const size_t texel = float16 ? 8 : 4;
        if (info0.byteLength % texel != 0) return ev::throwRangeError("ImageData data length must be a multiple of 4");
        size_t pixelCount = info0.byteLength / texel;
        if (pixelCount % static_cast<size_t>(w) != 0)
            return ev::throwRangeError("ImageData data length is not a multiple of 4*width");
        int h = static_cast<int>(pixelCount / static_cast<size_t>(w));
        if (a.size() >= 3 && !ev::isUndefined(a[2]) && !ev::isObject(a[2])) {
            int32_t hh = satCast<int32_t>(ev::toDouble(a[2]));
            if (hh > 0) {
                if (static_cast<size_t>(w) * hh * texel != info0.byteLength)
                    return ev::throwRangeError("ImageData data length does not match width*height*4");
                h = hh;
            }
        }
        width = w; height = h;
        dataArr = a[0];
    } else {
        int32_t w = satCast<int32_t>(ev::toDouble(a[0]));
        int32_t h = a.size() >= 2 ? satCast<int32_t>(ev::toDouble(a[1])) : 0;
        if (w <= 0 || h <= 0)
            return ev::throwRangeError("ImageData(width, height) requires positive dimensions");
        // Checked before the allocation, in 64 bits: width*height*4 past one
        // buffer's cap would otherwise wrap in the uint32 length below and
        // hand back an ImageData whose data is shorter than it says.
        if (!rgbaBufferFits(w, h))
            return ev::throwRangeError("ImageData(width, height): " + std::to_string(w) + "x" +
                                       std::to_string(h) + " is larger than one ImageData can hold");
        width = w; height = h;
        size_t sz = static_cast<size_t>(w) * h * 4;
        dataArr = ev::createTypedArray(float16 ? bronze::embed::elements::Float16 : bronze::embed::elements::Uint8Clamped,
                                       static_cast<uint32_t>(sz));
    }

    return makeImageDataValue(width, height, dataArr, space);
}

// createImageBitmap(<canvas>): a copy of the canvas's bitmap as displayed now,
// at the bitmap's own size. For a 2D or bitmaprenderer canvas that is the
// scene's surface size — which for a bitmaprenderer canvas is the size of the
// ImageBitmap last transferred in, not the width/height attributes; a WebGL
// canvas reads back its drawing buffer; a canvas with no context yet has a
// transparent-black bitmap of its attribute size (300x150 by default), and
// asking for it must not create a context.
static bool canvasBitmapPixels(dom::Element* el, std::vector<uint8_t>& out, int& w, int& h, std::string& err) {
    auto empty = [&]() {
        err = "createImageBitmap: the canvas has a zero width or height";
        return false;
    };
    if (el->sceneGraph()) {
        if (readSceneCanvas(el, out, w, h)) return true;
        err = "createImageBitmap: the scene has no picture";
        return false;
    }
    // (A WebGL or WebGPU canvas may have a 2D scene over it.)
    if (auto* scene = isGpuCanvas(el) ? nullptr : static_cast<canvas::CanvasScene*>(el->canvasScene())) {
        w = scene->width();
        h = scene->height();
        if (w <= 0 || h <= 0) return empty();
        const uint8_t* px = scene->snapshotPixels(w, h);
        if (!px) { err = "Canvas snapshot failed"; return false; }
        out.assign(px, px + static_cast<size_t>(w) * h * 4);
        return true;
    }
    if (auto* gl = static_cast<webgl::WebGL2RenderingContext*>(el->webglContext())) {
        w = gl->canvasWidth();
        h = gl->canvasHeight();
        if (w <= 0 || h <= 0) return empty();
        if (!gl->readCanvasStraight(out) || out.size() < static_cast<size_t>(w) * h * 4) {
            err = "Canvas snapshot failed";
            return false;
        }
        return true;
    }
    if (el->webgpuContext()) return readWebGPUCanvas(el, out, w, h) || empty();
    auto attr = [el](const char* name, int fallback) {
        const std::string& v = el->getAttribute(name);
        return v.empty() ? fallback : std::atoi(v.c_str());
    };
    w = attr("width", 300);
    h = attr("height", 150);
    if (w <= 0 || h <= 0) return empty();
    if (!rgbaBufferFits(w, h)) {
        err = "createImageBitmap: the canvas is too large";
        return false;
    }
    out.assign(static_cast<size_t>(w) * h * 4, 0);
    return true;
}

// Whether a bitmap made this way has the source's pixels, each in its place.
static bool sameAsSource(const BitmapShape& s) { return !s.crop && !s.flipY && !s.width && !s.height; }

static Value js_createImageBitmap(Value, std::span<const Value> a) {
    // The promise is rooted for the whole call: nearly everything below
    // allocates, the error objects included. The source is read through a[0],
    // a rooted argument slot, never through a copy.
    ev::Persistent promise(ev::createPromise());
    // A source of the wrong kind is a TypeError, one that has nothing to give
    // an InvalidStateError.
    auto reject = [&promise](const std::string& msg) {
        ev::Persistent err(makeTypeError(msg));
        ev::rejectPromise(promise.get(), err.get());
        return promise.get();
    };
    auto unusable = [&promise](const std::string& msg) {
        ev::Persistent err(hostMakeDomError("InvalidStateError", msg));
        ev::rejectPromise(promise.get(), err.get());
        return promise.get();
    };
    if (a.empty() || ev::isNull(a[0]) || ev::isUndefined(a[0])) {
        return reject("createImageBitmap requires a source");
    }
    BitmapShape shape;
    const ev::CallResult read = ev::catchThrow([&]() -> Value {
        shape = readBitmapShape(a);
        return ev::undefined();
    });
    if (read.thrown) {
        ev::rejectPromise(promise.get(), read.value);
        return promise.get();
    }

    std::string err;
    std::shared_ptr<const render::DecodedImage> result;

    if (auto* bmp = hostImageBitmapOfMut(a[0])) {
        if (bmp->closed || !bmp->rgba()) return unusable("createImageBitmap: the ImageBitmap is closed");
        // As it is, the new bitmap shares the source's pixels.
        result = shapeBitmap(bmp->rgba(), bmp->width, bmp->height, shape, err, bmp->pixels);
    } else if (const HostVideoFrame* frame = hostVideoFrameOf(a[0])) {
        const gfx::ImageRef& shown = frame->image();
        if (!shown) return unusable("createImageBitmap: the VideoFrame is closed");
        // The four numbers are of the size it says it has.
        BitmapShape said;
        said.width = frame->displayWidth;
        said.height = frame->displayHeight;
        if ((said.width > 0 && said.width != shown->width()) || (said.height > 0 && said.height != shown->height())) {
            const auto scaled = shapeBitmap(shown->pixels(), shown->width(), shown->height(), said, err);
            if (scaled) result = shapeBitmap(scaled->rgba.data(), scaled->width, scaled->height, shape, err, scaled);
        } else {
            result = shapeBitmap(shown->pixels(), shown->width(), shown->height(), shape, err);
        }
    } else if (const HostImage* img = hostImageOf(a[0])) {
        if (!img->complete || !img->ok || !img->rgba()) return unusable("createImageBitmap: the image has no pixels");
        if (const auto stored = shape.upright ? nullptr : asStored(img->pixels))
            result = shapeBitmap(stored->rgba.data(), stored->width, stored->height, shape, err, stored);
        else
            result = shapeBitmap(img->rgba(), img->width, img->height, shape, err, img->pixels);
    } else if (const HostOffscreenCanvas* oc = offscreenCanvasOf(a[0])) {
        const int w = oc->width, h = oc->height;
        if (oc->detached || !rgbaBufferFits(w, h)) return unusable("createImageBitmap: the OffscreenCanvas has no bitmap");
        canvas::CanvasScene* off = offscreenSceneOf(a[0]);
        result = shapeBitmap(off ? off->snapshotPixels(w, h) : nullptr, w, h, shape, err);
        if (oc->has2d && sameAsSource(shape)) result = withDeep(std::move(result), deepSnapshot(off));
    } else if (dom::Element* el = hostElementOf(a[0])) {
        if (el->tagName() == "canvas" || el->tagName() == "CANVAS") {
            std::vector<uint8_t> px;
            int w = 0, h = 0;
            if (canvasBitmapPixels(el, px, w, h, err)) result = shapeBitmap(px.data(), w, h, shape, err);
            if (sameAsSource(shape) && !el->sceneGraph() && !isGpuCanvas(el))
                result = withDeep(std::move(result), deepSnapshot(static_cast<canvas::CanvasScene*>(el->canvasScene())));
        } else if (el->tagName() == "video" || el->tagName() == "VIDEO") {
            auto* video = el->videoControl();
            int w = 0, h = 0;
            const uint8_t* px = video ? video->currentFrameRgba(&w, &h) : nullptr;
            if (!px || w <= 0 || h <= 0) return unusable("createImageBitmap: the video has no picture yet");
            const int turned = video->live() ? 0 : video->videoRotation();
            if (turned) {
                const std::vector<uint8_t> upright =
                    video::turnedRgba({px, px + static_cast<size_t>(w) * h * 4}, w, h, turned, false);
                if (turned % 180) std::swap(w, h);
                result = shapeBitmap(upright.data(), w, h, shape, err);
            } else {
                result = shapeBitmap(px, w, h, shape, err);
            }
        } else if (const auto& req = el->imageRequest(); req && el->tagName() == "image") {   // SVG's
            const auto picture = req->ready() ? req->image() : nullptr;
            if (!picture) return unusable("createImageBitmap: the image has no pixels");
            result = shapeBitmap(picture->rgba.data(), picture->width, picture->height, shape, err, picture);
        } else {
            return reject("createImageBitmap: the element has no picture");
        }
    } else {
        const uint8_t* bytes = nullptr;
        size_t len = 0;
        if (brokit::api::blobBytes(a[0], &bytes, &len)) {
            if (!bytes || len == 0) return unusable("createImageBitmap: the Blob is empty");
            // The same ladder an <img> src goes through (render/image_store):
            // bitmap codecs, WebP, then SVG — a fetched .webp or .svg blob
            // is as much an image here as a PNG one. EXIF orientation applies
            // unless the options say imageOrientation: 'none'.
            // The decode and the crop run on a decoder thread; the page thread
            // only copies the bytes (the Blob may be collected before the
            // decode runs) and settles the promise. Uncropped, the decoded
            // buffer itself becomes the bitmap's pixels.
            struct Result {
                std::shared_ptr<const render::DecodedImage> pixels;
                std::string err;
            };
            auto shared = std::make_shared<Result>();
            auto work = [data = std::vector<uint8_t>(bytes, bytes + len), shape, shared](render::DecodedImage& out, std::string& werr) -> bool {
                auto img = std::make_shared<render::DecodedImage>();
                std::string decErr;
                if (!render::decodeImageData(data.data(), data.size(), shape.upright, *img, decErr) ||
                    img->rgba.empty()) {
                    werr = "Blob image decode failed: " +
                           (decErr.empty() ? std::string("SVG markup did not rasterize (no intrinsic size?)") : decErr);
                    shared->err = werr;
                    return false;
                }
                img->isSvg = false;
                img->svgMarkup.clear();
                std::string cropErr;
                shared->pixels = shapeBitmap(img->rgba.data(), img->width, img->height, shape, cropErr, img);
                if (!shared->pixels) {
                    werr = cropErr.empty() ? std::string("createImageBitmap failed") : cropErr;
                    shared->err = werr;
                    return false;
                }
                out.width = shared->pixels->width;
                out.height = shared->pixels->height;
                return true;
            };
            if (!onHostImageMainThread()) {
                // A worker realm is already off the page thread: decode here.
                render::DecodedImage unused;
                std::string werr;
                if (work(unused, werr)) {
                    result = std::move(shared->pixels);
                } else {
                    err = werr;
                }
            } else {
                auto req = render::ImageStore::instance().submit(std::move(work));
                auto held = std::make_shared<ev::Persistent>(promise.get());
                whenHostDecodeSettles(req, [held, shared, straight = shape.straight]() {
                    if (shared->pixels) {
                        ev::Persistent bmpVal(makeBitmapValue(std::move(shared->pixels), nullptr, straight));
                        ev::resolvePromise(held->get(), bmpVal.get());
                    } else {
                        ev::Persistent errVal(hostMakeDomError("InvalidStateError",
                            shared->err.empty() ? std::string("createImageBitmap failed") : shared->err));
                        ev::rejectPromise(held->get(), errVal.get());
                    }
                });
                return promise.get();
            }
        } else if (ev::isObject(a[0])) {
            // Each read reduced to a number before the next getProperty
            // (which may allocate) runs; the data pointer is consumed by
            // shapeBitmap before anything else can.
            int w = satCast<int>(ev::toDouble(ev::getProperty(a[0], "width")));
            int h = satCast<int>(ev::toDouble(ev::getProperty(a[0], "height")));
            CanvasColorSpace space = CanvasColorSpace::Srgb;
            const ev::CallResult named = ev::catchThrow([&]() -> Value {
                space = readColorSpace(a[0], space);
                return ev::undefined();
            });
            if (named.thrown) {
                ev::rejectPromise(promise.get(), named.value);
                return promise.get();
            }
            Value dV = ev::getProperty(a[0], "data");
            auto info = ev::typedArrayInfo(dV);
            const bool halves = info.elementKind == bronze::embed::elements::Float16;
            if (info.data && w > 0 && h > 0 && rgbaBufferFits(w, h) &&
                info.byteLength >= static_cast<size_t>(w) * h * (halves ? 8 : 4)) {
                if (std::vector<float> all; (halves || space != CanvasColorSpace::Srgb) && imageDataFloats(dV, w, h, all)) {
                    // As bytes of sRGB, and as it is.
                    const size_t pixels = static_cast<size_t>(w) * static_cast<size_t>(h);
                    auto own = std::make_shared_for_overwrite<uint16_t[]>(pixels * 4);
                    uint16_t* const to = own.get();
                    gfx::writeMultiplied(all.data(), spaceOf(space), to, {spaceOf(space), true}, pixels);
                    const gfx::ImageRef deep = gfx::Image::wide(to, w, h, spaceOf(space), std::move(own));
                    std::vector<uint8_t> bytes(pixels * 4);
                    if (halves) {
                        gfx::writeMultiplied(all.data(), spaceOf(space), bytes.data(), {}, pixels);
                        gfx::unpremultiply(bytes.data(), bytes.data(), pixels);
                    } else {
                        std::memcpy(bytes.data(), info.data, bytes.size());
                        convertToSrgb(bytes.data(), pixels, space);
                    }
                    result = shapeBitmap(bytes.data(), w, h, shape, err);
                    if (sameAsSource(shape)) result = withDeep(std::move(result), deep);
                } else if (space == CanvasColorSpace::Srgb) {
                    result = shapeBitmap(info.data, w, h, shape, err);
                } else {
                    return reject("createImageBitmap: the source is no image");
                }
            } else {
                return reject("createImageBitmap: the source is no image");
            }
        } else {
            return reject("createImageBitmap: the source is no image");
        }
    }
    if (!result) return unusable(err.empty() ? "createImageBitmap failed" : err);

    // By way of a promise that is kept already, so that this one is after the
    // caller's own turn, as a browser's.
    ev::Persistent bmpVal(makeBitmapValue(std::move(result), nullptr, shape.straight));
    ev::Persistent kept(ev::createPromise());
    ev::resolvePromise(kept.get(), bmpVal.get());
    ev::resolvePromise(promise.get(), kept.get());
    return promise.get();
}

void installImageBitmapGlobals() {
    g_imageBitmapClass.install("ImageBitmap", 0,
        [](Value, std::span<const Value>) -> Value {
            return ev::throwTypeError("Illegal constructor: use createImageBitmap()");
        },
        [](ObjectBuilder& proto) {
            proto.accessor("width",
                [](Value thisVal, std::span<const Value>) -> Value {
                    auto* bmp = hostImageBitmapOfMut(thisVal);
                    return ev::fromDouble((bmp && !bmp->closed) ? bmp->width : 0);
                }, nullptr);
            proto.accessor("height",
                [](Value thisVal, std::span<const Value>) -> Value {
                    auto* bmp = hostImageBitmapOfMut(thisVal);
                    return ev::fromDouble((bmp && !bmp->closed) ? bmp->height : 0);
                }, nullptr);
            proto.def("close", 0, [](Value thisVal, std::span<const Value>) -> Value {
                // Frees the pixels (and the texture) now, not when the
                // wrapper is collected (HostImageBitmap::detach).
                if (auto* bmp = hostImageBitmapOfMut(thisVal)) bmp->detach();
                return ev::undefined();
            });
        });

    g_imageDataClass.install("ImageData", 2, js_imageData_ctor, [](ObjectBuilder&) {});

    ev::setGlobalFunction("createImageBitmap", 1, js_createImageBitmap);
}

void registerImageClones() {
    const ev::Persistent registry(ev::globalValue("__brokitPlatformObjects").value);
    if (!ev::isObject(registry.get())) return;
    const ev::Persistent add(ev::getProperty(registry.get(), "register"));
    if (!ev::isFunction(add.get())) return;

    ObjectBuilder bitmap;
    bitmap.set("name", "ImageBitmap");
    bitmap.def("is", 1, [](Value, std::span<const Value> a) { return ev::fromBool(hostImageBitmapOf(argAt(a, 0)) != nullptr); });
    bitmap.def("clone", 1, [](Value, std::span<const Value> a) -> Value {
        const HostImageBitmap* bmp = hostImageBitmapOf(argAt(a, 0));
        if (!bmp || bmp->closed) ev::throwValue(hostMakeDomError("DataCloneError", "structuredClone: the ImageBitmap is closed"));
        return makeBitmapValue(bmp->pixels, bmp->upload, bmp->straight);
    });
    Value kind = bitmap.get();
    ev::call(add.get(), registry.get(), std::span<const Value>(&kind, 1));

    ObjectBuilder data;
    data.set("name", "ImageData");
    data.def("is", 1, [](Value, std::span<const Value> a) -> Value {
        const ev::Persistent value(argAt(a, 0));
        const ev::Persistent proto(g_imageDataClass.prototype());
        for (Value p = ev::getPrototype(value.get()); ev::isObject(p); p = ev::getPrototype(p))
            if (ev::toBits(p) == ev::toBits(proto.get())) return ev::fromBool(true);
        return ev::fromBool(false);
    });
    data.def("clone", 1, [](Value, std::span<const Value> a) -> Value {
        const ev::Persistent source(argAt(a, 0));
        const CanvasColorSpace space = readColorSpace(source.get(), CanvasColorSpace::Srgb);
        const int width = satCast<int>(ev::toDouble(ev::getProperty(source.get(), "width")));
        const int height = satCast<int>(ev::toDouble(ev::getProperty(source.get(), "height")));
        const ev::Persistent pixels(ev::getProperty(source.get(), "data"));
        const auto info = ev::typedArrayInfo(pixels.get());
        const bool halves = info.elementKind == bronze::embed::elements::Float16;
        const size_t count = width > 0 && height > 0 ? static_cast<size_t>(width) * static_cast<size_t>(height) * 4 : 0;
        if (!info.data || !count || info.byteLength != count * (halves ? 2 : 1))
            ev::throwValue(hostMakeDomError("DataCloneError", "structuredClone: the ImageData has no pixels"));
        const std::vector<uint8_t> copy(info.data, info.data + info.byteLength);
        if (!halves) return makeImageDataValue(width, height, copy.data(), space);
        const Value data = ev::createTypedArray(bronze::embed::elements::Float16, static_cast<uint32_t>(count));
        ev::fillTypedArray(data, std::span<const uint8_t>(copy));
        return makeImageDataValue(width, height, data, space);
    });
    kind = data.get();
    ev::call(add.get(), registry.get(), std::span<const Value>(&kind, 1));
}

} // namespace bro::bronze_host
