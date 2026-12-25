#pragma once

// Features in memory: every vertex of a layer in one array, cut into parts (some
// points, a line, a polygon's outline, one of its holes) and the parts into
// features, with the properties in columns beside them. A geometry is a run of
// parts of any kinds, so a collection needs nothing of its own.
//
// Rings are kept without their closing vertex. An outline's holes follow it.
// Errors in this module are std::runtime_error with a sentence to show.

#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::geo {

inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kRad = kPi / 180.0;
inline constexpr double kDeg = 180.0 / kPi;
inline constexpr double kInf = std::numeric_limits<double>::infinity();
inline constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
/// The mean radius of the Earth in metres, which lengths and areas are of.
inline constexpr double kEarth = 6371008.8;

struct Pt {
    double x = 0, y = 0;
    friend bool operator==(const Pt& a, const Pt& b) { return a.x == b.x && a.y == b.y; }
};

struct Box {
    double x0 = kInf, y0 = kInf, x1 = -kInf, y1 = -kInf;
    void add(Pt p) {
        if (p.x < x0) x0 = p.x;
        if (p.x > x1) x1 = p.x;
        if (p.y < y0) y0 = p.y;
        if (p.y > y1) y1 = p.y;
    }
    void add(const Box& b) {
        if (b.empty()) return;
        add(Pt{b.x0, b.y0});
        add(Pt{b.x1, b.y1});
    }
    bool empty() const { return !(x0 <= x1); }
    bool meets(const Box& b) const { return x0 <= b.x1 && b.x0 <= x1 && y0 <= b.y1 && b.y0 <= y1; }
    bool holds(Pt p) const { return p.x >= x0 && p.x <= x1 && p.y >= y0 && p.y <= y1; }
    Pt middle() const { return {(x0 + x1) / 2, (y0 + y1) / 2}; }
};

enum class Part : uint8_t { Points, Line, Outer, Hole };

/// One property of one feature.
struct Cell {
    enum Kind : uint8_t { Null, Number, Bool, Text, Json };
    Kind kind = Null;
    double num = 0;
    std::string text;

    static Cell number(double v) { return {std::isnan(v) ? Null : Number, v, {}}; }
    static Cell boolean(bool v) { return {Bool, v ? 1.0 : 0.0, {}}; }
    static Cell string(std::string s) { return {Text, 0, std::move(s)}; }
    static Cell json(std::string s) { return {Json, 0, std::move(s)}; }
};

/// A property of every feature: nine bytes each, with equal texts kept once.
class Column {
public:
    std::string name;

    size_t size() const { return kind_.size(); }
    Cell::Kind kind(size_t i) const { return static_cast<Cell::Kind>(kind_[i]); }
    double num(size_t i) const { return val_[i]; }
    const std::string& text(size_t i) const { return pool_[static_cast<size_t>(val_[i])]; }
    Cell at(size_t i) const {
        const Cell::Kind k = kind(i);
        return k >= Cell::Text ? Cell{k, 0, text(i)} : Cell{k, val_[i], {}};
    }
    void push(const Cell& c) {
        kind_.push_back(c.kind);
        val_.push_back(value(c));
    }
    void set(size_t i, const Cell& c) {
        kind_[i] = c.kind;
        val_[i] = value(c);
    }
    void pad(size_t n) {
        kind_.resize(n, Cell::Null);
        val_.resize(n, 0);
    }
    /// The kind all cells that are not null share; Json when they differ, Null
    /// when there is none.
    Cell::Kind common() const {
        Cell::Kind k = Cell::Null;
        for (const uint8_t c : kind_) {
            if (c == Cell::Null) continue;
            if (k == Cell::Null) k = static_cast<Cell::Kind>(c);
            else if (k != c) return Cell::Json;
        }
        return k;
    }
    size_t bytes() const {
        size_t n = kind_.size() * 9;
        for (const std::string& s : pool_) n += s.size() * 2 + 64;
        return n;
    }

private:
    double value(const Cell& c) {
        if (c.kind < Cell::Text) return c.num;
        const auto [it, added] = ids_.try_emplace(c.text, static_cast<uint32_t>(pool_.size()));
        if (added) pool_.push_back(c.text);
        return it->second;
    }

    std::vector<uint8_t> kind_;
    std::vector<double> val_;  // the number, or the text's place in pool_
    std::vector<std::string> pool_;
    std::unordered_map<std::string, uint32_t> ids_;
};

class Layer {
public:
    std::string name;
    int epsg = 4326;  // 0: a plane of its own
    std::vector<Pt> pts;
    std::vector<double> z;  // empty, or one for each vertex (NaN: none)
    std::vector<uint32_t> partAt{0};
    std::vector<Part> kinds;
    std::vector<uint32_t> featAt{0};
    std::vector<Column> cols;

    size_t size() const { return featAt.size() - 1; }
    size_t firstPart(size_t f) const { return featAt[f]; }
    size_t endPart(size_t f) const { return featAt[f + 1]; }
    std::span<const Pt> part(size_t p) const {
        return std::span<const Pt>(pts).subspan(partAt[p], partAt[p + 1] - partAt[p]);
    }
    /// Longitudes and latitudes in degrees.
    bool geographic() const { return epsg == 4326 || epsg == 4269 || epsg == 4258 || epsg == 4277; }
    Box box(size_t f) const;
    Box box() const;
    /// GeoJSON's name for a feature's geometry; "" for one without.
    const char* type(size_t f) const;
    const Column* find(std::string_view column) const;
    size_t bytes() const;

    // ---- building, a feature at a time ------------------------------------------

    void point(Pt p, double zv = kNaN);
    void points(std::span<const Pt> ps) { for (const Pt& p : ps) point(p); }
    /// Ends the part the last points are of. One with too few of them is dropped
    /// (false).
    bool closePart(Part kind);
    void add(Part kind, std::span<const Pt> ps) { points(ps); closePart(kind); }
    /// A property of the feature being built.
    void cell(std::string_view column, const Cell& c);
    /// The feature being built has a value for the column.
    bool hasCell(std::string_view column) const;
    void closeFeature();

    /// No features, with this one's columns and coordinate system.
    Layer shell() const;
    /// A part, or all properties, of a layer's onto the feature being built.
    void copyPart(const Layer& from, size_t p);
    void copyCells(const Layer& from, size_t f, const std::string& prefix = {});
    void copyFeature(const Layer& from, size_t f);
    Layer select(std::span<const uint32_t> features) const;

private:
    Column& column(std::string_view name);
    size_t cursor_ = 0;
};

/// Twice the signed area is positive for counterclockwise (y up).
double ringArea(std::span<const Pt> ring);
/// Inside by the crossings rule; a point on the border is either.
bool ringHolds(std::span<const Pt> ring, Pt p);
/// A point against a feature's polygons.
bool featureHolds(const Layer& l, size_t f, Pt p);
/// Rings as polygons: counterclockwise ones are outlines, clockwise ones holes of
/// the smallest outline about them. Adds the parts to the feature being built.
void nestRings(Layer& out, std::vector<std::vector<Pt>> rings);

/// A number for text: `digits` after the point at most, or as many as it takes
/// when negative.
void putNumber(std::string& out, double v, int digits);

[[noreturn]] inline void fail(const std::string& why) { throw std::runtime_error(why); }

}  // namespace bro::geo
