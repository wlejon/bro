#pragma once

// Image XObjects and inline images, decoded to RGBA.

#include "gfx/paint.h"
#include "pdf/read/color.h"

namespace bro::pdf::read {

struct Picture {
    gfx::ImageRef image;
    bool smooth = false;   // /Interpolate
};

/// `width` and `height` are the pixels it will be drawn over: one much larger
/// is brought down by whole steps, each pixel the mean of those it stands for.
/// A stencil is `ink` where it paints. Null when it cannot be read.
Picture loadImage(Document& doc, const Object& stream, const Object& resources, const gfx::Color& ink, float width, float height, Rendering how = {});

/// The picture written into a page's `code` where `in` is just behind its BI, as
/// a stream; `in` goes on behind its EI. End where the contents stop within its
/// dictionary.
Object inlineImage(Document& doc, Parser& in, const Bytes& code, const Object& resources);

} // namespace bro::pdf::read
