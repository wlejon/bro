#pragma once

// A Lottie (Bodymovin) animation: compositions of layers, their shapes, and the
// tracks their numbers follow. Read by parse.cpp, drawn by draw.cpp. A model
// does not change while it is drawn, so any thread may draw one; edits
// (edit.cpp) are made on a copy.
//
// Times are frames of the composition they are in.

#include "gfx/canvas.h"

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bro::lottie {

using gfx::Color;
using gfx::Matrix;
using gfx::Point;

/// The curve between two keyframes: cubic-bezier(x1, y1, x2, y2).
struct Ease {
    float x1 = 0, y1 = 0, x2 = 1, y2 = 1;
    bool linear() const { return x1 == y1 && x2 == y2; }
    float at(float t) const;
};

/// Where time `frame` falls among keyframes.
struct KeyTime {
    float t = 0;
    bool hold = false;
};
struct Span {
    size_t key = 0;
    float part = 0;   // 0..1 between key and the next; 0 before the first and past the last
};
Span spanAt(const std::vector<KeyTime>& keys, float frame);

/// Numbers over time, `dims` of them at once.
struct Track {
    int dims = 0;                 // 0: not in the file
    std::vector<float> from;      // dims for each key, or once where nothing moves
    std::vector<float> to;        // what each key goes to
    std::vector<KeyTime> keys;
    std::vector<Ease> ease;       // easeDims for each key
    int easeDims = 1;

    /// The way a position takes between two keys that is not straight: the
    /// curve's points an equal distance apart.
    struct Way {
        std::vector<Point> points;
    };
    std::vector<Way> ways;        // for each key, or none

    bool present() const { return dims > 0; }
    bool moves() const { return !keys.empty(); }
    void set(std::initializer_list<float> v);
    /// `n` numbers; those the track does not have are left as they are.
    void at(float frame, float* out, int n) const;
    float one(float frame, float otherwise = 0) const {
        at(frame, &otherwise, 1);
        return otherwise;
    }
    Point point(float frame, Point otherwise = {}) const {
        float v[2] = {otherwise.x, otherwise.y};
        at(frame, v, 2);
        return {v[0], v[1]};
    }
    Color color(float frame) const {
        float v[4] = {0, 0, 0, 1};
        at(frame, v, 4);
        return {v[0], v[1], v[2], v[3]};
    }
    /// The direction a position moves in, in radians.
    float heading(float frame) const;
};

/// One contour as cubics: a start, then two controls and an end for each. A
/// closed one ends where it started.
struct Curve {
    std::vector<Point> pts;
    bool closed = false;
    size_t segments() const { return pts.empty() ? 0 : (pts.size() - 1) / 3; }
};

/// A path over time.
struct PathTrack {
    std::vector<Curve> from, to;
    std::vector<KeyTime> keys;
    std::vector<Ease> ease;
    bool present() const { return !from.empty(); }
    bool moves() const { return !keys.empty(); }
    Curve at(float frame) const;
};

struct Transform {
    Track anchor, position, x, y, scale, rotation, opacity, skew, skewAxis;
    bool split = false;           // x and y instead of position
    bool moves() const;
    /// `orient`: turned to where it is going.
    Matrix at(float frame, bool orient = false) const;
    float alpha(float frame) const;
};

struct Item {
    enum class Kind : uint8_t {
        Group, Rect, Ellipse, Star, Polygon, Path,
        Fill, Stroke, GradientFill, GradientStroke,
        Trim, Repeater, Round, Merge, Bloat, Offset, ZigZag, Twist,
    };
    Kind kind = Kind::Group;
    bool hidden = false;
    bool reversed = false;
    std::string name;

    std::vector<Item> items;      // Group
    Transform transform;          // Group, Repeater

    // Rect: a position, b size, c radius. Ellipse: a, b. Star, Polygon: a
    // position, b points, c turn, d outer radius, e its roundness, f inner
    // radius, g its roundness. Paints: a colour, b opacity, c width.
    // Gradients: d start, e end, f highlight's length, g its angle. Trim: a
    // start, b end, c offset. Repeater: a copies, b offset, c and d the first's
    // and the last's opacity. Round, Bloat: a the amount. Offset: a the amount,
    // b the limit of a mitre. ZigZag: a size, b ridges. Twist: a angle, b centre.
    Track a, b, c, d, e, f, g;
    PathTrack path;

    gfx::FillRule rule = gfx::FillRule::NonZero;
    gfx::Blend blend = gfx::Blend::SrcOver;
    gfx::Stroke stroke;           // cap, join and limit
    std::vector<Track> dashes;    // on, off, ...
    Track dashOffset;
    Track stops;                  // place, r, g, b for each, then place, alpha
    int colours = 0;              // of them
    bool radial = false;
    int mode = 0;                 // Trim: 2 all paths as one; Repeater: 2 below; Merge: 1..5; ZigZag: 2 smooth

    bool paints() const { return kind >= Kind::Fill && kind <= Kind::GradientStroke; }
};

struct Mask {
    enum class Mode : uint8_t { None, Add, Subtract, Intersect, Lighten, Darken, Difference };
    Mode mode = Mode::Add;
    bool inverted = false;
    PathTrack path;
    Track opacity, expansion, feather;
};

struct Effect {
    enum class Kind : uint8_t { Blur, Shadow, Tint, Fill, Tritone };
    Kind kind = Kind::Blur;
    std::vector<Track> values;    // in the order After Effects lists them
};

// ---- text -------------------------------------------------------------------

/// A character with its outline from its own origin on the baseline.
struct Glyph {
    std::string text;
    gfx::Path path;
    float advance = 0;
    bool space = false;
};

struct TextDoc {
    std::string text;
    std::string font;             // its name in the file's list
    float size = 12;
    int justify = 0;              // 0 left, 1 right, 2 centre
    float tracking = 0;           // thousandths of an em
    float lineHeight = 0;
    float shift = 0;              // of the baseline, up
    bool caps = false;
    std::optional<Color> fill, stroke;
    float strokeWidth = 0;
    bool strokeOver = false;
    std::optional<gfx::Rect> box;
    // Worked out by layText().
    std::vector<std::vector<Glyph>> lines;
};

struct Selector {
    bool present = false;
    bool percent = true;
    int based = 1;                // 1 characters, 2 those but spaces, 3 words, 4 lines
    int shape = 1;                // square, ramp up, ramp down, triangle, round, smooth
    bool random = false;
    Track start, end, offset, amount, easeHigh, easeLow;
};

struct Animator {
    Selector selector;
    Track position, anchor, scale, rotation, opacity, fill, stroke, strokeWidth, tracking, skew, skewAxis;
};

struct Text {
    std::vector<KeyTime> keys;    // held from one to the next
    std::vector<TextDoc> docs;
    std::vector<Animator> animators;
    int grouping = 1;             // what turns and grows about its own middle: 1 character, 2 word, 3 line, 4 all
    Track alignment;
    int along = -1;               // the mask whose path it runs on
    bool reversed = false, upright = false;
    Track firstMargin;
};

struct Font {
    std::string name, family, style;
    int weight = 400;
    bool italic = false;
    float ascent = 75;            // hundredths of an em
};

/// A glyph the file brings.
struct Character {
    std::string text, family, style;
    float size = 100, width = 0;
    gfx::Path path;
};

// ---- layers -----------------------------------------------------------------

struct Layer {
    enum class Kind : uint8_t { Comp, Solid, Image, Null, Shapes, Text };
    enum class Matte : uint8_t { None, Alpha, AlphaInverted, Luma, LumaInverted };
    Kind kind = Kind::Null;
    std::string name;
    int index = -1, parent = -1;  // the file's numbers
    int parentAt = -1;            // places in the composition
    int matteAt = -1;
    bool hidden = false;
    bool matteSource = false;     // shows only through what it mattes
    bool orient = false;
    float in = 0, out = 0, start = 0, stretch = 1;
    gfx::Blend blend = gfx::Blend::SrcOver;
    Matte matte = Matte::None;
    Transform transform;
    std::vector<Mask> masks;
    std::vector<Effect> effects;

    int ref = -1;                 // Comp: in comps; Image: in images
    float width = 0, height = 0;  // Comp, Solid
    Track remap;                  // Comp: seconds
    Color color;                  // Solid
    std::vector<Item> items;      // Shapes
    std::shared_ptr<const struct Drawn> still;  // the shapes, where none of them move
    Text text;
};

struct Comp {
    std::string id;
    std::vector<Layer> layers;
};

struct Picture {
    std::string id;
    float width = 0, height = 0;
    gfx::ImageRef image;
};

struct Marker {
    std::string name;
    float start = 0, duration = 0;
};

struct Animation {
    std::string name, version;
    float width = 0, height = 0, rate = 60, in = 0, out = 0;
    std::vector<Comp> comps;      // the first is the animation's own
    std::vector<Picture> images;
    std::vector<Marker> markers;
    std::vector<Font> fonts;
    std::vector<Character> characters;
    /// What the file asks for that is not drawn, once each, as sentences.
    std::vector<std::string> unsupported;

    const Font* font(const std::string& name) const;
};

/// What reading an animation needs of the outside.
struct Outside {
    /// A picture by its address: a data: URL, or as the file names it.
    std::function<gfx::ImageRef(const std::string& src)> picture;
    /// `text` in a font, a character at a time.
    std::function<std::vector<Glyph>(std::string_view text, const Font& font, float size)> shape;
};

/// Null and `error` for what is no animation.
std::shared_ptr<Animation> parse(std::string_view json, const Outside& outside, std::string& error);

/// Lines for `doc`, from the file's own characters or `outside`'s.
void layText(const Animation& a, TextDoc& doc, const Outside& outside);

// ---- shapes (curve.cpp, shapes.cpp) ------------------------------------------

Curve rectCurve(Point centre, Point size, float radius);
Curve ellipseCurve(Point centre, Point size);
Curve starCurve(Point centre, float points, float turn, float outer, float outerRound, float inner, float innerRound);
Curve polygonCurve(Point centre, float points, float turn, float radius, float roundness);
void reverse(Curve& c);
void roundCorners(Curve& c, float radius);
void bloat(Curve& c, float amount);
float lengthOf(const Curve& c);
/// The part from `from` to `to`, distances along it; past the end of a closed
/// one it goes round again.
Curve cut(const Curve& c, float from, float to);
void append(gfx::Path& to, const Curve& c, const Matrix& m);

struct Outline {
    std::vector<Curve> curves;
    Matrix at;                    // to the layer
    struct Clip {
        gfx::Path path;           // in the layer
        bool outside;
    };
    std::vector<Clip> clips;
    bool evenOdd = false;
    bool gone = false;            // merged into another
};
struct Painted {
    const Item* paint = nullptr;
    Matrix at;
    float alpha = 1;
    std::vector<uint32_t> outlines;
};
/// The shapes of a layer at a time, what is on top first.
struct Drawn {
    std::vector<Outline> outlines;
    std::vector<Painted> paints;
};
Drawn shapesAt(const std::vector<Item>& items, float frame);
bool moves(const std::vector<Item>& items);
void drawShapes(gfx::Canvas& c, const Drawn& d, float frame, float alpha);

void drawText(gfx::Canvas& c, const Animation& a, const Layer& layer, float frame, float alpha);

/// Shapes that do not move worked out once: after parsing and after an edit.
void settle(Animation& a);

/// The animation at `frame`, in its own units from the canvas's origin.
void draw(gfx::Canvas& c, const Animation& a, float frame);

// ---- edits (edit.cpp) ---------------------------------------------------------

/// A colour or a text the file holds, and where: the names of the layer, its
/// groups and the paint, from the outside in.
struct Named {
    std::vector<std::string> path;
    std::string kind;             // fill, stroke, gradient, solid, text
    std::vector<Color> colours;
    std::string text;
};
std::vector<Named> named(const Animation& a);
/// `where` names what to change: names in order with `/` between, others
/// allowed in between, `*` for any; empty is all. `which`: fill, stroke or
/// empty for both. The number changed.
int setColour(Animation& a, std::string_view where, const Color& colour, std::string_view which);
/// Every colour that is `from` made `to`, gradients' too.
int swapColour(Animation& a, const Color& from, const Color& to);
int setText(Animation& a, std::string_view where, const std::string& text, const Outside& outside);
int setHidden(Animation& a, std::string_view where, bool hidden);

}  // namespace bro::lottie
