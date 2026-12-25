#pragma once

// What getContext('2d', settings) was told (CanvasRenderingContext2DSettings),
// and the colour spaces a context and an ImageData name.
//
// A canvas's bitmap is in the space its context asked for, 8 bits a channel or
// half floats, and its colours are mixed as that space's numbers
// (gfx/color_space.h). getImageData converts to the space it is asked for, the
// context's own unless told, and putImageData from the ImageData's.

#include "embed/embed.h"

#include <cstddef>
#include <cstdint>

namespace bro::bronze_host {

enum class CanvasColorSpace : uint8_t { Srgb, DisplayP3, SrgbLinear, DisplayP3Linear };
const char* colorSpaceName(CanvasColorSpace space);

struct Canvas2DSettings {
    bool alpha = true;
    bool desynchronized = false;
    bool willReadFrequently = false;
    bool float16 = false;        // colorType
    bool extendedRange = false;  // toneMapping.mode
    CanvasColorSpace colorSpace = CanvasColorSpace::Srgb;
};

/// The dictionary, each member read once; a value that is no object has none.
/// Its getters may run script and throw; a word no member has is a TypeError.
Canvas2DSettings readCanvas2DSettings(bronze::Value options);
/// getContextAttributes()
bronze::Value canvas2DSettingsValue(const Canvas2DSettings& settings);

/// The `colorSpace` of an ImageDataSettings or an ImageData, or `usual`.
CanvasColorSpace readColorSpace(bronze::Value from, CanvasColorSpace usual);
/// Whether its `pixelFormat` is "rgba-float16", not "rgba-unorm8" or missing.
bool readFloat16(bronze::Value from);

/// Straight-alpha RGBA8, converted in place.
void convertFromSrgb(uint8_t* rgba, size_t pixels, CanvasColorSpace to);
void convertToSrgb(uint8_t* rgba, size_t pixels, CanvasColorSpace from);

}  // namespace bro::bronze_host
