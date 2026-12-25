#pragma once

// A page's drawing, asked for as gfx::Canvas is and written as PDF operators.
// What PDF has no words for (a blur, most filters, perspective) is drawn by the CPU at print resolution, that part of the page and no more,
// and placed as a picture.
//
// Coordinates in the streams are the page's own: CSS px from its top left, y
// down; whoever places the content says how they become points.

#include "gfx/canvas.h"
#include "gfx/font.h"
#include "pdf/write/doc.h"
#include "pdf/write/fonts.h"
#include "pdf/write/images.h"
#include "pdf/write/tags.h"
#include "render/text_blob.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <vector>

namespace bro::pdf::write {

/// What every page of a document draws from.
struct Pool {
    Doc& doc;
    Fonts& fonts;
    Images& images;
    float dpi = 300;                      // of what becomes a picture
    std::map<std::string, int> objects;   // written once, by what they say

    struct ColourGlyph {
        bool coloured = false;
        bool layered = false;   // a form of its layers, not a picture
        int object = 0;
        gfx::Rect box;   // for a size of 1, y down
    };
    // By face, glyph, pixels to an em (0: its layers) and text colour.
    std::map<std::tuple<uint32_t, uint16_t, int, uint32_t>, ColourGlyph> colourGlyphs;
    // Pictures as a filter leaves them, by their ids and what it does.
    std::map<std::pair<uint64_t, std::string>, gfx::ImageRef> recoloured;

    int once(const std::string& body) {
        const auto [it, fresh] = objects.try_emplace(body, 0);
        if (fresh) it->second = doc.add(body);
        return it->second;
    }
    int onceStream(const std::string& dict, const std::string& data) {
        const auto [it, fresh] = objects.try_emplace(dict + "\n" + data, 0);
        if (fresh) it->second = doc.addStream(dict, data);
        return it->second;
    }
};

/// The text some glyphs of a blob stand for: `count` of them from `first`,
/// counted over all its runs.
struct GlyphText {
    size_t first = 0, count = 0;
    std::string text;
};

/// The name of a blend mode PDF has; null for the others.
const char* blendName(gfx::Blend b);

/// What colour filters make of a colour: matrices as gfx::Filter has them, one
/// after another.
struct Recolour {
    std::vector<std::array<float, 20>> steps;
    gfx::Color of(gfx::Color c) const;
};

class Painter {
public:
    /// `backdrops`: something on the page filters what lies under it, so what
    /// is drawn is also kept as pixels. `bleed`: how far past its edges the page
    /// is drawn.
    Painter(Pool& pool, float width, float height, bool backdrops, float bleed = 0);
    ~Painter();

    void save();
    void saveLayer(const gfx::Layer& layer);
    void restore();
    /// The same, for a layer whose blend is known only now. False when PDF has
    /// no such one.
    bool restoreAs(gfx::Blend b);
    int saveCount() const { return int(stack_.size()) + 1; }
    void restoreToCount(int count) { while (saveCount() > count) restore(); }

    const gfx::Matrix& matrix() const { return now_.matrix; }
    void setMatrix(const gfx::Matrix& m);
    void concat(const gfx::Matrix& m) { setMatrix(now_.matrix * m); }

    void clipPath(const gfx::Path& p, bool outside = false);
    void clipRect(const gfx::Rect& r);
    void clipRRect(const gfx::RRect& r, bool outside = false);
    /// Of the page, what the clip leaves at most.
    const gfx::Rect& clipBounds() const { return now_.clip; }

    void drawPath(const gfx::Path& path, const gfx::Paint& paint);
    void drawRect(const gfx::Rect& r, const gfx::Paint& paint);
    void drawRRect(const gfx::RRect& r, const gfx::Paint& paint);
    void drawAround(const gfx::RRect& r, const gfx::Paint& paint);
    void drawImage(const gfx::ImageRef& image, const gfx::Rect& src, const gfx::Rect& dst, gfx::Sampling sampling,
                   const gfx::Paint& paint);
    /// `texts` in order; glyphs of none are looked up in their font. `selectable`
    /// false: a mark only (a shadow of text drawn elsewhere).
    void drawText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y,
                  const gfx::Paint& paint, bool selectable = true);
    /// What lies under `box`, passed through the filter of `layer`.
    void drawBackdrop(const gfx::Layer& layer, const gfx::RRect& box);

