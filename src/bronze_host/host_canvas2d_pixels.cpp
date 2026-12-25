#include "bronze_host/host_canvas2d_pixels.h"

#include "bronze_host/host_canvas_wide.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_values.h"
#include "canvas/canvas_scene.h"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace bro::bronze_host {

namespace {

int intArg(std::span<const Value> a, size_t i, int missing) {
    return i < a.size() && !ev::isUndefined(a[i]) && !ev::isObject(a[i]) ? satCast<int>(ev::toDouble(a[i])) : missing;
}

Value tooLarge(const char* what, int w, int h) {
    return ev::throwRangeError(std::string(what) + ": " + std::to_string(w) + "x" + std::to_string(h) +
                               " is larger than one ImageData can hold");
}

Value getImageData(Value self, std::span<const Value> a) {
    auto* cell = unwrapCanvas2D(self);
    if (!cell) return ev::throwTypeError("Illegal invocation");
    int x = intArg(a, 0, 0);
    int y = intArg(a, 1, 0);
    int w = intArg(a, 2, 1);
    int h = intArg(a, 3, 1);
    const CanvasColorSpace space = a.size() > 4 ? readColorSpace(a[4], cell->settings.colorSpace) : cell->settings.colorSpace;
    const bool float16 = a.size() > 4 && readFloat16(a[4]);
    if (w == 0 || h == 0) {
        return ev::throwValue(hostMakeDomError("IndexSizeError", "getImageData: the source width or height is 0"));
    }
    if (w < 0) { x = satCast<int>(static_cast<double>(x) + w); w = satCast<int>(-static_cast<double>(w)); }
    if (h < 0) { y = satCast<int>(static_cast<double>(y) + h); h = satCast<int>(-static_cast<double>(h)); }
    if (!rgbaBufferFits(w, h)) return tooLarge("getImageData", w, h);
    auto* cs = cell->scene();
    if (float16 || (cs && !cs->format().plain())) {
        std::vector<float> all;
        if (cs) all = cs->getPixels(x, y, w, h, spaceOf(space));
        return makeImageDataOf(w, h, all.empty() ? nullptr : all.data(), space, float16);
    }
    std::vector<uint8_t> pixels;
    if (cs) pixels = cs->getImageData(x, y, w, h);
    if (pixels.empty()) pixels.resize(static_cast<size_t>(w) * h * 4, 0);
    convertFromSrgb(pixels.data(), pixels.size() / 4, space);
    return makeImageDataValue(w, h, pixels.data(), space);
}

Value createImageData(Value self, std::span<const Value> a) {
    auto* cell = unwrapCanvas2D(self);
    if (!cell) return ev::throwTypeError("Illegal invocation");
    int w = 1, h = 1;
    CanvasColorSpace space = cell->settings.colorSpace;
    bool float16 = false;
    if (!a.empty() && ev::isObject(a[0])) {   // like another one
        w = satCast<int>(ev::toDouble(ev::getProperty(a[0], "width")));
        h = satCast<int>(ev::toDouble(ev::getProperty(a[0], "height")));
        space = readColorSpace(a[0], CanvasColorSpace::Srgb);
        float16 = readFloat16(a[0]);
    } else if (a.size() >= 2) {
        w = intArg(a, 0, 0);
        h = intArg(a, 1, 0);
        if (a.size() > 2) {
            space = readColorSpace(a[2], space);
            float16 = readFloat16(a[2]);
        }
    }
    if (w == 0 || h == 0) {
        return ev::throwValue(hostMakeDomError("IndexSizeError", "createImageData: the width or height is 0"));
    }
    if (w < 0) w = satCast<int>(-static_cast<double>(w));
    if (h < 0) h = satCast<int>(-static_cast<double>(h));
    if (!rgbaBufferFits(w, h)) return tooLarge("createImageData", w, h);
    return makeImageDataOf(w, h, nullptr, space, float16);
}

Value putImageData(Value self, std::span<const Value> a) {
    auto* cell = unwrapCanvas2D(self);
    if (!cell) return ev::throwTypeError("Illegal invocation");
    auto* cs = cell->scene();
    if (a.size() < 3 || !cs || !ev::isObject(a[0])) return ev::undefined();
    const int dx = intArg(a, 1, 0), dy = intArg(a, 2, 0);
    const bool dirty = a.size() >= 7 && !ev::isUndefined(a[3]);
    const int dirtyX = dirty ? intArg(a, 3, 0) : 0, dirtyY = dirty ? intArg(a, 4, 0) : 0;
    const int dirtyW = dirty ? intArg(a, 5, 0) : 0, dirtyH = dirty ? intArg(a, 6, 0) : 0;
    const CanvasColorSpace space = readColorSpace(a[0], CanvasColorSpace::Srgb);
    const int w = satCast<int>(ev::toDouble(ev::getProperty(a[0], "width")));
    const int h = satCast<int>(ev::toDouble(ev::getProperty(a[0], "height")));
    // (Read last: nothing below allocates JS, so its bytes stay where they are.)
    const Value data = ev::getProperty(a[0], "data");
    const auto info = ev::typedArrayInfo(data);
    if (!info.data || w <= 0 || h <= 0) return ev::undefined();
    const bool halves = info.elementKind == ev::elements::Float16;
    if (!rgbaBufferFits(w, h) || static_cast<uint64_t>(info.byteLength) < static_cast<uint64_t>(w) * h * (halves ? 8 : 4)) {
        return ev::throwTypeError("putImageData: the image data's data holds fewer than width*height*4 numbers");
    }
    if (halves || !cs->format().plain()) {
        std::vector<float> all;
        if (!imageDataFloats(data, w, h, all)) return ev::undefined();
        cs->putPixels(all.data(), spaceOf(space), w, h, dx, dy, dirtyX, dirtyY, dirty ? dirtyW : w, dirty ? dirtyH : h);
        return ev::undefined();
    }
    const uint8_t* rgba = info.data;
    std::vector<uint8_t> converted;
    if (space != CanvasColorSpace::Srgb) {
        converted.assign(rgba, rgba + static_cast<size_t>(w) * h * 4);
        convertToSrgb(converted.data(), converted.size() / 4, space);
        rgba = converted.data();
    }
    if (dirty) cs->putImageData(rgba, w, h, dx, dy, dirtyX, dirtyY, dirtyW, dirtyH);
    else cs->putImageData(rgba, w, h, dx, dy);
    return ev::undefined();
}

}  // namespace

void installCanvas2DPixels(ev::ClassBinding<HostCanvas2DCell>& cls) {
    cls.rawMethod("getImageData", 4, getImageData);
    cls.rawMethod("createImageData", 2, createImageData);
    cls.rawMethod("putImageData", 7, putImageData);
    cls.rawMethod("getContextAttributes", 0, [](Value self, std::span<const Value>) -> Value {
        const auto* cell = unwrapCanvas2D(self);
        if (!cell) return ev::throwTypeError("Illegal invocation");
        return canvas2DSettingsValue(cell->settings);
    });
}

}  // namespace bro::bronze_host
