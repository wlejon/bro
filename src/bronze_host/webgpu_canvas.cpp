// canvas.getContext('webgpu'). The textures are the engine's
// (engine/gpu_canvases.h), which shows the finished one when it composites.

#include "bronze_host/webgpu_internal.h"

#include "bronze_host/host_js_modules.h"
#include "bronze_host/webgpu_bindings.h"

#include "dom/element.h"
#include "engine/engine.h"

#include <algorithm>

namespace bro::bronze_host {

namespace {

std::shared_ptr<webgpu::GPUCanvasContext> live(const GpuCanvasContext& cell) {
    std::shared_ptr<webgpu::GPUCanvasContext> context = cell.context.lock();
    if (!context) gpuDomError("InvalidStateError", "GPUCanvasContext: its canvas is gone");
    return context;
}

}  // namespace

void GpuCanvasContext::configure(Value v) {
    const std::shared_ptr<webgpu::GPUCanvasContext> to = live(*this);
    const GpuPath call{"configure"};
    const GpuDict d(v, call);
    webgpu::CanvasConfiguration c;
    const Value device = d.need("device");
    c.device = gpuDeviceOf(device, d.path("device"));
    c.format = d.needFormat("format");
    gpuAllow(*c.device, c.format, d.path("format"));
    c.usage = d.u32("usage", webgpu::TextureUsage::RenderAttachment);
    if (const Value formats = d.get("viewFormats"); !ev::isUndefined(formats)) {
        const GpuPath at = d.path("viewFormats");
        const GpuList list(formats, at);
        for (uint32_t i = 0; i < list.size(); ++i) c.viewFormats.push_back(gpuFormat(list[i], list.path(i)));
    }
    c.colorSpace = d.enumeration("colorSpace", webgpu::PredefinedColorSpace::Srgb);
    c.alphaMode = d.enumeration("alphaMode", webgpu::CanvasAlphaMode::Opaque);
    std::string mode = "standard";
    if (const Value t = d.get("toneMapping"); !ev::isUndefined(t)) {
        const GpuPath at = d.path("toneMapping");
        const GpuDict tone(t, at);
        if (const Value m = tone.get("mode"); !ev::isUndefined(m)) {
            mode = hostDomString(m);
            if (mode != "standard" && mode != "extended") gpuNotEnum(tone.path("mode"), mode, "GPUCanvasToneMappingMode");
        }
    }
    std::string thrown;
    if (!to->configure(c, &thrown)) ev::throwTypeError(thrown);

    texture.set(ev::undefined());
    current.reset();
    ObjectBuilder kept;
    kept.set("device", device);
    kept.set("format", ev::fromUtf8(webgpu::nameOf(c.format)));
    kept.set("usage", ev::fromDouble(c.usage));
    kept.set("viewFormats", hostArrayOf(c.viewFormats.size(), [&](size_t i) {
                 return ev::fromUtf8(webgpu::nameOf(c.viewFormats[i]));
             }));
    kept.set("colorSpace", ev::fromUtf8(webgpu::nameOf(c.colorSpace)));
    ObjectBuilder tone;
    tone.set("mode", ev::fromUtf8("standard"));   // the page is drawn in SDR
    kept.set("toneMapping", tone.get());
    kept.set("alphaMode", ev::fromUtf8(webgpu::nameOf(c.alphaMode)));
    configuration.set(kept.get());
}

void GpuCanvasContext::unconfigure() {
    if (const auto to = context.lock()) to->unconfigure();
    configuration.set(ev::undefined());
    texture.set(ev::undefined());
    current.reset();
}

Value GpuCanvasContext::getConfiguration() {
    const Value kept = configuration.get();
    return ev::isObject(kept) ? kept : ev::null();
}

Value GpuCanvasContext::getCurrentTexture() {
    const std::shared_ptr<webgpu::GPUCanvasContext> from = live(*this);
    std::shared_ptr<webgpu::GPUTexture> now = from->getCurrentTexture();
    if (!now) gpuDomError("InvalidStateError", "getCurrentTexture: the context is not configured");
    // The same one all frame, as the same object.
    if (current.lock() == now) return texture.get();
    // A frame is wanted that shows it, whatever else changes.
    if (engine::Engine* eng = hostEngine()) eng->requestPresent();
    current = now;
    texture.set(gpuWrap<GpuTexture>(std::move(now)));
    return texture.get();
}

Value makeWebGPUCanvasContext(const std::shared_ptr<webgpu::GPUCanvasContext>& context, Value canvas) {
    // The class is one of the module's, which nothing may have touched yet.
    ensureWebGPUGlobals();
    auto cell = std::make_unique<GpuCanvasContext>();
    cell->context = context;
    const Value out = gpuClass<GpuCanvasContext>().createInstance(std::move(cell), ev::Finalize::Deferred);
    ev::defineProperty(out, "canvas", canvas, ev::PropertyAttributes{false, true, false});
    return out;
}

bool readWebGPUCanvas(const dom::Element* el, std::vector<uint8_t>& rgba, int& width, int& height) {
    auto* context = static_cast<webgpu::GPUCanvasContext*>(el->webgpuContext());
    if (!context) return false;
    width = static_cast<int>(context->width());
    height = static_cast<int>(context->height());
    if (width <= 0 || height <= 0) return false;
    if (!context->readPixels(rgba)) {
        rgba.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 4, 0);
        return true;
    }
    for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
        const uint32_t a = rgba[i + 3];
        if (a == 0 || a == 255) continue;
        for (size_t c = 0; c < 3; ++c)
            rgba[i + c] = static_cast<uint8_t>(std::min<uint32_t>(255, (rgba[i + c] * 255u + a / 2) / a));
    }
    return true;
}

void gpuInstallCanvas() {
    ev::bindClass<GpuCanvasContext>()
        .nonConstructible()
        .method<&GpuCanvasContext::configure>("configure")
        .method<&GpuCanvasContext::unconfigure>("unconfigure")
        .method<&GpuCanvasContext::getConfiguration>("getConfiguration")
        .method<&GpuCanvasContext::getCurrentTexture>("getCurrentTexture")
        .install();
}

}  // namespace bro::bronze_host
