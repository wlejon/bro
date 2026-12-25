#pragma once

// The fonts of a PDF: of each face, the glyphs that are drawn and no others,
// embedded as TrueType or CFF where the face has such outlines and drawn from
// its outlines (a Type 3 font) where it has not. Every glyph says which text it
// stands for, so what is copied out of the page is what was written.

#include "gfx/font.h"
#include "pdf/write/doc.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::pdf::write {

class Fonts {
public:
    /// `archive`: as PDF/A asks, no glyph is without a text, and none is the
    /// font's own .notdef.
    explicit Fonts(Doc& doc, bool archive = false) : doc_(doc), archive_(archive) {}

    /// A glyph as a page shows it.
    struct Code {
        int font = 0;            // resource /F<font>
        uint16_t code = 0;
        bool wide = false;       // two bytes, or one
        int width = 0;           // thousandths of the size
        std::string text;        // what it stands for, from its first use on
    };
    /// `text` is what this glyph was shaped from. `unseen`: shown only to be
    /// selected (text whose picture is drawn some other way).
    Code code(const gfx::FaceRef& face, uint16_t glyph, std::string_view text, bool unseen);

    /// A character `face` draws with `glyph`; empty when there is none.
    std::string textOf(const gfx::FaceRef& face, uint16_t glyph);

    int object(int font) const { return fonts_[size_t(font)].object; }

    /// Writes them all, once every page is. False when one could not be.
    bool finish(std::string& error);

private:
    enum class Kind : uint8_t { TrueType, Cff, Outlines };
    struct Font {
        gfx::FaceRef face;
        Kind kind = Kind::Outlines;
        bool unseen = false;
        int object = 0;
        std::vector<uint16_t> glyphs;      // by code
        std::vector<int> widths;
        std::vector<std::string> texts;
    };
    struct Known {
        gfx::FaceRef face;
        Kind kind = Kind::Outlines;
        std::unordered_map<uint32_t, std::pair<int, uint16_t>> codes;   // glyph (and unseen << 16) -> font, code
        // The font that takes the next glyph: seen, unseen, and drawn from its
        // outline though the face is embedded.
        int open[3] = {-1, -1, -1};
        bool reversed = false;
        std::unordered_map<uint16_t, char32_t> characters;
    };

    Known& known(const gfx::FaceRef& face, uint16_t glyph);
    bool writeEmbedded(Font& f, std::string& error);
    void writeOutlines(Font& f);
    int writeToUnicode(const Font& f);

    Doc& doc_;
    bool archive_;
    std::vector<Font> fonts_;
    std::unordered_map<uint32_t, Known> faces_;   // by Face::id
};

} // namespace bro::pdf::write
