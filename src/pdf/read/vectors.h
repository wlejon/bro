#pragma once

// What is drawn on a page as shapes, letters and pictures rather than as pixels:
// to be written as SVG (svg.cpp), and for a chart to be read back into its
// numbers (chart.cpp). The interpreter notes it as it runs.
//
// Places are in points from the upright page's top left.

#include "gfx/paint.h"
#include "pdf/read/text.h"

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::pdf::read {

struct Vectors {
    struct Clip {
        gfx::Path path;
        int outer = -1;           // the one it is within
    };
    struct Mask {                 // of what is drawn through it, only its alpha counts
        gfx::ImageRef image;
        gfx::Matrix place;        // from its pixels to points
    };
    struct Item {
        enum class Kind : uint8_t { Path, Text, Picture, Open, Close };   // a group is what is between the last two
        Kind kind = Kind::Path;
        int clip = -1, mask = -1;
        gfx::Blend blend = gfx::Blend::SrcOver;
        gfx::Color color;         // with a shader or for a picture or a group, only its alpha counts
        gfx::Matrix place;        // from the space of what follows to points
        gfx::Path path;
        std::optional<gfx::Stroke> stroke;
        gfx::ShaderRef shader;
        gfx::ImageRef image;      // its pixels are the space
        std::string text;         // on a baseline that begins at 0, 0 and goes to the right
        std::string font;
        bool bold = false, italic = false;
        float size = 0, width = 0;
    };
    std::vector<Clip> clips;
    std::vector<Mask> masks;
    std::vector<Item> items;
    bool whole = true;            // not more than is kept

    int clip(gfx::Path path, int outer) {
        if (!hold(path.points().size())) return outer;
        clips.push_back({std::move(path), outer});
        return static_cast<int>(clips.size()) - 1;
    }
    void add(Item&& item) {
        if (hold(item.path.points().size())) items.push_back(std::move(item));
    }
    /// A group is always closed that was opened: neither counts as too much.
    void open(Item&& item) {
        item.kind = Item::Kind::Open;
        items.push_back(std::move(item));
    }
    void close() {
        Item item;
        item.kind = Item::Kind::Close;
        items.push_back(std::move(item));
    }
    /// A character, joined to those before it where it goes on with them.
    void letter(const Glyph& g, const std::string& text, const Collected::FontUse& font, const gfx::Color& color, gfx::Blend blend, int clip, int mask);

private:
    bool hold(size_t points) {
        held_ += points + 8;
        if (held_ > 6'000'000) whole = false;
        return whole;
    }
    size_t held_ = 0;
};

/// What of it is in `box`, as an SVG file as large as that in points. Text stays
/// text, in the fonts' names. `title` is what it is called, or nothing.
std::string svgOf(const Vectors& page, const gfx::Rect& box, std::string_view title);

/// A plot, with its marks as values on its axes.
struct Chart {
    struct Axis {
        enum class Scale : uint8_t { None, Linear, Log, Names };   // None: nothing on it could be read
        Scale scale = Scale::None;
        std::string title;
        double from = 0, to = 0;            // the lowest and highest label
        std::vector<std::string> names;     // instead of numbers, in order along it
    };
    struct Value {
        double x = 0, y = 0;                // on an axis of names, which one
    };
    struct Series {
        enum class Kind : uint8_t { Line, Points, Bars };
        Kind kind = Kind::Line;
        std::string name;                   // from the legend, or nothing
        gfx::Color color;
        std::vector<Value> values;
    };
    Axis x, y;
    std::vector<Series> series;
};

/// The chart in `box`; nothing where there is none whose axes can be read.
std::optional<Chart> chartOf(const Vectors& page, const PageText& text, const gfx::Rect& box);

} // namespace bro::pdf::read
