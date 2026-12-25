#pragma once

// The pictures of a PDF, each written once however often it is drawn: a JPEG
// as the file it came from, anything else deflated, its alpha a mask beside it.

#include "gfx/geometry.h"
#include "gfx/paint.h"
#include "pdf/write/doc.h"

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>

namespace bro::gfx { class Gpu; }

namespace bro::pdf::write {

/// The file a picture was decoded from, when it is at hand.
struct PictureFile {
    std::string bytes;
    bool upright = true;   // the picture was turned as the file's EXIF says
};
/// By gfx::Image::id().
using PictureFiles = std::function<PictureFile(uint64_t id)>;

class Images {
public:
    /// `smoothing`: that a picture is to be mixed between its pixels is said,
    /// which PDF/A does not allow.
    Images(Doc& doc, gfx::Gpu* gpu, PictureFiles files, bool smoothing = true)
        : doc_(doc), gpu_(gpu), files_(std::move(files)), mix_(smoothing ? " /Interpolate true" : "") {}

    struct Placed {
        int object = 0;       // 0: nothing to show
        gfx::Matrix picture;  // from the object's unit square, y down, to the picture's
    };
    /// `smooth`: mixed between its pixels where it is enlarged.
    Placed of(const gfx::ImageRef& image, bool smooth = true);
    /// Pixels of no file or cache.
    int pixels(const uint8_t* rgba, int width, int height, size_t stride, bool premultiplied, bool smooth = true);

    /// The picture with its pixels in memory, brought back from the GPU where
    /// that is the only place they are. Null when they cannot be.
    gfx::ImageRef readable(const gfx::ImageRef& image);

private:
    int jpeg(const std::string& bytes, const PictureFile& file, const gfx::Image& image, gfx::Matrix& picture);

    Doc& doc_;
    gfx::Gpu* gpu_;
    PictureFiles files_;
    const char* mix_;
    std::unordered_map<uint64_t, Placed> placed_;
    std::unordered_map<uint64_t, gfx::ImageRef> read_;
    std::map<std::pair<uint64_t, uint64_t>, int> same_;   // by two hashes of the pixels
};

} // namespace bro::pdf::write