    /// Text only where its baseline lies in [top, bottom) of the page.
    void keepLines(float top, float bottom) { lineTop_ = top, lineBottom_ = bottom; }

    /// Whether anything on the page wanted what `backdrops` keeps.
    bool wantedBackdrop() const { return wantedBackdrop_; }

    /// Every filter makes a picture. Without it those that only change colours
    /// or cast a shadow leave what they are of as vectors, which
    /// wantedPictures() says was wrong for something on the page.
    void drawFiltersAsPictures() { filtersAsPictures_ = true; }
    bool wantedPictures() const { return wantedPictures_; }

    /// Says from here on what is drawn, for a tagged PDF; without it nothing is
    /// marked. Everything is decoration until setSubject.
    void setTags(Tags* tags) { tags_ = tags; }
    /// What is drawn next, by its number in the tags; 0: decoration.
    void setSubject(int subject);

    struct Content {
        std::string operators;
        std::string resources;   // a dictionary
        std::vector<Mark> marks;
        struct Form {            // a group's object, with marks of its own
            int key = 0, object = 0;
            std::vector<Mark> marks;
        };
        std::vector<Form> forms;
    };
    /// Everything drawn, `over` (a form's object; 0: none) on top of it as the
    /// page's own decoration. Nothing may be drawn after.
    Content finish(int over = 0);

private:
    struct Ink {   // what the graphics state says now; nothing: not known
        std::optional<gfx::Color> fill, stroke;
        int state = 0;
    };
    struct Stream {
        std::string out;
        std::set<int> fonts, xobjects, states, shadings;
        Ink ink;
        bool blends = false;
        std::vector<int> masks;   // ExtGStates its content is seen through
        std::vector<Mark> marks;
        // The last mark: where in `out` it and what is in it begin, where it
        // ends, and whose it is.
        size_t markAt = 0, markFrom = 0, markEnd = 0;
        int marked = 0;
    };
    // What is drawn while one lives is one mark, of the subject given.
    class Marked {
    public:
        Marked(Painter& p, int subject) : p_(p) { p_.beginMark(subject); }
        ~Marked() { p_.endMark(); }
        Marked(const Marked&) = delete;
        Marked& operator=(const Marked&) = delete;

    private:
        Painter& p_;
    };
    struct State {
        gfx::Matrix matrix;
        gfx::Rect clip;
        bool open = false;        // its q is written
        Ink before;               // as it was then
        bool layer = false;       // closes one of streams_
        gfx::Layer how;
        std::shared_ptr<const Recolour> recolour;
    };
    // A part drawn as pixels: `scale` of them to a px, from (left, top) on.
    struct Raster {
        gfx::DisplayList list;
        std::unique_ptr<gfx::Canvas> canvas;
        gfx::Matrix base;
        float left = 0, top = 0, scale = 1;
        size_t level = 0;         // gone when the stack is back to this
        float alpha = 1;
        gfx::Blend blend = gfx::Blend::SrcOver;
        std::vector<int> subjects;   // elements drawn whole in it
        bool decoration = false;
    };
    struct Under {
        gfx::DisplayList list;
        std::unique_ptr<gfx::Canvas> canvas;
        std::vector<uint8_t> pixels;
        int width = 0, height = 0;
        float scale = 1;
        size_t mutedAbove = SIZE_MAX;   // a mask's content does not show
        gfx::Matrix base;
    };

    Stream& stream() { return streams_.back(); }
    std::string& out() { return streams_.back().out; }
    bool rastering() const { return raster_ != nullptr; }
    template <typename F> void mirror(F&& draw);

    // painter_marks.cpp
    void beginMark(int subject);
    void endMark();
    /// Marks a picture that is of several elements.
    void markRaster(Raster& r);

    // painter.cpp
    void openState();
    void clipTo(const gfx::Path& p, bool evenOdd);
    void useState(float alpha, gfx::Blend blend);
    void useFill(const gfx::Color& c);
    void useStroke(const gfx::Color& c);
    bool shows(const gfx::Rect& user) const;
    int form(Stream& s, const char* colourSpace = "/DeviceRGB");
    static std::string resourcesOf(const Stream& s);
    /// `shadow`: what goes under it.
    void closeLayer(const gfx::Layer& how, Raster* shadow);
    void draw(const gfx::Path& path, const gfx::Paint& paint);
    void strokePath(const gfx::Path& path, const gfx::Stroke& s);
    void placeImage(int object, const gfx::Matrix& unitToPage);

