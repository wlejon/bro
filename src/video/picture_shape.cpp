#include "video/picture_shape.h"

#include <cmath>
#include <cstring>
#include <utility>

namespace bro::video {

PictureRef croppedPicture(const Picture& p, int x, int y, int width, int height) {
    auto out = std::make_shared<Picture>();
    out->format = p.format;
    out->colour = p.colour;
    out->width = width;
    out->height = height;
    const int depth = p.colour.depth;
    out->bytes.resize(pictureBytes(p.format, width, height, depth));
    PicturePlane from[4], to[4];
    const int n = picturePlanes(p.format, p.width, p.height, from, depth);
    picturePlanes(p.format, width, height, to, depth);
    for (int i = 0; i < n; ++i)
        for (int row = 0; row < to[i].rows; ++row)
            std::memcpy(out->bytes.data() + to[i].offset + static_cast<size_t>(row) * to[i].rowBytes,
                        p.bytes.data() + from[i].offset +
                            static_cast<size_t>((y >> from[i].downShift) + row) * from[i].rowBytes +
                            static_cast<size_t>(x >> from[i].acrossShift) * from[i].sampleBytes,
                        static_cast<size_t>(to[i].rowBytes));
    return out;
}

std::vector<uint8_t> turnedRgba(const std::vector<uint8_t>& rgba, int width, int height, int rotation, bool flip) {
    const bool aside = rotation == 90 || rotation == 270;
    const int w = aside ? height : width, h = aside ? width : height;
    if (rgba.size() < static_cast<size_t>(width) * height * 4) return {};
    std::vector<uint8_t> out(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        uint8_t* d = out.data() + static_cast<size_t>(y) * w * 4;
        for (int x = 0; x < w; ++x, d += 4) {
            const int at = flip ? w - 1 - x : x;
            int sx = at, sy = y;
            if (rotation == 90) sx = y, sy = height - 1 - at;
            else if (rotation == 180) sx = width - 1 - at, sy = height - 1 - y;
            else if (rotation == 270) sx = width - 1 - y, sy = at;
            std::memcpy(d, rgba.data() + (static_cast<size_t>(sy) * width + sx) * 4, 4);
        }
    }
    return out;
}

PictureRef turnedPicture(const PictureRef& picture, int rotation, bool flip) {
    if (!picture || (!rotation && !flip)) return picture;
    auto out = std::make_shared<Picture>();
    const bool aside = rotation == 90 || rotation == 270;
    out->width = aside ? picture->height : picture->width;
    out->height = aside ? picture->width : picture->height;
    out->bytes = turnedRgba(pictureRgba(*picture), picture->width, picture->height, rotation, flip);
    return out;
}

int quarterTurn(double degrees) {
    if (!std::isfinite(degrees)) return 0;
    const double turns = std::floor(degrees / 90.0 + 0.5);
    const int quarter = static_cast<int>(turns - 4.0 * std::floor(turns / 4.0));
    return (quarter & 3) * 90;
}

} // namespace bro::video
