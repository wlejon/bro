#pragma once

// -----------------------------------------------------------------------------
// CSS fonts to the faces that draw them, for everything that draws text (HTML,
// SVG, canvas 2D), so that `font-family: a, b, c` means the same everywhere.
// -----------------------------------------------------------------------------

#include "gfx/font.h"
#include "render/face_dress.h"
#include "render/page_face.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::render {

// One face of an @font-face rule or a script's FontFace. A family is usually
// declared several times, once per weight/style (Inter 400/500/600/700, ...) and,
// with unicode-range, once per script.
struct CustomFontFace {
    std::string family;
    int weight = 400, weightMax = 400;   // the ends of a variable font's range
    bool italic = false;
    PageFaceRef face;
    float stretch = 100, stretchMax = 100;   // in percent
};
// A page's faces, in the order they were declared. Never changed once shared:
// a face that arrives or goes makes another list.
struct FontFaceList {
    std::vector<CustomFontFace> faces;
    FamilyRulesRef rules;   // null: none
    std::string language;   // the page's: its root element's lang
};
using FontFaces = std::shared_ptr<const FontFaceList>;

// The face CSS font matching picked, plus what is to be synthesized because no
// declared face was bold/italic enough (CSS Fonts 4 §5.2 step 4,
// `font-synthesis: weight style`, the default): embolden when the request is
// bold (>= 600) and the chosen face is not; slant when italic was asked for
// and only upright faces exist.
struct CustomFontMatch {
    const CustomFontFace* face = nullptr;
    bool syntheticBold = false;
    bool syntheticItalic = false;
    // The others that match as well, the nearest first: together they are the
    // one face, each with the characters of its unicode-range.
    std::vector<const CustomFontFace*> others;
    // So many of them, declared later than `face`, come before it.
    std::size_t ahead = 0;
};

// CSS Fonts 4 §5.2 font matching over the faces declared for `family`
// (compared ASCII case-insensitively): narrow by font-stretch (up to normal the
// narrower first, beyond it the wider), then by font-style (italic prefers
// italic faces, normal prefers normal ones, falling back to the other), then by
// font-weight — for a desired weight between 400 and 500, weights in
// [desired, 500] ascending, then below desired descending, then above 500
// ascending; below 400, lighter descending then heavier ascending; above 500,
// heavier ascending then lighter descending. A range counts as its weight
// nearest the desired one. Of several alike, the latest that has a space, whose
// metrics lines go by. `face` is null when no face of that family is declared.
CustomFontMatch matchCustomFontFace(const FontFaceList& faces, std::string_view family, const gfx::FontStyle& style);

// The slant browsers synthesize (gfx::Font::skewX): a quarter of the height.
inline constexpr float kSyntheticSlant = -0.25f;

// Whose ideographs a language tag means: "ja", "ko", "zh-Hans", "zh-Hant", or
// empty where it says nothing of them and the user's language does.
std::string_view ideographsOf(std::string_view language);

// A CSS font-family value, possibly a comma-separated list with quotes and
// spaces ("system-ui, -apple-system, Segoe UI, sans-serif"), as the font to draw
// with. Each name is tried in order: among `faces` (a page's, or null), then as
// a generic keyword (sans-serif, serif, monospace, cursive, fantasy, system-ui, math, emoji)
// standing for one of the platform's families, then as a family installed.
// Failing all of them it is the platform's default. The families after the one
// found are where a character it lacks is looked for first (gfx::Font::more).
// Its size is `size` as the face adjusts it. A variable font stands where the
// weight, the width and `features` (FontRef::features, of which font_request.h
// says what is read here) put it; a page's also where text of its size is to.
gfx::Font resolveFont(std::string_view cssFamily, float size, gfx::FontStyle style, const FontFaceList* faces,
                      bool geometric = false, std::string_view features = {});

} // namespace bro::render
