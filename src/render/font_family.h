#pragma once

// -----------------------------------------------------------------------------
// CSS fonts to the faces that draw them, for everything that draws text (HTML,
// SVG, canvas 2D), so that `font-family: a, b, c` means the same everywhere.
// -----------------------------------------------------------------------------

#include "gfx/font.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::render {

// One face of an @font-face rule or a script's FontFace. A family is usually
// declared several times, once per weight/style (Inter 400/500/600/700, ...).
struct CustomFontFace {
    std::string family;
    int weight = 400;
    bool italic = false;
    gfx::FaceRef face;
};
// A page's faces, in the order they were declared. Never changed once shared:
// a face that arrives or goes makes another list.
using FontFaceList = std::vector<CustomFontFace>;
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
};

// CSS Fonts 4 §5.2 font matching over the faces declared for `family`
// (compared ASCII case-insensitively): narrow by font-style (italic prefers
// italic faces, normal prefers normal ones, falling back to the other), then by
// font-weight — for a desired weight between 400 and 500, weights in
// [desired, 500] ascending, then below desired descending, then above 500
// ascending; below 400, lighter descending then heavier ascending; above 500,
// heavier ascending then lighter descending. Of two alike, the later. `face` is
// null when no face of that family is declared.
CustomFontMatch matchCustomFontFace(const FontFaceList& faces, std::string_view family, int weight, bool italic);

// A CSS font-family value, possibly a comma-separated list with quotes and
// spaces ("system-ui, -apple-system, Segoe UI, sans-serif"), as the font to draw
// with. Each name is tried in order: among `faces` (a page's, or null), then as
// a generic keyword (sans-serif, serif, monospace, cursive, fantasy, system-ui, math)
// standing for one of the platform's families, then as a family installed.
// Failing all of them it is the platform's default.
gfx::Font resolveFont(std::string_view cssFamily, float size, gfx::FontStyle style, const FontFaceList* faces,
                      bool geometric = false);

} // namespace bro::render
