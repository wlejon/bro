#pragma once

// The values SVG animation moves between (dom/svg_animation.h): an attribute's
// text taken apart into the numbers that move and what stays, blended, added
// and written back as text. Numbers and lists of them with their units,
// colours, path data, transform components; anything else is text, which only
// steps.

#include <string>
#include <string_view>
#include <vector>

namespace bro::dom {

struct SmilValue {
    enum class Kind : unsigned char { Text, Numbers, Color, Path };
    Kind kind = Kind::Text;
    std::string text;                 // Text
    std::vector<double> n;            // Numbers, Color (r g b a, 0..1), Path (arguments, absolute)
    std::vector<std::string> units;   // Numbers: one for each
    std::string commands;             // Path: the letters, upper case

    bool numeric() const { return kind != Kind::Text; }
    std::string toString() const;
};

/// What an attribute holds: how its values read.
enum class SmilType : unsigned char { Any, Color, Path, Text };
SmilType smilTypeOf(std::string_view attribute);

/// `fontSize` is what em and ex are of. `currentColor` is the text of the
/// element's colour, for a value naming it.
SmilValue parseSmilValue(std::string_view text, SmilType type, double fontSize, std::string_view currentColor);

/// The two have the same shape, so that every number of one has its place in
/// the other. A unitless zero takes the other's unit.
bool smilCompatible(SmilValue& a, SmilValue& b);

/// a + (b - a) * t, of compatible values.
SmilValue smilBlend(const SmilValue& a, const SmilValue& b, double t);
/// a + b * times; `a` where they have not the same shape.
SmilValue smilAdd(SmilValue a, SmilValue b, double times = 1.0);
/// How far apart two values are, for paced animation; negative where that has
/// no meaning.
double smilDistance(const SmilValue& a, const SmilValue& b);

/// A clock value ("2s", "250ms", "01:30", "1.5min", "3") in ms; false when it
/// is not one. "indefinite" is not a clock value.
bool parseSmilClock(std::string_view text, double& ms);

std::string_view smilTrim(std::string_view s);
/// Split at `sep`, each part trimmed; the last empty part dropped.
std::vector<std::string> smilSplit(std::string_view s, char sep);
/// Numbers separated by spaces or commas.
std::vector<double> smilNumbers(std::string_view s);
/// Those, of text that holds nothing else; false for any other.
bool smilOnlyNumbers(std::string_view s, std::vector<double>& out);
/// Whether an attribute (lower case) can be given `v`, parsed as `type`: an
/// animation with a value it cannot does nothing.
bool smilLegal(const SmilValue& v, SmilType type, std::string_view attribute);
std::string smilNumber(double v);

} // namespace bro::dom