    // painter_picture.cpp
    std::unique_ptr<Raster> makeRaster(gfx::Rect part, float scale) const;
    void placeRaster(Raster& r);
    /// What `draw` draws within `part` of the page, as pixels.
    template <typename F> void picture(const gfx::Rect& part, float scale, const gfx::Paint& paint, F&& draw);
    float blurScale(float sigma) const;
    void startUnder();
    void drawUnder();

    // painter_filter.cpp
    /// Opens a filter's layer so that what is in it stays as it is, in other
    /// colours or with a shadow drawn beside it: `layer` without the filter.
    /// False: it takes a picture.
    bool keepsVectors(gfx::Layer& layer, const gfx::Rect& bounds);
    gfx::Paint inked(const gfx::Paint& paint);
    gfx::ImageRef inkedImage(const gfx::ImageRef& image);

    // painter_shading.cpp
    /// Fills the clip, of which `user` is all that counts.
    void shade(const gfx::Shader& shader, const gfx::Rect& user, float alpha, gfx::Blend blend);
    bool gradient(const gfx::Shader& shader, const gfx::Rect& user, float alpha, gfx::Blend blend);
    /// Fills the clip with a shading, seen through another (`coverage`, 0: none).
    void useShading(int shading, int coverage, const std::string& place, float alpha, gfx::Blend blend);
    // painter_conic.cpp
    bool conic(const gfx::Shader& shader, const gfx::Rect& user, float alpha, gfx::Blend blend);
    bool tiles(const gfx::Shader& shader, const gfx::Rect& user, float alpha, gfx::Blend blend);

    // painter_text.cpp
    enum class Show : uint8_t { Filled, Unseen };
    void showText(const render::TextBlob& blob, std::span<const GlyphText> texts, float x, float y, Show show,
                  const gfx::Paint& paint);

    // painter_glyph.cpp
    bool drawColourGlyph(const gfx::Font& font, uint16_t glyph, gfx::Point at, const gfx::Color& colour);
    const Pool::ColourGlyph& glyphLayers(const gfx::Font& font, uint16_t glyph, const gfx::Color& colour, uint32_t ink);
    const Pool::ColourGlyph& glyphPicture(const gfx::Font& font, uint16_t glyph, const gfx::Color& colour, uint32_t ink);

    Pool& pool_;
    float width_, height_;
    float bleed_ = 0;
    State now_;
    std::vector<State> stack_;
    std::vector<Stream> streams_;
    std::unique_ptr<Raster> raster_;
    std::unique_ptr<Raster> shadow_;   // drawn as well as the vectors that cast it
    std::unique_ptr<Under> under_;
    bool wantedBackdrop_ = false, wantedPictures_ = false, filtersAsPictures_ = false;
    Tags* tags_ = nullptr;
    int subject_ = 0;
    int marking_ = 0;             // Marked objects alive
    int masked_ = 0;              // mask layers open: nothing in one is content
    int nextMark_ = 0;
    std::vector<Content::Form> forms_;
    float lineTop_ = -1e30f, lineBottom_ = 1e30f;
};

template <typename F>
void Painter::mirror(F&& draw) {
    if (raster_) draw(*raster_->canvas);
    if (shadow_) draw(*shadow_->canvas);
    if (under_ && stack_.size() <= under_->mutedAbove) draw(*under_->canvas);
}

template <typename F>
void Painter::picture(const gfx::Rect& part, float scale, const gfx::Paint& paint, F&& draw) {
    std::unique_ptr<Raster> r = makeRaster(part.intersect(now_.clip), scale);
    if (!r) return;
    r->blend = paint.blend;
    r->canvas->setMatrix(r->base * now_.matrix);
    gfx::Paint plain = paint;
    plain.blend = gfx::Blend::SrcOver;
    draw(*r->canvas, plain);
    placeRaster(*r);
}

} // namespace bro::pdf::write
