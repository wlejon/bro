#include "gfx/image_file.h"

#include <broimage/decode.h>

namespace bro::gfx {

ImageRef decodeImage(const void* data, size_t size) {
    auto held = std::make_shared<broimage::Image>();
    if (!broimage::decode_memory(static_cast<const uint8_t*>(data), size, *held) || held->empty()) return nullptr;
    return Image::wrap(held->pixels.data(), held->width, held->height, false, held);
}

} // namespace bro::gfx
