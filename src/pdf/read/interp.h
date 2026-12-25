#pragma once

// Runs a page's contents: draws them through a gfx::Canvas, notes the text and
// the ruled lines as they go by, or both. Its forms, patterns, masks and Type 3
// glyphs are contents too, and run the same way.

#include "gfx/canvas.h"
#include "pdf/read/color.h"
#include "pdf/read/font.h"

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::pdf::read {

/// Text as it was put on the page, in points from the upright page's top left.
struct Glyph {
    std::u32string text;
    gfx::Point at;            // on the baseline, where it begins
    gfx::Point along;         // which way the line goes: of length 1
    float width = 0;          // along the line
    float size = 0;           // of the font, as shown
    float ascent = 0, descent = 0;   // from the baseline, the latter below 0
    int font = -1;            // in Collected::fonts
    bool hidden = false;      // drawn invisibly, as behind a scan
    int mark = -1;            // in Collected::marks; kArtifact; or -1 for none
};

/// The mark of what is not part of what a tagged page says.
constexpr int kArtifact = -2;

/// A part of the contents that the document's tags refer to.
struct Mark {
    int stream = 0;           // the form it is in, by its object; 0 for the page's own contents
    int id = 0;
    bool drawn = false;       // `box` is around what is drawn in it, text apart
    gfx::Rect box;
};

struct Collected {
    struct FontUse {
        const Font* font;     // to know it by
        std::string name;
        bool bold = false, italic = false;
    };
    struct Picture {
        gfx::Rect box;
        int width = 0, height = 0;   // of its own pixels
    };
    std::vector<Glyph> glyphs;
    std::vector<FontUse> fonts;
    std::vector<gfx::Rect> rules;    // thin boxes and lines, upright or level: a table's lines
    std::vector<Picture> pictures;
    std::vector<gfx::Rect> drawings; // around each path that is painted
    std::vector<Mark> marks;
};

struct Vectors;   // vectors.h

class Interpreter {
public:
    /// `canvas` may be null (nothing is drawn), and so may `collected`. `view`
    /// leads from the page's points to the canvas's pixels.
    Interpreter(Document& doc, const Page& page, gfx::Canvas* canvas, const gfx::Matrix& view, Collected* collected);
    ~Interpreter();

    void contents();
    /// The appearances of its annotations, and of form fields that have a value and none.
    void annotations();
    /// Whether inks printed over others show them through, as on a press. It is
    /// so without being told in a document that is made for one (PDF/X).
    void overprint(bool shown) { overprint_ = shown; }
    /// Leaves the page's text out of what is drawn.
    void withoutText() { textless_ = true; }
    /// Notes what is drawn as shapes and letters too. It takes a canvas, whose
    /// pixels say how fine pictures are to be, and a `collected` for the letters.
    void record(Vectors* vectors) { vectors_ = vectors; }

private:
    struct Mask {
        Object dict;
        gfx::Matrix ctm;
        gfx::ImageRef image;
        bool made = false;
        int number = -1;        // in Vectors::masks
    };
    struct Ink {
        ColorSpaceRef space = ColorSpace::device(ColorSpace::Kind::Gray);
        std::array<float, kMostComponents> c{};
        gfx::Color rgb{0, 0, 0, 1};
        Object pattern;
    };
    struct State {
        gfx::Matrix ctm;        // to the page's points
        Ink fill, line;
        float fillAlpha = 1, lineAlpha = 1;
        gfx::Blend blend = gfx::Blend::SrcOver;
        std::shared_ptr<Mask> mask;
        gfx::Stroke stroke{1, 10};
        std::shared_ptr<Font> font;
        float size = 1, charSpace = 0, wordSpace = 0, across = 1, leading = 0, rise = 0;
        int mode = 0;
        Rendering how;
        bool overFill = false, overLine = false;   // it is printed over what is there
        int overMode = 0;
        int clip = -1;          // in Vectors::clips
    };
    struct Marked {
        bool hides = false;
        bool actual = false;    // has a text of its own for what is in it
        std::u32string text;
        size_t from = 0;        // the first glyph in it
        int outer = -1;         // mark_ around it
    };
    struct Cell {               // a tiling pattern's, drawn
        int num;
        gfx::Matrix toPixels;
        gfx::Color color;
        gfx::ImageRef image;
    };

    // interp.cpp
    void run(const Bytes& code, const Object& resources);
    void operate(const std::string& op, std::vector<Object>& a, const Object& resources);
    bool inlineImage(Parser& in, const Bytes& code, const Object& resources);
    void pushState();
    void popState();
    void graphicsState(const Object& gs, const Object& resources);
    void xobject(const Object& o, const Object& resources);
    void form(const Object& o, const Object& resources, const gfx::Matrix& before);
    void beginMarked(const std::vector<Object>& a, const Object& resources, bool named);
    void endMarked();
    bool layerHidden(const Object& oc);
    void fieldAppearance(const Object& widget, const gfx::Rect& box);

    // interp_text.cpp
    void textOperator(const std::string& op, const std::vector<Object>& a, const Object& resources);
    void showText(const std::string& s, const Object& resources);
    void showGlyph(const Font::Char& c, const Object& resources, gfx::Path& run);
    void endText();
    std::shared_ptr<Font> fontOf(const Object& dict);
    void note(const Font::Char& c, const gfx::Matrix& place, float advance);

    // interp_paint.cpp
    void setSpace(Ink& ink, const Object& name, const Object& resources);
    void setColour(Ink& ink, const std::vector<Object>& a, const Object& resources);
    void setDevice(Ink& ink, ColorSpace::Kind kind, const std::vector<Object>& a, const Object& resources);
    /// How colours are shown from here on.
    void setRendering(const Rendering& how);
    /// How a mark in `ink` is mixed: one that leaves inks alone darkens what is there.
    gfx::Blend mixing(const Ink& ink, bool over) const;
    void finishPath(bool fill, bool stroke, gfx::FillRule rule);
    void fillPath(const gfx::Path& p, const Object& resources);
    void strokePath(const gfx::Path& p, const Object& resources);
    void paint(const gfx::Path& p, const Ink& ink, float alpha, const gfx::Stroke* stroke);
    bool tiled(const gfx::Path& p, const Ink& ink, const Object& pattern, gfx::Paint& paint, bool& done);
    void shade(const Object& shading, const Object& resources);
    void image(const Object& o, const Object& resources);
    void masked(const std::function<void(gfx::Blend)>& draw);
    gfx::ImageRef maskImage(Mask& m);
    /// What `draw` draws, on a canvas of its own.
    gfx::ImageRef raster(int w, int h, const gfx::Matrix& view, const gfx::Color* under, const std::function<void()>& draw);
    // For vectors_, each of which does nothing without them.
    void recordClip(const gfx::Path& p, const gfx::Matrix& toPoints);
    void recordPath(const gfx::Path& p, const gfx::Paint& paint);
    void recordPicture(const gfx::ImageRef& image);
    void recordGroup(float alpha, gfx::Blend blend);
    void recordGroupEnd();
    int maskNumber();
    void noteRules(const gfx::Path& p, bool stroked, bool paper);
    /// Something other than text is drawn there, in points.
    void noteDrawn(const gfx::Rect& r);

    bool drawing() const { return canvas_ && !hidden_; }
    void toCanvas() { if (canvas_) canvas_->setMatrix(view_ * s_.ctm); }

    Document& doc_;
    const Page& page_;
    gfx::Canvas* canvas_;
    gfx::Matrix view_;
    Collected* collected_;
    State s_;
    std::vector<State> stack_;
    size_t floor_ = 0;          // of stack_: what the contents being run may not pop
    gfx::Matrix parent_;        // the ctm the contents began with: patterns are laid out in it
    gfx::Path path_;            // in user space
    std::optional<gfx::FillRule> clip_;   // W, which waits for the path to be painted
    gfx::Matrix tm_, lm_;
    gfx::Path textClip_;        // in points
    std::vector<Marked> marked_;
    int hidden_ = 0;
    int depth_ = 0;
    int fixedInk_ = 0;          // within what takes its colour from outside
    std::vector<Cell> cells_;
    std::vector<std::pair<Object, std::shared_ptr<Font>>> unnumbered_;   // fonts written where they are used
    std::vector<std::shared_ptr<Font>> kept_;   // those noted, so that no other has their address
    std::unordered_map<int, bool> layers_;   // optional content groups: hidden?
    bool layersRead_ = false;
    bool overprint_ = false;
    bool textless_ = false;
    Vectors* vectors_ = nullptr;
    int stream_ = 0;            // the form being run, by its object
    int mark_ = -1;             // what is noted now is in: see Glyph::mark
};

inline float number(const std::vector<Object>& a, size_t i, float other = 0) {
    return i < a.size() ? static_cast<float>(std::clamp(a[i].number(other), -1e9, 1e9)) : other;
}

} // namespace bro::pdf::read
