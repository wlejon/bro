#pragma once

// The @page rules of a document's sheets (CSS Paged Media 3): the size and
// margins of each page, and what its margin boxes say.

#include "css/parser.h"

#include <array>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace bro::pdf::write {

/// Longhand declarations by name.
using Declarations = std::map<std::string, std::string, std::less<>>;

/// The value of `name`, trimmed and in lower case; `fallback` where unset.
std::string keyword(const Declarations& d, std::string_view name, std::string_view fallback = {});

/// A CSS length in px; false when `text` is none. A percentage is of `whole`.
bool lengthPx(std::string_view text, float whole, float fontSize, float& out);

struct PageKind {
    std::string name;     // the `page` property's
    bool first = false, left = false, blank = false;
};

/// One page as its rules make it.
struct PageStyle {
    float width = 0, height = 0;                  // px
    float top = 0, right = 0, bottom = 0, left = 0;   // margins
    float bleed = 0;                              // drawn past the edges, to be cut off
    bool crop = false, cross = false;             // marks outside that, for who cuts it
    /// How much larger on each side the sheet is that all this is on.
    float around() const { return bleed + (crop || cross ? 24.0f : 0.0f); }
    Declarations own;                            // of the page itself: font, colour, background
    std::map<std::string, Declarations> boxes;    // "top-left" and its fifteen others

    float contentWidth() const { return width - left - right; }
    float contentHeight() const { return height - top - bottom; }
};

/// The line over a page's footnotes and the space about it, from @footnote; px.
struct NoteArea {
    float margin = 8, border = 1, padding = 5;
    std::string colour;       // empty: that of the text
    bool across = false;      // all of the page's width, else a third
    float height() const { return margin + border + padding; }
};
NoteArea noteAreaOf(const PageStyle& page);

/// What a page is where no rule says otherwise, or (`force...`) whatever they say.
struct PageDefaults {
    float width = 0, height = 0;
    std::array<float, 4> margins{};               // top, right, bottom, left
    bool forceSize = false, forceMargins = false, landscape = false;
};

class PageRules {
public:
    PageRules(const std::vector<std::string>& sheets, const htmlayout::css::MediaContext& media);
    PageStyle of(const PageKind& kind, const PageDefaults& defaults) const;

private:
    struct Selector {
        std::string name;
        bool first = false, blank = false, left = false, right = false;
    };
    struct Rule {
        Selector selector;
        Declarations own, ownImportant;
        std::map<std::string, Declarations> boxes, boxesImportant;
        int specificity() const {
            return (selector.name.empty() ? 0 : 100) + (selector.first ? 10 : 0) + (selector.blank ? 10 : 0) +
                   (selector.left ? 1 : 0) + (selector.right ? 1 : 0);
        }
    };
    void read(std::string_view css, const htmlayout::css::MediaContext& media);
    void readPage(std::string_view selectors, std::string_view block);
    static void declare(std::string_view text, Declarations& plain, Declarations& important);

    std::vector<Rule> rules_;
};

/// A paper size by its CSS name ("a4", "letter", ...), in px, upright; false: none.
bool paperSize(std::string_view name, float& width, float& height);

} // namespace bro::pdf::write
