#pragma once

// Where names go on a map: beside points, along lines and within areas, each only
// where none that came before is. Everything is in pixels, y down.

#include "geo/path.h"

#include <optional>

namespace bro::geo {

class LabelPlacer {
public:
    /// Names stay within `sheet`, `padding` pixels from each other.
    LabelPlacer(const Box& sheet, double padding) : sheet_(sheet), pad_(padding) {}

    /// Nothing is put here.
    void avoid(const Box& b) { keep(b); }
    /// Takes the box when it is free and on the sheet.
    bool take(const Box& b);

    struct Glyph {
        double x, y, angle;  // the middle, and radians clockwise
    };
    struct LineAsk {
        std::span<const float> advances;  // each glyph's width
        double height = 12;
        double repeat = 0;                // pixels between one and the next on a line; 0: once
        double turn = 0.4;                // radians between two glyphs at most
    };
    /// Names along the runs that are lines. Pieces that meet end to end are one
    /// line. A line that is too short or too bent has none.
    std::vector<std::vector<Glyph>> along(const Paths& runs, const LineAsk& ask);

    struct Size {
        double w, h;
    };
    struct AreaPut {
        Pt at;
        size_t size;  // which of those asked for
    };
    /// A name level within the rings, in the first of its sizes that fits.
    std::optional<AreaPut> within(const Paths& runs, std::span<const Size> sizes);

private:
    bool free(const Box& b) const;
    void keep(const Box& b);

    static constexpr double kCell = 48;
    Box sheet_;
    double pad_;
    std::vector<Box> taken_;
    std::unordered_map<uint64_t, std::vector<uint32_t>> cells_;
};

}  // namespace bro::geo
