#pragma once

// Pictures in files.

#include "gfx/paint.h"

#include <cstddef>

namespace bro::gfx {

/// Whatever broimage reads, or null.
ImageRef decodeImage(const void* data, size_t size);

} // namespace bro::gfx
