#pragma once

// A picture with more than 8 bits of sRGB hold: what a DecodedImage carries
// beside its bytes, for a canvas in a format that can show it.

#include "gfx/paint.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace bro::render {

/// Any thread may ask for it.
class DeepPicture {
public:
    /// Of an encoded picture, which is copied: a PNG of 16 bits, or a PNG or
    /// JPEG that names a colour space or has a profile. Null for any other.
    static std::shared_ptr<DeepPicture> of(const uint8_t* file, size_t size);
    explicit DeepPicture(gfx::ImageRef made) : made_(std::move(made)) {}

    /// Half floats in Display P3 of an encoded one, decoded when first asked
    /// for. Null when it cannot be.
    gfx::ImageRef picture();
    /// What the encoded one holds.
    size_t bytes() const { return file_.size(); }

private:
    std::vector<uint8_t> file_;
    std::once_flag once_;
    gfx::ImageRef made_;
};

}  // namespace bro::render
