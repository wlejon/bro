// Glyphs with colours of their own (COLR layers and paints, embedded PNGs),
// which HarfBuzz reads out of the font as calls to draw.

#include "gfx/font.h"
#include "gfx/image_file.h"

#include <hb-ot.h>
#include <hb.h>

#include <algorithm>
#include <vector>

namespace bro::gfx {

namespace {

class OnCanvas final : public GlyphLayers {
public:
    explicit OnCanvas(Canvas& canvas) : canvas_(canvas) {}
    void save() override { canvas_.save(); }
    void restore() override { canvas_.restore(); }
    void concat(const Matrix& m) override { canvas_.concat(m); }
    void clipPath(const Path& p) override { canvas_.clipPath(p); }
    void clipRect(const Rect& r) override { canvas_.clipRect(r); }
    void fill(const Paint& p) override { canvas_.drawAll(p); }
    void drawImage(const ImageRef& image, const Rect& dst) override {
        canvas_.drawImage(image, {0, 0, float(image->width()), float(image->height())}, dst, {Sampling::Filter::Linear, true}, {});
    }
    void beginGroup() override { canvas_.saveLayer(1.0f); }
    void endGroup(Blend b) override { canvas_.restoreAs(b); }

private:
    Canvas& canvas_;
};

struct Painter {
    GlyphLayers& to;
    const Palette& palette;
    bool drew = false;
};
Painter& of(void* p) { return *static_cast<Painter*>(p); }

Color colorOf(hb_color_t c) {
    return Color::rgba8(hb_color_get_red(c), hb_color_get_green(c), hb_color_get_blue(c), hb_color_get_alpha(c));
}

hb_color_t colorFrom(const Color& c) {
    auto v = [](float x) { return uint8_t(std::clamp(x, 0.0f, 1.0f) * 255 + 0.5f); };
    return HB_COLOR(v(c.b), v(c.g), v(c.r), v(c.a));
}

/// The palette of the font a face's colours start from.
unsigned paletteIndex(hb_face_t* face, int base) {
    const unsigned count = hb_ot_color_palette_get_count(face);
    if (base >= 0) return unsigned(base) < count ? unsigned(base) : 0;
    const hb_ot_color_palette_flags_t wanted = base == Palette::kLight ? HB_OT_COLOR_PALETTE_FLAG_USABLE_WITH_LIGHT_BACKGROUND
                                                                       : HB_OT_COLOR_PALETTE_FLAG_USABLE_WITH_DARK_BACKGROUND;
    for (unsigned k = 0; k < count; ++k)
        if (hb_ot_color_palette_get_flags(face, k) & wanted) return k;
    return 0;
}

struct Line {
    std::vector<GradientStop> stops;
    float from = 0, to = 1;   // where the first and the last were
    Tile tile = Tile::Clamp;
};

Line lineOf(hb_color_line_t* line) {
    Line out;
    unsigned total = hb_color_line_get_color_stops(line, 0, nullptr, nullptr);
    std::vector<hb_color_stop_t> stops(total);
    hb_color_line_get_color_stops(line, 0, &total, stops.data());
    std::stable_sort(stops.begin(), stops.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; });
    if (stops.empty()) return out;
    const hb_paint_extend_t e = hb_color_line_get_extend(line);
    out.tile = e == HB_PAINT_EXTEND_REPEAT ? Tile::Repeat : e == HB_PAINT_EXTEND_REFLECT ? Tile::Mirror : Tile::Clamp;
    out.from = stops.front().offset, out.to = stops.back().offset;
    const float span = out.to - out.from;
    if (!(span > 0)) {
        // One colour, or an edge between two where all of them are; nothing
        // that could be repeated.
        if (stops.size() > 1 && out.tile != Tile::Clamp) return out;
        out.tile = Tile::Clamp;
        out.from -= 1, out.to += 1;
    }
    for (const hb_color_stop_t& s : stops) out.stops.push_back({span > 0 ? (s.offset - out.from) / span : 0.5f, colorOf(s.color)});
    return out;
}

// With no shader the glyph has a layer that shows nothing.
void fillWith(void* p, ShaderRef shader) {
    of(p).drew = true;
    if (!shader) return;
    Paint paint;
    paint.shader = std::move(shader);
    of(p).to.fill(paint);
}

Blend blendOf(hb_paint_composite_mode_t m) {
    switch (m) {
        case HB_PAINT_COMPOSITE_MODE_CLEAR: return Blend::Clear;
        case HB_PAINT_COMPOSITE_MODE_SRC: return Blend::Src;
        case HB_PAINT_COMPOSITE_MODE_DEST: return Blend::Dst;
        case HB_PAINT_COMPOSITE_MODE_SRC_OVER: return Blend::SrcOver;
        case HB_PAINT_COMPOSITE_MODE_DEST_OVER: return Blend::DstOver;
        case HB_PAINT_COMPOSITE_MODE_SRC_IN: return Blend::SrcIn;
        case HB_PAINT_COMPOSITE_MODE_DEST_IN: return Blend::DstIn;
        case HB_PAINT_COMPOSITE_MODE_SRC_OUT: return Blend::SrcOut;
        case HB_PAINT_COMPOSITE_MODE_DEST_OUT: return Blend::DstOut;
        case HB_PAINT_COMPOSITE_MODE_SRC_ATOP: return Blend::SrcATop;
        case HB_PAINT_COMPOSITE_MODE_DEST_ATOP: return Blend::DstATop;
        case HB_PAINT_COMPOSITE_MODE_XOR: return Blend::Xor;
        case HB_PAINT_COMPOSITE_MODE_PLUS: return Blend::Plus;
        case HB_PAINT_COMPOSITE_MODE_SCREEN: return Blend::Screen;
        case HB_PAINT_COMPOSITE_MODE_OVERLAY: return Blend::Overlay;
        case HB_PAINT_COMPOSITE_MODE_DARKEN: return Blend::Darken;
        case HB_PAINT_COMPOSITE_MODE_LIGHTEN: return Blend::Lighten;
        case HB_PAINT_COMPOSITE_MODE_COLOR_DODGE: return Blend::ColorDodge;
        case HB_PAINT_COMPOSITE_MODE_COLOR_BURN: return Blend::ColorBurn;
        case HB_PAINT_COMPOSITE_MODE_HARD_LIGHT: return Blend::HardLight;
        case HB_PAINT_COMPOSITE_MODE_SOFT_LIGHT: return Blend::SoftLight;
        case HB_PAINT_COMPOSITE_MODE_DIFFERENCE: return Blend::Difference;
        case HB_PAINT_COMPOSITE_MODE_EXCLUSION: return Blend::Exclusion;
        case HB_PAINT_COMPOSITE_MODE_MULTIPLY: return Blend::Multiply;
        case HB_PAINT_COMPOSITE_MODE_HSL_HUE: return Blend::Hue;
        case HB_PAINT_COMPOSITE_MODE_HSL_SATURATION: return Blend::Saturation;
        case HB_PAINT_COMPOSITE_MODE_HSL_COLOR: return Blend::Color;
        case HB_PAINT_COMPOSITE_MODE_HSL_LUMINOSITY: return Blend::Luminosity;
    }
    return Blend::SrcOver;
}

hb_draw_funcs_t* drawFuncs() {
    static hb_draw_funcs_t* const funcs = [] {
        hb_draw_funcs_t* f = hb_draw_funcs_create();
        hb_draw_funcs_set_move_to_func(
            f, [](hb_draw_funcs_t*, void* p, hb_draw_state_t*, float x, float y, void*) { static_cast<Path*>(p)->moveTo(x, y); },
            nullptr, nullptr);
        hb_draw_funcs_set_line_to_func(
            f, [](hb_draw_funcs_t*, void* p, hb_draw_state_t*, float x, float y, void*) { static_cast<Path*>(p)->lineTo(x, y); },
            nullptr, nullptr);
        hb_draw_funcs_set_quadratic_to_func(
            f,
            [](hb_draw_funcs_t*, void* p, hb_draw_state_t*, float a, float b, float x, float y, void*) {
                static_cast<Path*>(p)->quadTo({a, b}, {x, y});
            },
            nullptr, nullptr);
        hb_draw_funcs_set_cubic_to_func(
            f,
            [](hb_draw_funcs_t*, void* p, hb_draw_state_t*, float a, float b, float c, float d, float x, float y, void*) {
                static_cast<Path*>(p)->cubicTo({a, b}, {c, d}, {x, y});
            },
            nullptr, nullptr);
        hb_draw_funcs_set_close_path_func(
            f, [](hb_draw_funcs_t*, void* p, hb_draw_state_t*, void*) { static_cast<Path*>(p)->close(); }, nullptr, nullptr);
        hb_draw_funcs_make_immutable(f);
        return f;
    }();
    return funcs;
}

hb_paint_funcs_t* paintFuncs() {
    static hb_paint_funcs_t* const funcs = [] {
        hb_paint_funcs_t* f = hb_paint_funcs_create();
        hb_paint_funcs_set_push_transform_func(
            f,
            [](hb_paint_funcs_t*, void* p, float xx, float yx, float xy, float yy, float dx, float dy, void*) {
                of(p).to.save();
                of(p).to.concat({xx, yx, xy, yy, dx, dy});
            },
            nullptr, nullptr);
        hb_paint_funcs_set_pop_transform_func(
            f, [](hb_paint_funcs_t*, void* p, void*) { of(p).to.restore(); }, nullptr, nullptr);
        hb_paint_funcs_set_push_clip_glyph_func(
            f,
            [](hb_paint_funcs_t*, void* p, hb_codepoint_t glyph, hb_font_t* font, void*) {
                Path outline;
                hb_font_draw_glyph(font, glyph, drawFuncs(), &outline);
                of(p).to.save();
                of(p).to.clipPath(outline);
            },
            nullptr, nullptr);
        hb_paint_funcs_set_push_clip_rectangle_func(
            f,
            [](hb_paint_funcs_t*, void* p, float l, float t, float r, float b, void*) {
                of(p).to.save();
                of(p).to.clipRect(Rect{l, t, r, b}.sorted());
            },
            nullptr, nullptr);
        hb_paint_funcs_set_pop_clip_func(
            f, [](hb_paint_funcs_t*, void* p, void*) { of(p).to.restore(); }, nullptr, nullptr);
        hb_paint_funcs_set_color_func(
            f,
            [](hb_paint_funcs_t*, void* p, hb_bool_t, hb_color_t c, void*) {
                Paint paint;
                paint.color = colorOf(c);
                of(p).to.fill(paint);
                of(p).drew = true;
            },
            nullptr, nullptr);
        hb_paint_funcs_set_image_func(
            f,
            [](hb_paint_funcs_t*, void* p, hb_blob_t* blob, unsigned, unsigned, hb_tag_t format, float,
               hb_glyph_extents_t* e, void*) -> hb_bool_t {
                if (format != HB_PAINT_IMAGE_FORMAT_PNG || !e) return false;
                unsigned size = 0;
                const char* data = hb_blob_get_data(blob, &size);
                const ImageRef image = decodeImage(data, size);
                if (!image) return false;
                GlyphLayers& c = of(p).to;
                c.save();
                c.concat({1, 0, 0, -1, float(e->x_bearing), float(e->y_bearing)});
                c.drawImage(image, {0, 0, float(e->width), -float(e->height)});
                c.restore();
                of(p).drew = true;
                return true;
            },
            nullptr, nullptr);
        hb_paint_funcs_set_linear_gradient_func(
            f,
            [](hb_paint_funcs_t*, void* p, hb_color_line_t* l, float x0, float y0, float x1, float y1, float x2, float y2,
               void*) {
                const Line line = lineOf(l);
                // The colours run across the line from p0 to p2.
                const Point a{x0, y0}, b{x1 - x0, y1 - y0}, side{x2 - x0, y2 - y0};
                const float n = dot(side, side);
                const Point run = n > 0 ? b - side * (dot(b, side) / n) : b;
                // (p0, p1 and p2 on one line: no direction for them to run in.)
                if (dot(run, run) <= 1e-8f * dot(b, b)) return fillWith(p, nullptr);
                fillWith(p, Shader::linear(a + run * line.from, a + run * line.to, line.stops, line.tile));
            },
            nullptr, nullptr);
        hb_paint_funcs_set_radial_gradient_func(
            f,
            [](hb_paint_funcs_t*, void* p, hb_color_line_t* l, float x0, float y0, float r0, float x1, float y1, float r1,
               void*) {
                const Line line = lineOf(l);
                const Point a{x0, y0}, b{x1, y1};
                // (Stops outside 0 to 1 may have circles of a radius below 0: the
                // cone they are cut from is still the same.)
                fillWith(p, Shader::radial(lerp(a, b, line.from), r0 + (r1 - r0) * line.from, lerp(a, b, line.to),
                                           r0 + (r1 - r0) * line.to, line.stops, line.tile));
            },
            nullptr, nullptr);
        hb_paint_funcs_set_sweep_gradient_func(
            f,
            [](hb_paint_funcs_t*, void* p, hb_color_line_t* l, float x, float y, float start, float end, void*) {
                const Line line = lineOf(l);
                constexpr float kTurn = 6.2831853f;
                const float a = start / kTurn, b = end / kTurn;
                fillWith(p, Shader::sweep({x, y}, a + (b - a) * line.from, a + (b - a) * line.to, line.stops, line.tile));
            },
            nullptr, nullptr);
        hb_paint_funcs_set_push_group_func(
            f, [](hb_paint_funcs_t*, void* p, void*) { of(p).to.beginGroup(); }, nullptr, nullptr);
        hb_paint_funcs_set_pop_group_func(
            f,
            [](hb_paint_funcs_t*, void* p, hb_paint_composite_mode_t mode, void*) {
                of(p).to.endGroup(blendOf(mode));
            },
            nullptr, nullptr);
        hb_paint_funcs_set_custom_palette_color_func(
            f,
            [](hb_paint_funcs_t*, void* p, unsigned index, hb_color_t* color, void*) -> hb_bool_t {
                for (const auto& [at, c] : of(p).palette.colors)
                    if (at == index) return *color = colorFrom(c), true;
                return false;
            },
            nullptr, nullptr);
        hb_paint_funcs_make_immutable(f);
        return f;
    }();
    return funcs;
}

/// The glyph as the system draws it, enlarged where it is wanted larger than
/// any such font has it.
bool drawPicture(Canvas& canvas, const Font& font, uint16_t glyph, const Color& text) {
    const float size = std::clamp(std::ceil(font.size * canvas.toPixels().maxScale()), 1.0f, 256.0f);
    GlyphMask m;
    if (!font.face->mask(glyph, size, {}, {}, font.hint, m) || !m.color || m.bounds.empty()) return false;
    const int w = m.bounds.width(), h = m.bounds.height();
    const ImageRef image = Image::copy(m.pixels.data(), w, h, size_t(w) * 4, true);
    const int count = canvas.save();
    const float k = font.size / size;
    canvas.concat({k * font.scaleX, 0, k * font.skewX, k, 0, 0});
    Paint paint;
    paint.color = {1, 1, 1, text.a};
    canvas.drawImage(image, {0, 0, float(w), float(h)}, Rect::of(m.bounds), {Sampling::Filter::Linear, true}, paint);
    canvas.restoreToCount(count);
    return true;
}

} // namespace

