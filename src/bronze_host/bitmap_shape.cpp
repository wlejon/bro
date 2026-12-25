#include "bronze_host/bitmap_shape.h"

#include "bronze_host/host_numeric.h"
#include "bronze_host/host_values.h"
#include "broimage/alpha.h"
#include "gfx/paint.h"
#include "render/image_store.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <utility>
#include <vector>

namespace bro::bronze_host {

namespace {

/// WebIDL's `long`: a number too large goes round.
int longOf(bronze::Value v) {
    const double d = std::trunc(ev::toDouble(v));
    if (!std::isfinite(d)) return 0;
    const double m = std::fmod(d, 4294967296.0);
    return static_cast<int>(static_cast<uint32_t>(static_cast<int64_t>(m)));
}

/// Which of `names` a member is; `usual` where it is missing.
int oneOf(const ev::Persistent& from, const char* key, std::initializer_list<const char*> names, int usual) {
    const bronze::Value v = ev::getProperty(from.get(), key);
    if (ev::isUndefined(v)) return usual;
    const std::string said = ev::isObject(v) || ev::isNull(v) ? std::string("null") : ev::toUtf8(v);
    int i = 0;
    for (const char* name : names) {
        if (said == name) return i;
        ++i;
    }
    ev::throwTypeError(std::string("createImageBitmap: ") + key + " is not '" + said + "'");
}

/// 0 where it is missing.
int resizeOf(const ev::Persistent& from, const char* key) {
    const bronze::Value v = ev::getProperty(from.get(), key);
    if (ev::isUndefined(v)) return 0;
    const double d = std::trunc(ev::toDouble(v));
    if (!(d >= 0) || d > 4294967295.0) ev::throwTypeError(std::string("createImageBitmap: ") + key + " is no size");
    if (d == 0) ev::throwValue(hostMakeDomError("InvalidStateError", std::string("createImageBitmap: ") + key + " is 0"));
    return satCast<int>(d);
}

}  // namespace

BitmapShape readBitmapShape(std::span<const bronze::Value> a) {
    BitmapShape s;
    if (a.size() == 3 || a.size() == 4) ev::throwTypeError("createImageBitmap: a part of the source needs sx, sy, sw and sh");
    size_t optionsAt = 1;
    if (a.size() >= 5) {
        s.crop = true;
        s.sx = longOf(a[1]);
        s.sy = longOf(a[2]);
        s.sw = longOf(a[3]);
        s.sh = longOf(a[4]);
        if (!s.sw || !s.sh) ev::throwRangeError("createImageBitmap: the part of the source is empty");
        optionsAt = 5;
    }
    if (a.size() <= optionsAt || ev::isUndefined(a[optionsAt]) || ev::isNull(a[optionsAt])) return s;
    if (!ev::isObject(a[optionsAt])) ev::throwTypeError("createImageBitmap: the options are no object");
    const ev::Persistent options(a[optionsAt]);
    const int way = oneOf(options, "imageOrientation", {"from-image", "flipY", "none"}, 0);
    s.flipY = way == 1;
    s.upright = way != 2;
    s.straight = oneOf(options, "premultiplyAlpha", {"none", "premultiply", "default"}, 2) == 0;
    oneOf(options, "colorSpaceConversion", {"none", "default"}, 1);
    s.width = resizeOf(options, "resizeWidth");
    s.height = resizeOf(options, "resizeHeight");
    s.quality = static_cast<BitmapShape::Quality>(oneOf(options, "resizeQuality", {"pixelated", "low", "medium", "high"}, 1));
    return s;
}

std::shared_ptr<const render::DecodedImage> asStored(const std::shared_ptr<const render::DecodedImage>& image) {
    if (!image || !image->oriented || image->orientation <= 1 || image->orientation > 8 || image->rgba.empty()) return image;
    const int o = image->orientation;
    // From 5 on, turning it swapped its axes.
    const int w = o >= 5 ? image->height : image->width, h = o >= 5 ? image->width : image->height;
    auto out = std::make_shared<render::DecodedImage>();
    out->id = gfx::Image::newId();
    out->width = w;
    out->height = h;
    out->rgba.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    uint8_t* to = out->rgba.data();
    const size_t stride = static_cast<size_t>(image->width);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x, to += 4) {
            const int across = o == 2 || o == 3 || o == 7 || o == 8 ? w - 1 - x : x;
            const int down = o == 3 || o == 4 || o == 6 || o == 7 ? h - 1 - y : y;
            const size_t ux = static_cast<size_t>(o >= 5 ? down : across), uy = static_cast<size_t>(o >= 5 ? across : down);
            std::memcpy(to, image->rgba.data() + (uy * stride + ux) * 4, 4);
        }
    return out;
}

