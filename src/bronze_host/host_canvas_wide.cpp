#include "bronze_host/host_canvas_wide.h"

#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_values.h"
#include "canvas/canvas_scene.h"
#include "gfx/png_deep.h"
#include "render/image_store.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>
#include <utility>

namespace bro::bronze_host {

Value makeImageDataOf(int width, int height, const float* rgba, CanvasColorSpace space, bool float16) {
    // Every caller has bounded width*height*4 to one buffer (rgbaBufferFits).
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
    if (!float16) {
        std::vector<uint8_t> bytes(rgba ? count : 0);
        for (size_t k = 0; k < bytes.size(); ++k)
            bytes[k] = static_cast<uint8_t>((rgba[k] > 0 ? std::min(rgba[k], 1.0f) : 0.0f) * 255 + 0.5f);
        return makeImageDataValue(width, height, rgba ? bytes.data() : nullptr, space);
    }
    std::vector<uint16_t> halves(rgba ? count : 0);
    if (rgba) gfx::toHalves(rgba, halves.data(), count / 4);
    const Value data = ev::createTypedArray(bronze::embed::elements::Float16, static_cast<uint32_t>(count));
    if (rgba) ev::fillTypedArray(data, {reinterpret_cast<const uint8_t*>(halves.data()), count * 2});
    return makeImageDataValue(width, height, data, space);
}

bool imageDataFloats(Value data, int width, int height, std::vector<float>& rgba) {
    const auto info = ev::typedArrayInfo(data);
    if (!info || width <= 0 || height <= 0) return false;
    const uint64_t count = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4;
    if (info.elementCount < count) return false;
    const auto n = static_cast<size_t>(count);
    if (info.elementKind == bronze::embed::elements::Float16) {
        rgba.resize(n);
        for (size_t k = 0; k < n; ++k) {
            uint16_t half;
            std::memcpy(&half, info.data + k * 2, 2);
            rgba[k] = gfx::fromHalf(half);
        }
        return true;
    }
    if (info.bytesPerElement != 1) return false;
    rgba.resize(n);
    for (size_t k = 0; k < n; ++k) rgba[k] = static_cast<float>(info.data[k]) / 255.0f;
    return true;
}

bool encodeCanvasPng(canvas::CanvasScene& scene, std::vector<uint8_t>& bytes) {
    const int w = scene.width(), h = scene.height();
    const gfx::PixelFormat format = scene.format();
    const std::vector<float> px = scene.getPixels(0, 0, w, h, format.space);
    bytes.clear();
    if (px.empty()) return false;
    gfx::PngKind kind;
    kind.space = format.space;
    kind.deep = format.wide;
    if (format.wide && scene.extendedRange())
        for (size_t k = 0; k < px.size() && !kind.bright; ++k) kind.bright = k % 4 != 3 && px[k] > 1.0f;
    bytes = gfx::encodePng(px.data(), w, h, kind);
    return !bytes.empty();
}

bool wantsCanvasPng(const canvas::CanvasScene* scene, const std::string& type) {
    return scene && !scene->format().plain() && type != "image/jpeg" && type != "image/jpg" && type != "image/webp" &&
           type != "image/avif";
}

std::shared_ptr<const render::DecodedImage> withDeep(std::shared_ptr<const render::DecodedImage> px, gfx::ImageRef deep) {
    if (!px || !deep || deep->width() != px->width || deep->height() != px->height) return px;
    auto own = std::make_shared<render::DecodedImage>(*px);
    own->id = gfx::Image::newId();
    own->deep = std::make_shared<render::DeepPicture>(std::move(deep));
    return own;
}

gfx::ImageRef deepSnapshot(canvas::CanvasScene* scene) {
    return scene && !scene->format().plain() ? scene->snapshotImage() : nullptr;
}

}  // namespace bro::bronze_host
