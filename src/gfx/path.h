#pragma once

// Outlines: lines, quadratic and cubic curves in contours. Circles and arcs are
// cubics, one for every eighth of a turn, which are within 5e-6 of the radius.
//
// What stands in for a Path everywhere (canvas paths, SVG, glyph outlines) is
// this one mutable value; the functions beside it read it: bounds, containment,
// SVG path data, strokes, dashes and lengths.

#include "gfx/geometry.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bro::gfx {

enum class FillRule : uint8_t { NonZero, EvenOdd };

class Path {
public:
    enum class Verb : uint8_t { Move, Line, Quad, Cubic, Close };   // taking 1, 1, 2, 3, 0 points

    FillRule rule = FillRule::NonZero;

    bool empty() const { return verbs_.empty(); }
    std::span<const Verb> verbs() const { return verbs_; }
    std::span<const Point> points() const { return points_; }
    std::optional<Point> lastPoint() const {
        return points_.empty() ? std::nullopt : std::optional<Point>(points_.back());
    }
    void clear() { verbs_.clear(); points_.clear(); start_ = {}; }

    Path& moveTo(Point p);
    Path& lineTo(Point p);
    Path& quadTo(Point c, Point p);
    Path& cubicTo(Point c1, Point c2, Point p);
    Path& close();
    Path& moveTo(float x, float y) { return moveTo(Point{x, y}); }
    Path& lineTo(float x, float y) { return lineTo(Point{x, y}); }

    Path& addRect(const Rect& r);
    Path& addRRect(const RRect& r);
    /// Starts at the right-hand middle.
    Path& addOval(const Rect& r, bool counterClockwise = false);
    Path& addPolygon(std::span<const Point> points, bool closed);
    /// `p` mapped by `m`; `extend` joins its first contour to the open one.
    Path& addPath(const Path& p, const Matrix& m = {}, bool extend = false);

    /// Part of the ellipse in `oval`, from `start` for `sweep` radians
    /// (clockwise on the screen), joined by a line.
    Path& arc(const Rect& oval, float start, float sweep);
    /// Canvas 2D's arcTo: the circle of `radius` touching the lines from the
    /// last point to `p1` and on to `p2`.
    Path& arcTo(Point p1, Point p2, float radius);
    /// SVG's A command; `rotation` in degrees.
    Path& svgArcTo(Point radii, float rotation, bool large, bool sweep, Point to);

    Path transformed(const Matrix& m) const;

    /// Of the control points, or of the curves themselves.
    Rect controlBounds() const;
    Rect bounds() const;
    bool contains(Point p) const;
    bool finite() const;

private:
    void open();   // after a close or at the start, a segment begins where the last contour did

    std::vector<Verb> verbs_;
    std::vector<Point> points_;
    Point start_;
};

/// SVG path data as it is drawn: up to its first error, or nothing where that
/// is at the start.
std::optional<Path> parseSvgPath(std::string_view d);
/// The same, but nothing where there is an error anywhere: a CSS path().
std::optional<Path> wholeSvgPath(std::string_view d);
/// One command of path data as it was written: its letter in upper case, where
/// it ends, and how many verbs the path has by then. An arc is several verbs, a
/// second Z in a row none.
struct SvgCommand {
    char op = 0;
    Point at;
    size_t verbs = 0;
};
/// Adds the path to `out` up to the first error; false if there is one.
bool readSvgPath(std::string_view d, Path& out, std::vector<SvgCommand>* commands = nullptr);
std::string toSvgPath(const Path& p);

/// `p` with every place it covers wound once, whatever its fill rule: what a
/// path filled by EvenOdd becomes to be joined with others under NonZero.
Path simplified(const Path& p);

// ---- Polylines -------------------------------------------------------------

/// A contour as line segments. `corner[k]` says that point k is a corner of the
/// path itself rather than a point along a curve.
struct Polyline {
    std::vector<Point> points;
    std::vector<uint8_t> corner;
    bool closed = false;
};

/// How far a line may stray from the curve it stands for, in pixels.
inline constexpr float kFlat = 0.025f;

/// The path mapped by `m` in line segments no further than `tolerance` from the
/// curves. `strokeRadius` is that of the stroke that will follow it (in mapped
/// units), whose edge is then as true. What lies behind the eye of a
/// perspective is cut off.
std::vector<Polyline> flatten(const Path& p, const Matrix& m, float tolerance, float strokeRadius = 0);

struct Stroke {
    enum class Cap : uint8_t { Butt, Round, Square };
    enum class Join : uint8_t { Miter, Round, Bevel };
    float width = 1;
    float miterLimit = 4;
    Cap cap = Cap::Butt;
    Join join = Join::Miter;
    std::vector<float> dash;   // on, off, ...: an even count, or none
    float dashOffset = 0;
};

/// The outline of the stroke, to be filled NonZero. `scale` is how much it will
/// be enlarged when drawn.
Path strokeOutline(const Path& p, const Stroke& s, float scale = 1);

/// Lengths along a path's first contour (SVG's textPath), or along them all.
class PathMeasure {
public:
    explicit PathMeasure(const Path& p, float tolerance = 0.01f, bool allContours = false);
    float length() const { return lengths_.empty() ? 0 : lengths_.back(); }
    /// The place `distance` along and the unit direction there.
    bool at(float distance, Point& pos, Point& tangent) const;

private:
    std::vector<Point> points_;
    std::vector<float> lengths_;
};

} // namespace bro::gfx
