#pragma once

// What createImageBitmap is told besides its source, and the pixels that makes
// (bitmap_shape.cpp). The making touches no JS: a decoder thread does it too.

#include "embed/embed.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>

namespace bro::render { struct DecodedImage; }

namespace bro::bronze_host {

struct BitmapShape {
    enum class Quality : uint8_t { Pixelated, Low, Medium, High };
    bool crop = false;
    int sx = 0, sy = 0, sw = 0, sh = 0;   // negative sizes go left and up
    int width = 0, height = 0;            // to be resized to; 0: as it comes
    Quality quality = Quality::Low;
    bool flipY = false;
    bool straight = false;                // premultiplyAlpha: 'none': WebGL gets straight alpha
    bool upright = true;                 // a Blob's EXIF orientation is applied
};

/// The arguments after the source. Throws what WebIDL and the standard do.
BitmapShape readBitmapShape(std::span<const bronze::Value> args);

/// `rgba` (straight, `width` x `height`) cropped, resized and flipped. What the
/// crop has outside of the picture is transparent. `shared`, where it holds
/// `rgba` already, is given back when there is nothing to do. Null with `err`
/// for a source without pixels, or a bitmap larger than one can be.
std::shared_ptr<const render::DecodedImage> shapeBitmap(
    const uint8_t* rgba, int width, int height, const BitmapShape& shape, std::string& err,
    const std::shared_ptr<const render::DecodedImage>& shared = nullptr);

/// The pixels of a picture that was turned upright by its EXIF orientation, as
/// they lay before that; `image` itself where nothing was turned.
std::shared_ptr<const render::DecodedImage> asStored(const std::shared_ptr<const render::DecodedImage>& image);

}  // namespace bro::bronze_host