bool drawColorGlyph(Canvas& canvas, const Font& font, uint16_t glyph, const Color& text) {
    if (!font.face || !font.face->colored()) return false;
    if (font.face->drawsColor(glyph)) return drawPicture(canvas, font, glyph, text);
    OnCanvas on(canvas);
    const int count = canvas.saveCount();
    const bool drawn = drawGlyphLayers(on, font, glyph, text, font.size * canvas.toPixels().maxScale());
    canvas.restoreToCount(count);
    return drawn;
}

bool drawGlyphLayers(GlyphLayers& to, const Font& font, uint16_t glyph, const Color& text, float pixels) {
    if (!font.face || !font.face->colored() || font.face->drawsColor(glyph)) return false;
    const int units = font.face->unitsPerEm();
    hb_font_t* hb = hb_font_create(font.face->harfbuzz());
    hb_font_set_scale(hb, units, units);
    const unsigned ppem = unsigned(std::clamp(pixels, 1.0f, 2000.0f));
    hb_font_set_ppem(hb, ppem, ppem);
    const std::vector<std::pair<uint32_t, float>> axes = font.face->axes();
    std::vector<hb_variation_t> at;
    for (const auto& [tag, value] : axes) at.push_back({tag, value});
    if (!at.empty()) hb_font_set_variations(hb, at.data(), unsigned(at.size()));

    to.save();
    const float k = font.size / float(units);
    to.concat({k * font.scaleX, 0, -k * font.skewX, -k, 0, 0});
    const Palette& palette = font.face->palette();
    Painter painter{to, palette};
    const bool drawn = hb_font_paint_glyph_or_fail(hb, glyph, paintFuncs(), &painter,
                                                   paletteIndex(font.face->harfbuzz(), palette.base), colorFrom(text));
    to.restore();
    hb_font_destroy(hb);
    return drawn && painter.drew;
}

} // namespace bro::gfx
