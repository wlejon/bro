#pragma once

// What getContext('2d', settings) was told (CanvasRenderingContext2DSettings),
// and the colour spaces a context and an ImageData name.
//
// A canvas's bitmap is sRGB, 8 bits a channel, whatever its context asked for.
// The colour space is what getImageData converts to and putImageData converts
// from; a colour sRGB does not have is brought to the nearest it has.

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

/// Straight-alpha RGBA8, converted in place.
void convertFromSrgb(uint8_t* rgba, size_t pixels, CanvasColorSpace to);
void convertToSrgb(uint8_t* rgba, size_t pixels, CanvasColorSpace from);

}  // namespace bro::bronze_host
