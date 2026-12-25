#pragma once

// What a page is drawn on: a Painter, which writes it as PDF at once, or a
// Script, which keeps it to be drawn on many pages.

#include "gfx/canvas.h"
#include "gfx/geometry.h"
#include "render/text_blob.h"

#include <span>

namespace bro::pdf::write {

struct GlyphText;

class Surface {
public:
    virtual ~Surface() = default;

    virtual void save() = 0;
    virtual void saveLayer(const gfx::Layer& layer) = 0;
    virtual void restore() = 0;
    virtual int saveCount() const = 0;

    virtual const gfx::Matrix& matrix() const = 0;
    virtual void setMatrix(const gfx::Matrix& m) = 0;
    void concat(const gfx::Matrix& m) { setMatrix(matrix() * m); }

    virtual void clipPath(const gfx::Path& p, bool outside = false) = 0;
    virtual void clipRect(const gfx::Rect& r) = 0;
    virtual void clipRRect(const gfx::RRect& r, bool outside = false) = 0;
    /// What the clip leaves at most.
    virtual const gfx::Rect& clipBounds() const = 0;

    virtual void drawPath(const gfx::Path& path, const gfx::Paint& paint) = 0;
    virtual void drawRect(const gfx::Rect& r, const gfx::Paint& paint) = 0;
    virtual void drawRRect(const gfx::RRect& r, const gfx::Paint& paint) = 0;
    /// All the clip leaves outside `r`.
    virtual void drawAround(const gfx::RRect& r, const gfx::Paint& paint) = 0;
    virtual void drawImage(const gfx::ImageRef& image, const gfx::Rect& src, const gfx::Rect& dst, gfx::Sampling sampling,
                           const gfx::Paint& paint) = 0;
    /// `texts` in order; glyphs of none are looked up in their font. `selectable`
    /// false: a mark only (a shadow of text drawn elsewhere).
    virtual void drawText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y,
                          const gfx::Paint& paint, bool selectable = true) = 0;
    /// What lies under `box`, passed through the filter of `layer`.
    virtual void drawBackdrop(const gfx::Layer& layer, const gfx::RRect& box) = 0;
};

} // namespace bro::pdf::write
