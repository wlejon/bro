#pragma once

// A document, or one element of it, printed to a PDF: laid out again for the
// print medium at the width of its pages, cut into them (paginate.h), each
// drawn by the page's own painter (pdf_renderer.h), and put back as it was.

#include "gfx/paint.h"
#include "pdf/write/page_css.h"

#include <functional>
#include <string>

namespace bro::dom { class Document; class Element; }
namespace bro::layout { class ShapedTextMetrics; }
namespace bro::render { class Renderer; }

namespace bro::pdf::write {

struct PrintOptions {
    PageDefaults page;
    float dpi = 300;              // of what can only be a picture
    bool links = true, outline = true;
    bool tagged = true;           // with the document's structure
    bool forms = false;           // controls as fields that can be filled in
    bool archive = false;         // as PDF/A-2 asks: level A where it is tagged, else U
    // Document information; a title left empty is the document's own, and so
    // is the language.
    std::string title, author, subject, keywords, creator, language;
    std::string created;          // a PDF date ("D:20261224120000Z"); empty: not said
};

/// What the printing document's engine does for it.
struct PrintHost {
    layout::ShapedTextMetrics* metrics = nullptr;
    render::Renderer* renderer = nullptr;      // shapes the text; its GPU has the pictures
    dom::Element* hovered = nullptr;
    /// What an element drawn as a layer of its own shows (WebGL, a 3D scene, a
    /// kernel canvas, a remote view); null: nothing.
    std::function<gfx::ImageRef(dom::Element*)> layerPicture;
    /// The document in a frame element, or null.
    std::function<dom::Document*(dom::Element*)> frameDocument;
};

/// `only`: that element and what is in it, or null for the whole document,
/// which has to be laid out. False, with `error` saying why, when no PDF could
/// be made. Main thread.
bool print(dom::Document& doc, dom::Element* only, const PrintOptions& options, const PrintHost& host, std::string& out,
           std::string& error);

} // namespace bro::pdf::write
