#pragma once

// The picture files bro writes besides broimage's: AVIF, as
// `bro.image.encodeAvif`, and WebP and AVIF of a canvas.

#include <cstdint>
#include <string>
#include <vector>

namespace bro::bronze_host {

// bro.image.encodeAvif, on the `bro.image` broimage has put there.
void installImageEncode();

// A canvas's pixels as `type`, "image/webp" or "image/avif", at the page's
// quality: 0 to 1, where 1 loses nothing; the type's own where it is outside
// that. False for any other type, and where no file could be made.
bool encodeCanvasModern(const std::vector<uint8_t>& rgba, int w, int h, const std::string& type, double quality,
                        std::vector<uint8_t>& bytes);

}  // namespace bro::bronze_host