std::shared_ptr<const render::DecodedImage> shapeBitmap(const uint8_t* rgba, int width, int height, const BitmapShape& s,
                                                        std::string& err,
                                                        const std::shared_ptr<const render::DecodedImage>& shared) {
    if (!rgba || width <= 0 || height <= 0) {
        err = "createImageBitmap: the source has no pixels";
        return nullptr;
    }
    // In 64 bits, for the four numbers are a script's.
    int64_t x = 0, y = 0, w = width, h = height;
    if (s.crop) {
        x = std::min<int64_t>(s.sx, int64_t{s.sx} + s.sw);
        y = std::min<int64_t>(s.sy, int64_t{s.sy} + s.sh);
        w = std::abs(int64_t{s.sw});
        h = std::abs(int64_t{s.sh});
    }
    int64_t outW = s.width, outH = s.height;
    if (!outW) outW = s.height ? (w * s.height + h - 1) / h : w;
    if (!outH) outH = s.width ? (h * s.width + w - 1) / w : h;
    if (!rgbaBufferFits(w, h) || !rgbaBufferFits(outW, outH)) {
        err = "createImageBitmap: a bitmap of " + std::to_string(outW) + "x" + std::to_string(outH) + " is too large";
        return nullptr;
    }

    const bool whole = x == 0 && y == 0 && w == width && h == height;
    const bool sized = outW == w && outH == h;
    if (whole && sized && !s.flipY && shared && shared->rgba.data() == rgba && shared->width == width &&
        shared->height == height)
        return shared;

    std::vector<uint8_t> part;
    const uint8_t* from = rgba;
    if (!whole) {
        part.assign(static_cast<size_t>(w * h) * 4, 0);
        const int64_t x0 = std::max<int64_t>(x, 0), x1 = std::min<int64_t>(x + w, width);
        const int64_t y0 = std::max<int64_t>(y, 0), y1 = std::min<int64_t>(y + h, height);
        if (x0 < x1)
            for (int64_t row = y0; row < y1; ++row)
                std::memcpy(part.data() + ((row - y) * w + (x0 - x)) * 4, rgba + (row * width + x0) * 4,
                            static_cast<size_t>(x1 - x0) * 4);
        from = part.data();
    }

    auto out = std::make_shared<render::DecodedImage>();
    out->id = gfx::Image::newId();
    out->width = static_cast<int>(outW);
    out->height = static_cast<int>(outH);
    if (!sized) {
        using Quality = BitmapShape::Quality;
        using broimage::Filter;
        out->rgba.resize(static_cast<size_t>(outW * outH) * 4);
        const int iw = static_cast<int>(w), ih = static_cast<int>(h);
        if (s.quality == Quality::Pixelated) {
            broimage::resize_hwc_u8(from, iw, ih, 4, out->rgba.data(), out->width, out->height, Filter::Nearest);
        } else {
            const Filter filter = outW < w || outH < h           ? Filter::Area
                                  : s.quality == Quality::High   ? Filter::Lanczos3
                                  : s.quality == Quality::Medium ? Filter::Bicubic
                                                                 : Filter::Bilinear;
            broimage::resize_rgba8_alpha(from, iw, ih, out->rgba.data(), out->width, out->height, filter);
        }
    } else if (whole) {
        out->rgba.assign(rgba, rgba + static_cast<size_t>(w * h) * 4);
    } else {
        out->rgba = std::move(part);
    }
    if (s.flipY) {
        const size_t row = static_cast<size_t>(outW) * 4;
        for (int64_t top = 0, bottom = outH - 1; top < bottom; ++top, --bottom)
            std::swap_ranges(out->rgba.begin() + static_cast<std::ptrdiff_t>(top * row),
                             out->rgba.begin() + static_cast<std::ptrdiff_t>((top + 1) * row),
                             out->rgba.begin() + static_cast<std::ptrdiff_t>(bottom * row));
    }
    return out;
}

}  // namespace bro::bronze_host
