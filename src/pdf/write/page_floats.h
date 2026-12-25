#pragma once

// Figures that leave their place in the text for an edge of a page
// (css-page-floats): the text goes on where one stood, and the figure is a piece
// of the column at the top or the foot of that page or the next. The document
// is laid out as ever; only what goes on which page is decided here.

#include "pdf/write/paginate.h"

#include <functional>
#include <optional>
#include <vector>

namespace bro::pdf::write {

using PageFloat = Flow::Float;

/// Where the text goes on after a page.
struct PageEnd {
    std::optional<float> next;    // none: there is no more
    Side side = Side::Any;
    bool forced = false;          // a break is why it ends
};

/// How one page is made.
struct PageCutter {
    /// A page with nothing on it yet, which is to come after `sheets`.
    std::function<Sheet(const std::vector<Sheet>& sheets)> begin;
    /// Adds the page that begins at `at` of `flow`, whose text ends at `to`, and
    /// a blank one before it where `side` asks for that. `above` and `below` are
    /// left free at its top and its foot, there over its footnotes' line. Where
    /// what comes first has no room between them, the page has no text.
    std::function<PageEnd(const Flow& flow, float at, float to, Side side, float above, float below, std::vector<Sheet>& sheets)> cut;
};

/// Cuts [from, to] of `flow` into pages, its `floats` being where they may be.
/// One passes no other, and no break that is forced; and none is on a page
/// before what mentions it, nor above it on the same page.
void paginateFloats(const Flow& flow, float from, float to, Side side, const PageCutter& cutter, std::vector<Sheet>& sheets);

}  // namespace bro::pdf::write
