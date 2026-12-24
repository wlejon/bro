// TermPainter's images: bropty's Frame::images drawn on their planes.

#include "terminal/term_paint.h"

#include "gfx/paint.h"

namespace bro::terminal {

TermPainter::ImageRect TermPainter::imageRect(const bropty::FrameImage& im, float x, float y, const CellMetrics& m) {
    // bropty places images in (fractional) cells of its own image cell size,
    // which is the cell this painter draws (the session gives the terminal
    // pixelWidth / pixelHeight): positions and sizes scale with the cell, so
    // an image covers exactly the cells it covers in the terminal.
    return ImageRect{x + im.x * m.cellW, y + im.y * m.cellH, im.w * m.cellW, im.h * m.cellH};
}

void TermPainter::drawImages(render::Renderer* r, const bropty::Frame& f, bropty::ImagePlane plane, float x, float y,
                             const CellMetrics& m) {
    for (const bropty::FrameImage& im : f.images) {
        if (im.plane != plane || !im.pixels || im.pixels->width == 0 || im.pixels->height == 0) continue;
        const bropty::ImagePixels& px = *im.pixels;
        if (px.rgba.size() / 4 / px.width < px.height) continue;
        const ImageRect d = imageRect(im, x, y, m);
        r->drawPicture(gfx::Image::wrap(px.rgba.data(), int(px.width), int(px.height), false, im.pixels, px.serial), im.src_x,
                       im.src_y, im.src_w, im.src_h, d.x, d.y, d.w, d.h);
    }
}

} // namespace bro::terminal
