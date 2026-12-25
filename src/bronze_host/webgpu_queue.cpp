// GPUQueue: submit, and the writes, which copy the script's bytes (and an
// image's, a canvas's or a video's pixels) before they return.

#include "bronze_host/webgpu_internal.h"

#include "bronze_host/host_element.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_image.h"
#include "bronze_host/host_offscreen_canvas.h"
#include "bronze_host/host_video_frame.h"

#include "canvas/canvas_scene.h"
#include "dom/element.h"
#include "embed/embed_typed_array.h"
#include "layout/el_video.h"
#include "webgl/webgl2_context.h"

#include <cstdlib>
#include <cstring>

namespace bro::bronze_host {

namespace {

/// An AllowSharedBufferSource's bytes, good until the next bronze allocation.
ev::BufferView bytesOf(Value v, const GpuPath& at) {
    if (const ev::BufferView view = ev::decodeBufferView(v)) return view;
    if (ev::isTypedArray(v) || ev::isArrayBuffer(v)) return {};   // empty, or detached
    // A DataView.
    if (ev::isObject(v)) {
        const Value offset = ev::getProperty(v, "byteOffset"), length = ev::getProperty(v, "byteLength");
        const Value buffer = ev::getProperty(v, "buffer");
        if (offset.isNumber() && length.isNumber() && ev::isArrayBuffer(buffer)) {
            const ev::ArrayBufferInfo info = ev::arrayBufferInfo(buffer);
            const double from = offset.asNumber(), bytes = length.asNumber();
            if (!info || from + bytes > static_cast<double>(info.byteLength)) return {};
            ev::BufferView view{};
            view.data = info.data + static_cast<size_t>(from);
            view.byteLength = static_cast<size_t>(bytes);
            view.bytesPerElement = 1;
            return view;
        }
    }
    gpuTypeError(at, "is not an ArrayBuffer or a view of one");
}

/// The pixels of a copyExternalImageToTexture source.
struct Pixels {
    const uint8_t* rgba = nullptr;   // good until the next bronze allocation
    uint32_t width = 0, height = 0;
    bool premultiplied = false;
    std::vector<uint8_t> own;        // what `rgba` points into, for some

