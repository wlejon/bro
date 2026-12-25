#pragma once

// Drawing. Every call works its shape out in the target's pixels and writes it
// to a DisplayList; nothing is drawn until that is handed to the CPU or the GPU.

#include "gfx/display_list.h"

#include <memory>
#include <span>
#include <vector>

namespace bro::gfx {

/// How a layer goes back into what it was opened over.
struct Layer {
    float alpha = 1;
    Blend blend = Blend::SrcOver;
    bool luminance = false;           // its alpha times how light it is: an SVG mask
    FilterRef filter;
    FilterRef backdrop;               // it starts as what lies under it, passed through this
    std::optional<Rect> bounds;       // nothing is drawn outside this
};

class Canvas {
public:
    /// Writes to `list`, which is made to be of this size, for a surface of
    /// `format`. The colours it is given are sRGB whatever that is.
    Canvas(DisplayList& list, int width, int height, PixelFormat format = {});

    int width() const { return list_.width; }
    int height() const { return list_.height; }

    // The transform, the clip and the layers, all put back by restore().
    int save();                       // what restoreToCount() takes to undo it
    int saveLayer(const Layer& layer);
    int saveLayer(float alpha) { return saveLayer(Layer{alpha}); }
    void restore();
    /// The same, for a layer whose blend is known only now.
    void restoreAs(Blend b);
    int saveCount() const { return static_cast<int>(stack_.size()) + 1; }
    void restoreToCount(int count);

    /// The list has been drawn and cleared: what follows goes on it afresh, with
    /// the transform, clip and saves as they are. Not inside a layer.
    void listCleared() { clipListed_ = false; }

    const Matrix& matrix() const { return now_.matrix; }
    void setMatrix(const Matrix& m) { now_.matrix = m; }
    void concat(const Matrix& m) { now_.matrix = now_.matrix * m; }
    void translate(float x, float y) { concat(Matrix::translate(x, y)); }
    void scale(float x, float y) { concat(Matrix::scale(x, y)); }
    void rotateDegrees(float d) { concat(Matrix::rotate(d * 0.017453292519943295f)); }

    /// Keep to the shape, or to all but it (`outside`).
    void clipRect(const Rect& r, bool smooth = true, bool outside = false);
    void clipRRect(const RRect& r, bool outside = false);
    void clipPath(const Path& p, bool outside = false);
    /// The pixels the clip leaves, at most.
    const IRect& clipBounds() const { return now_.clip.bounds; }
    /// Whether nothing within `r` can show.
    bool culls(const Rect& r) const;

    /// Every pixel of the clip replaced.
    void clear(const Color& c = {0, 0, 0, 0});
    void drawAll(const Paint& p);
    void drawRect(const Rect& r, const Paint& p);
    void drawRRect(const RRect& r, const Paint& p);
    void drawOval(const Rect& r, const Paint& p);
    void drawCircle(Point c, float r, const Paint& p) { drawOval({c.x - r, c.y - r, c.x + r, c.y + r}, p); }
    void drawPath(const Path& path, const Paint& p);
    void drawLine(Point a, Point b, const Paint& p);
    /// All but `r`, blurred: the inside of an inset shadow. `p.blur` as ever.
    void drawAround(const RRect& r, const Paint& p);
    /// The part `src` of the image (in its pixels) over `dst`; `within` keeps
    /// its neighbours out of the edge. `p`'s colour gives the alpha.
    void drawImage(const ImageRef& image, const Rect& src, const Rect& dst, Sampling sampling, const Paint& p = {},
                   bool within = false);
    void drawImage(const ImageRef& image, float x, float y, const Paint& p = {});
    /// Glyphs whose masks were made for this transform, at whole pixels of the
    /// target; `keep` owns them.
    void drawGlyphs(std::span<const DisplayList::Glyph> glyphs, std::shared_ptr<const void> keep, const Paint& p);

    /// From here to the target's pixels: the transform, and on inside a layer
    /// drawn in a space of its own.
    Matrix toPixels() const { return base_ * now_.matrix; }

private:
    struct State {
        Matrix matrix;
        Clip clip;
    };
    struct Saved {
        State state;
        int layer = -1;   // in layers_
    };
    struct Open {
        size_t op;        // its BeginLayer
        Layer how;
        Matrix base;      // to go back to
        Matrix place;     // from its pixels to those of what it was opened over
        Matrix space;
    };

    void clipTo(const RRect& r, bool outside);
    void clipTo(const Coverage& c);
    uint32_t clipIndex();
    uint32_t fillIndex(const Paint& p, const Matrix& toPixels);
    Op* add(Op::Shape shape, const IRect& bounds, const Paint& p, const Matrix& toPixels);
    void addRRect(const RRect& device, const RRect* inner, const Paint& p);
    void addCoverage(Coverage&& c, const Paint& p, const Matrix& toPixels);
    void addSoft(const RRect& r, const Paint& p, bool inverse);
    void closeLayer(const Open& open);

    DisplayList& list_;
    State now_;
    std::vector<Saved> stack_;
    std::vector<Open> layers_;
    Matrix base_;
    bool clipListed_ = false;   // now_.clip is the last of list_.clips
};

/// `r` mapped by a matrix that keeps rectangles.
RRect mapped(const RRect& r, const Matrix& m);

/// `c` blurred by a Gaussian of these deviations in pixels, within `clip`.
Coverage blurred(const Coverage& c, float sx, float sy, const IRect& clip);
/// An Op::Shape::Soft worked out.
Coverage softCoverage(const RRect& r, float blur, const Matrix& toShape, bool inverse, const IRect& bounds);

/// Whether a blend changes what lies under a transparent source.
bool erases(Blend b);

} // namespace bro::gfx
