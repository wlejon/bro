#pragma once

// What is written on a page rather than in it: marks over the text, notes,
// boxes of text, drawings, stamps and links. Each that is made has an
// appearance, so every viewer shows it alike.

#include "pdf/edit/objects.h"

#include <optional>
#include <string>
#include <vector>

namespace bro::pdf::edit {

/// Places are points from the upright page's top left.
struct Annotation {
    int id = 0;                                     // its object's number; 0 where it has none
    /// "highlight", "underline", "strikeout", "squiggly", "note", "text",
    /// "ink", "line", "polyline", "polygon", "rectangle", "ellipse", "stamp",
    /// "link"; or PDF's own name, in lower case, for one of another kind.
    std::string type;
    gfx::Rect box;
    std::vector<gfx::Rect> boxes;                   // of the text it marks
    std::vector<std::vector<gfx::Point>> strokes;   // of ink, or the one line of the others
    std::string contents, author, subject, created, modified, icon;
    std::optional<gfx::Color> color, fill;
    float opacity = 1, width = 1;                   // of its lines
    float size = 12;                                // of its text
    std::string font;
    bool bold = false, hidden = false;
    int replyTo = 0;
    std::string url;
    int page = -1;                                  // where a link leads, from 0

    // Of a stamp that is made: a picture, not multiplied by its alpha.
    std::vector<uint8_t> pixels;
    int pixelsWide = 0, pixelsHigh = 0;
};

std::vector<Annotation> annotations(Document& doc, int page);

/// Adds it to the page, or, with an id, puts it in the place of that one
/// (`moved`: only where it is differs, or what is said with it, and it goes on
/// looking as it does). Gives its id.
int annotate(Document& doc, int page, const Annotation& a, bool moved = false);
void removeAnnotation(Document& doc, int page, int id);

/// The box of a "text" that was `was` and now says something else, or in other
/// letters: again as large as its text if it was that, else of its width and
/// as high as the lines need, but no lower than it was.
gfx::Rect regrown(Document& doc, const Annotation& was, const Annotation& now);

/// A picture as an image object, in as few colours as it has.
int addPicture(Document& doc, const uint8_t* rgba, int width, int height, bool lossy = false);

} // namespace bro::pdf::edit
