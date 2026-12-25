#include "bronze_host/host_image_encode.h"

#include "bronze_host/host_class.h"
#include "bronze_host/host_module_groups.h"
#include "bronze_host/host_values.h"
#include "broimage/webp.h"
#include "render/avif_encode.h"

#include <cmath>
#include <span>

namespace bro::bronze_host {

namespace {

// encodeAvif(pixels, w, h, channels, { quality, lossless, depth, fullColour }?) -> Uint8Array
Value encodeAvifValue(Value, std::span<const Value> a) {
    if (a.size() < 4) return ev::throwTypeError("encodeAvif(pixels, w, h, channels, { quality, lossless, depth, fullColour }?)");
    ev::Persistent pixels(a[0]);
    ev::Persistent opts(a.size() > 4 ? a[4] : ev::undefined());
    double sides[3];
    for (int i = 0; i < 3; ++i) {
        const Value v = a[static_cast<size_t>(i) + 1];
        sides[i] = ev::isNumber(v) ? ev::toDouble(v) : 0;
        if (!(sides[i] >= 1) || sides[i] > 65536 || sides[i] != std::floor(sides[i]))
            return ev::throwRangeError("encodeAvif: width, height and channels must be whole numbers, 1 to 65536 a side");
    }
    const int w = static_cast<int>(sides[0]), h = static_cast<int>(sides[1]), channels = static_cast<int>(sides[2]);
    if (channels != 1 && channels != 3 && channels != 4) return ev::throwRangeError("encodeAvif: channels must be 1, 3 or 4");

    render::AvifOptions o;
    if (ev::isObject(opts.get())) {
        const Value quality = ev::getProperty(opts.get(), "quality");
        if (ev::isNumber(quality)) {
            const double q = ev::toDouble(quality);
            if (!(q >= 0 && q <= 100)) return ev::throwRangeError("encodeAvif: quality must be 0 to 100");
            o.quality = static_cast<int>(std::lround(q));
        }
        const Value depth = ev::getProperty(opts.get(), "depth");
        if (ev::isNumber(depth)) {
            const double d = ev::toDouble(depth);
            if (d != 8 && d != 10) return ev::throwRangeError("encodeAvif: depth must be 8 or 10");
            o.depth = static_cast<int>(d);
        }
        o.lossless = ev::toBool(ev::getProperty(opts.get(), "lossless"));
        o.fullChroma = ev::toBool(ev::getProperty(opts.get(), "fullColour"));
    }

    // Read last: what the options ran may have moved it.
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    const auto info = ev::typedArrayInfo(pixels.get());
    if (!info || !info.data || info.bytesPerElement != 1) return ev::throwTypeError("encodeAvif: pixels must be a Uint8Array");
    if (info.byteLength < count * static_cast<size_t>(channels)) return ev::throwRangeError("encodeAvif: pixels has fewer than width * height * channels bytes");
    std::vector<uint8_t> rgba(count * 4);
    const uint8_t* from = info.data;
    for (size_t i = 0; i < count; ++i, from += channels) {
        uint8_t* to = rgba.data() + i * 4;
        to[0] = from[0];
        to[1] = from[channels > 1 ? 1 : 0];
        to[2] = from[channels > 1 ? 2 : 0];
        to[3] = channels == 4 ? from[3] : 255;
    }

    std::vector<uint8_t> out;
    std::string why;
    if (!render::encodeAvif(rgba.data(), w, h, w * 4, o, out, &why)) return ev::throwRangeError("encodeAvif: " + why);
    return makeUint8Array(out);
}

}  // namespace

void installImageEncode() {
    const ev::Persistent image(broMember("image"));
    if (!ev::isObject(image.get())) return;
    ObjectBuilder b(image.get());
    b.def("encodeAvif", 4, encodeAvifValue);
}

bool encodeCanvasModern(const std::vector<uint8_t>& rgba, int w, int h, const std::string& type, double quality,
                        std::vector<uint8_t>& bytes) {
    bytes.clear();
    if (w < 1 || h < 1) return false;
    const bool told = quality >= 0 && quality <= 1;
    const int percent = told ? static_cast<int>(quality * 100 + 0.5) : 0;
    if (type == "image/webp") {
        if (told && quality == 1) return broimage::encode_webp_memory(bytes, rgba.data(), w, h, 4) && !bytes.empty();
        return broimage::encode_webp_lossy_memory(bytes, rgba.data(), w, h, 4, told ? percent : 80) && !bytes.empty();
    }
    if (type != "image/avif") return false;
    render::AvifOptions o;
    if (told) {
        o.quality = percent;
        o.lossless = quality == 1;
    }
    return render::encodeAvif(rgba.data(), w, h, w * 4, o, bytes);
}

}  // namespace bro::bronze_host
