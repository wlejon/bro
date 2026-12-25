// Glyphs with colours of their own: a form of their layers, written once, or a
// picture where the system draws them or PDF has no word for how they are mixed.

#include "pdf/write/content.h"
#include "pdf/write/painter.h"

#include "gfx/cpu.h"

#include <algorithm>
#include <cmath>

namespace bro::pdf::write {

namespace {

constexpr float kEm = 1000;          // of a form's glyph
constexpr float kSide = 4 * kEm;     // of the form, the glyph's origin in its middle

class OnPainter final : public gfx::GlyphLayers {
public:
    explicit OnPainter(Painter& p) : p_(p) {}
    bool said() const { return said_; }

    void save() override { p_.save(); }
    void restore() override { p_.restore(); }
    void concat(const gfx::Matrix& m) override { p_.concat(m); }
    void clipPath(const gfx::Path& p) override { p_.clipPath(p); }
    void clipRect(const gfx::Rect& r) override { p_.clipRect(r); }
    void fill(const gfx::Paint& paint) override {
        bool ok = false;
        const gfx::Matrix back = p_.matrix().inverse(&ok);
        if (ok && !p_.clipBounds().empty()) p_.drawRect(back.map(p_.clipBounds().outset(1, 1)), paint);
    }
    void drawImage(const gfx::ImageRef& image, const gfx::Rect& dst) override {
        p_.drawImage(image, {0, 0, float(image->width()), float(image->height())}, dst, {gfx::Sampling::Filter::Linear, true}, {});
    }
    void beginGroup() override { p_.saveLayer({}); }
    void endGroup(gfx::Blend b) override { said_ = p_.restoreAs(b) && said_; }

private:
    Painter& p_;
    bool said_ = true;
};

} // namespace

const Pool::ColourGlyph& Painter::glyphLayers(const gfx::Font& font, uint16_t glyph, const gfx::Color& colour, uint32_t ink) {
    const auto [it, fresh] =
        pool_.colourGlyphs.try_emplace(std::tuple<uint32_t, uint16_t, int, uint32_t>(font.face->id(), glyph, 0, ink));
    Pool::ColourGlyph& known = it->second;
    if (!fresh) return known;
    gfx::Font large = font;
    large.size = kEm;
    large.scaleX = 1;
    large.skewX = 0;
    Painter own(pool_, kSide, kSide, false);
    own.concat(gfx::Matrix::translate(kSide / 2, kSide / 2));
    OnPainter layers(own);
    if (!gfx::drawGlyphLayers(layers, large, glyph, {colour.r, colour.g, colour.b, 1}, kEm) || !layers.said()) return known;
    const Content c = own.finish();
    known.coloured = known.layered = true;
    if (!c.operators.empty())
        known.object = pool_.doc.addStream("/Type /XObject /Subtype /Form /BBox [0 0 " + num(kSide) + " " + num(kSide) +
                                               "] /Group << /S /Transparency /CS /DeviceRGB >> /Resources " + c.resources,
                                           c.operators);
    return known;
}

const Pool::ColourGlyph& Painter::glyphPicture(const gfx::Font& font, uint16_t glyph, const gfx::Color& colour, uint32_t ink) {
    const float wanted = font.size * now_.matrix.maxScale() * pool_.dpi / 96;
    int ppem = 32;
    while (float(ppem) < wanted && ppem < int(gfx::Font::kLargestMask)) ppem *= 2;
    const auto [it, fresh] =
        pool_.colourGlyphs.try_emplace(std::tuple<uint32_t, uint16_t, int, uint32_t>(font.face->id(), glyph, ppem, ink));
    Pool::ColourGlyph& known = it->second;
    if (!fresh) return known;
    gfx::Font large = font;
    large.size = float(ppem);
    large.scaleX = 1;
    large.skewX = 0;
    large.hint = gfx::Hint::None;
    known.coloured = font.face->drawsColor(glyph);
    if (!known.coloured) {
        gfx::DisplayList tried;
        gfx::Canvas c(tried, 4 * ppem, 4 * ppem);
        c.translate(float(2 * ppem), float(2 * ppem));
        known.coloured = gfx::drawColorGlyph(c, large, glyph, colour);
        c.restoreToCount(1);
    }
    if (!known.coloured) return known;
    gfx::DisplayList list;
    gfx::Canvas c(list, 4 * ppem, 4 * ppem);
    c.translate(float(2 * ppem), float(2 * ppem));
    gfx::Paint paint;
    paint.color = {colour.r, colour.g, colour.b, 1};
    const gfx::Point origin{};
    gfx::drawGlyphs(c, large, {&glyph, 1}, {&origin, 1}, paint);
    c.restoreToCount(1);
    gfx::IRect box;
    for (const gfx::Op& op : list.ops) box = box.join(op.bounds);
    box = box.intersect({0, 0, 4 * ppem, 4 * ppem});
    if (box.empty()) return known;
    const size_t stride = size_t(box.width()) * 4;
    std::vector<uint8_t> px(stride * size_t(box.height()), 0);
    gfx::draw(list, {px.data(), stride, box});
    known.object = pool_.images.pixels(px.data(), box.width(), box.height(), stride, true);
    const float k = 1.0f / float(ppem);
    known.box = gfx::Rect::of({box.left - 2 * ppem, box.top - 2 * ppem, box.right - 2 * ppem, box.bottom - 2 * ppem});
    known.box = {known.box.left * k, known.box.top * k, known.box.right * k, known.box.bottom * k};
    return known;
}

bool Painter::drawColourGlyph(const gfx::Font& font, uint16_t glyph, gfx::Point at, const gfx::Color& colour) {
    if (!font.face->colored()) return false;
    const auto byte = [](float v) { return uint32_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255)); };
    const uint32_t ink = byte(colour.r) << 16 | byte(colour.g) << 8 | byte(colour.b);
    const Pool::ColourGlyph& layers = glyphLayers(font, glyph, colour, ink);
    const Pool::ColourGlyph& known = layers.coloured ? layers : glyphPicture(font, glyph, colour, ink);
    if (!known.coloured) return false;
    if (now_.recolour) wantedPictures_ = true;   // its own colours are not known here
    if (known.object == 0) return true;
    const gfx::Matrix size = now_.matrix * gfx::Matrix::translate(at.x, at.y) *
                             gfx::Matrix{font.scaleX, 0, font.skewX, 1, 0, 0} * gfx::Matrix::scale(font.size, font.size);
    if (known.layered)
        placeImage(known.object, size * gfx::Matrix::scale(1 / kEm, 1 / kEm) * gfx::Matrix::translate(-kSide / 2, -kSide / 2));
    else
        placeImage(known.object, size * gfx::Matrix{known.box.width(), 0, 0, -known.box.height(), known.box.left, known.box.bottom});
    return true;
}

} // namespace bro::pdf::write