    void set(const uint8_t* px, int w, int h, bool premul = false) {
        if (!px || w <= 0 || h <= 0) return;
        rgba = px;
        width = static_cast<uint32_t>(w);
        height = static_cast<uint32_t>(h);
        premultiplied = premul;
    }
    void take(std::vector<uint8_t> px, int w, int h, bool premul = false) {
        if (w <= 0 || h <= 0 || px.size() < static_cast<size_t>(w) * static_cast<size_t>(h) * 4) return;
        own = std::move(px);
        set(own.data(), w, h, premul);
    }
};

/// A picture turned clockwise by `degrees`.
void turn(Pixels& p, int degrees) {
    const int quarters = (degrees / 90) & 3;
    if (quarters == 0 || !p.rgba) return;
    const uint32_t w = p.width, h = p.height, outW = quarters == 2 ? w : h, outH = quarters == 2 ? h : w;
    std::vector<uint8_t> out(size_t{w} * h * 4);
    for (uint32_t y = 0; y < outH; ++y)
        for (uint32_t x = 0; x < outW; ++x) {
            const uint32_t sx = quarters == 1 ? y : quarters == 2 ? w - 1 - x : w - 1 - y;
            const uint32_t sy = quarters == 1 ? h - 1 - x : quarters == 2 ? h - 1 - y : x;
            std::memcpy(&out[(size_t{y} * outW + x) * 4], p.rgba + (size_t{sy} * w + sx) * 4, 4);
        }
    p.take(std::move(out), static_cast<int>(outW), static_cast<int>(outH), p.premultiplied);
}

int sizeAttribute(const dom::Element* el, const char* name, int otherwise) {
    const std::string& v = el->getAttribute(name);
    return v.empty() ? otherwise : std::atoi(v.c_str());
}

bool readElement(dom::Element* el, Pixels& out) {
    if (auto* gpu = static_cast<webgpu::GPUCanvasContext*>(el->webgpuContext())) {
        const int w = static_cast<int>(gpu->width()), h = static_cast<int>(gpu->height());
        std::vector<uint8_t> px;
        if (!gpu->readPixels(px)) px.assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
        out.take(std::move(px), w, h, true);
        return true;
    }
    if (auto* gl = static_cast<webgl::WebGL2RenderingContext*>(el->webglContext())) {
        std::vector<uint8_t> px;
        if (gl->readCanvasPixels(px)) out.take(std::move(px), gl->canvasWidth(), gl->canvasHeight());
        return true;
    }
    if (auto* scene = static_cast<canvas::CanvasScene*>(el->canvasScene())) {
        const int w = scene->width(), h = scene->height();
        if (w > 0 && h > 0) out.set(scene->snapshotPremulPixels(w, h), w, h, true);
        return true;
    }
    if (auto* video = el->videoControl()) {
        int w = 0, h = 0;
        const uint8_t* px = video->currentFrameRgba(&w, &h);
        out.set(px, w, h);
        turn(out, video->videoRotation());
        return true;
    }
    if (el->tagName() == "canvas" || el->tagName() == "CANVAS") {
        // No context yet: transparent black.
        const int w = sizeAttribute(el, "width", 300), h = sizeAttribute(el, "height", 150);
        if (w > 0 && h > 0)
            out.take(std::vector<uint8_t>(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0), w, h, true);
        return true;
    }
    return false;
}

/// Reads the pixels last of all: nothing of bronze's runs between this and their use.
void readSource(Value v, const GpuPath& at, Pixels& out) {
    if (const HostImageBitmap* bitmap = hostImageBitmapOf(v)) {
        out.set(bitmap->rgba(), bitmap->width, bitmap->height);
    } else if (const HostVideoFrame* frame = hostVideoFrameOf(v)) {
        if (const gfx::ImageRef& shown = frame->image(); shown && shown->pixels())
            out.set(shown->pixels(), static_cast<int>(shown->width()), static_cast<int>(shown->height()));
    } else if (const HostImage* image = hostImageOf(v)) {
        out.set(image->rgba(), image->width, image->height);
    } else if (const HostOffscreenCanvas* off = offscreenCanvasOf(v)) {
        if (canvas::CanvasScene* scene = offscreenSceneOf(v))
            out.set(scene->snapshotPremulPixels(off->width, off->height), off->width, off->height, true);
    } else if (dom::Element* el = hostElementOf(v)) {
        if (!readElement(el, out)) gpuTypeError(at, "is an element with no picture");
    } else {
        // An ImageData.
        if (!ev::isObject(v)) gpuTypeError(at, "is not an image, a canvas, a video or an ImageData");
        const GpuDict d(v, at);
        const uint32_t w = d.needU32("width"), h = d.needU32("height");
        const ev::TypedArrayInfo data = ev::typedArrayInfo(d.need("data"));
        if (!data || data.bytesPerElement != 1 || w > 65536 || h > 65536 || data.byteLength < uint64_t{w} * h * 4)
            gpuTypeError(at, "is not an ImageData of eight-bit RGBA");
        out.set(data.data, static_cast<int>(w), static_cast<int>(h));
    }
    if (!out.rgba) gpuDomError("InvalidStateError", at.text() + " has no pixels: it is closed, not loaded or empty");
}

}  // namespace

void GpuQueue::submit(Value commandBuffers) {
    const GpuPath call{"submit"};
    const GpuPath path{"commandBuffers", &call};
    const GpuList list(commandBuffers, path);
    std::vector<std::shared_ptr<webgpu::GPUCommandBuffer>> all;
    all.reserve(list.size());
    for (uint32_t i = 0; i < list.size(); ++i) all.push_back(gpuNeed<GpuCommandBuffer>(list[i], list.path(i)));
    core->submit(all);
}

Value GpuQueue::onSubmittedWorkDone() {
    return gpuPromise([&](const ev::Persistent& promise) {
        core->onSubmittedWorkDone([promise, asked = gpuPage()](webgpu::PromiseStatus) {
            if (asked == gpuPage()) ev::resolvePromise(promise.get(), ev::undefined());
        });
    });
}

void GpuQueue::writeBuffer(Value buffer, double bufferOffset, Value data, std::optional<double> dataOffset,
                           std::optional<double> size) {
    const GpuBuffer* to = gpuCell<GpuBuffer>(buffer);
    if (!to) ev::throwTypeError("writeBuffer: buffer is not a GPUBuffer");
    const uint64_t offset = gpuU64(bufferOffset, "writeBuffer", "bufferOffset");
    // In elements of a typed array, in bytes of anything else.
    const uint64_t from = gpuU64(dataOffset.value_or(0.0), "writeBuffer", "dataOffset");
    const std::optional<uint64_t> wanted = gpuU64(size, "writeBuffer", "size");

    static constexpr GpuPath kCall{"writeBuffer", nullptr, 0};
    static constexpr GpuPath kData{"data", &kCall, 0};
    const ev::BufferView view = bytesOf(data, kData);
    const uint64_t element = view.bytesPerElement ? view.bytesPerElement : 1;
    const uint64_t count = view.byteLength / element;
    if (from > count || (wanted && *wanted > count - from))
        gpuDomError("OperationError", "writeBuffer: " + std::to_string(wanted.value_or(0)) + " from " +
                                          std::to_string(from) + " is not within the data, which has " +
                                          std::to_string(count));
    std::string thrown;
    const uint8_t* bytes = view.data ? view.data + from * element : nullptr;
    if (!core->writeBuffer(to->core, offset, bytes, static_cast<size_t>(wanted.value_or(count - from) * element),
                           &thrown))
        gpuDomError("OperationError", thrown);
}

void GpuQueue::writeTexture(Value destination, Value data, Value dataLayout, Value size) {
    const GpuPath call{"writeTexture"};
    const webgpu::TexelCopyTextureInfo to = gpuTexelCopyTextureInfo(destination, {"destination", &call});
    const webgpu::TexelCopyBufferLayout layout = gpuTexelCopyBufferLayout(dataLayout, {"dataLayout", &call});
    const webgpu::Extent3D extent = gpuExtent(size, {"size", &call});
    const ev::BufferView view = bytesOf(data, {"data", &call});
    core->writeTexture(to, view.data, view.byteLength, layout, extent);
}

void GpuQueue::copyExternalImageToTexture(Value source, Value destination, Value copySize) {
    const GpuPath call{"copyExternalImageToTexture"};
    const GpuPath sourcePath{"source", &call}, destinationPath{"destination", &call};
    const GpuDict s(source, sourcePath), d(destination, destinationPath);

    webgpu::ExternalImageSource from;
    const Value picture = s.need("source");
    if (const Value o = s.get("origin"); !ev::isUndefined(o)) {
        const webgpu::Origin3D origin = gpuOrigin(o, s.path("origin"));
        from.originX = origin.x;
        from.originY = origin.y;
    }
    from.flipY = s.boolean("flipY");

    webgpu::ExternalImageDestination to;
    static_cast<webgpu::TexelCopyTextureInfo&>(to) = gpuTexelCopyTextureInfo(destination, destinationPath);
    to.colorSpace = d.enumeration("colorSpace", webgpu::PredefinedColorSpace::Srgb);
    to.premultipliedAlpha = d.boolean("premultipliedAlpha");
    const webgpu::Extent3D extent = gpuExtent(copySize, {"copySize", &call});

    Pixels pixels;
    readSource(picture, s.path("source"), pixels);
    from.rgba = pixels.rgba;
    from.width = pixels.width;
    from.height = pixels.height;
    from.stride = size_t{pixels.width} * 4;
    from.premultiplied = pixels.premultiplied;
    std::string thrown;
    if (!core->copyExternalImageToTexture(from, to, extent, &thrown)) gpuDomError("OperationError", thrown);
}

void gpuInstallQueue() {
    ev::bindClass<GpuQueue>()
        .nonConstructible()
        .prop<&GpuQueue::label, &GpuQueue::setLabel>("label")
        .method<&GpuQueue::submit>("submit")
        .method<&GpuQueue::onSubmittedWorkDone>("onSubmittedWorkDone")
        .method<&GpuQueue::writeBuffer>("writeBuffer")
        .method<&GpuQueue::writeTexture>("writeTexture")
        .method<&GpuQueue::copyExternalImageToTexture>("copyExternalImageToTexture")
        .install();
}

}  // namespace bro::bronze_host
