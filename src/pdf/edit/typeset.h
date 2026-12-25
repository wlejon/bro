#pragma once

// Text set in a box, as the operators of a page's contents: for what a form
// field shows and what is written on a page. In a font of the document where
// that has all the characters, else in an installed one, of which the glyphs
// used are embedded.

#include "pdf/edit/objects.h"
#include "pdf/read/font.h"
#include "pdf/write/fonts.h"
#include "render/font_fallback.h"
#include "render/shaped_run.h"

#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace bro::pdf::edit {

class Typesetter {
public:
    explicit Typesetter(Document& doc) : doc_(doc), fonts_(file_) {}

    struct Look {
        std::string family = "Arial";
        bool bold = false, italic = false;
        float size = 12;                          // 0: as large as fits, to 12
        gfx::Color color{0, 0, 0, 1};
        std::shared_ptr<read::Font> own;          // of the document, tried first
        std::string ownName;                      // in the resources, where
        Object ownFont;                           // this is entered under it
    };
    struct Area {
        float width = 0, height = 0;
        int align = 0;                            // left, middle, right
        bool wrap = false;                        // from the top, broken into lines; else one, in the middle
        int comb = 0;                             // that many cells of one width, a character each
        float pad = 2;
    };
    /// `text` in a box whose bottom left is the origin, y up. What fonts it
    /// needs is added to `fonts`, a resource dictionary's.
    std::string draw(const std::string& text, const Look& look, const Area& area, Dict& fonts);
    /// How wide a line is and how high all of them are at the look's size; with
    /// `most`, broken into lines no wider than that.
    gfx::Point extent(const std::string& text, const Look& look, float most = 0);

    /// Puts the fonts it used into the document. Once, after the last draw().
    void finish();

private:
    struct Line {
        std::string text;
        float width = 0;   // in ems
    };
    struct Setting {       // how one text is set
        const Look& look;
        bool own = false;
        float ascent = 0, descent = 0;            // ems, the latter below 0
    };
    Setting setting(const std::string& text, const Look& look);
    bool encode(const read::Font& font, const std::string& text, std::string& out);
    const render::ShapedRun* shape(const std::string& text, const Look& look);
    float width(const std::string& text, const Setting& s);
    std::vector<Line> broken(const std::string& text, const Setting& s, float width);
    void show(std::string& out, const std::string& text, const Setting& s, float size, float x, float y, Dict& fonts);

    Document& doc_;
    write::Doc file_;                             // where the fonts are made
    write::Fonts fonts_;
    std::map<int, int> numbers_;                  // of fonts_ -> the document's
    render::TextShapingEngine shaper_;
    render::FontFallbackCache fallback_;
    std::map<std::pair<std::string, int>, gfx::FaceRef> faces_;
    std::unordered_map<const read::Font*, std::unordered_map<char32_t, char>> codes_;
};

} // namespace bro::pdf::edit
