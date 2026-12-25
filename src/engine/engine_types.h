#pragma once

#include "dom/node_handle.h"
#include "engine/dom_undo_sel.h"
#include "gfx/font.h"
#include "render/page_face.h"
#include <bromath/color.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bro::dom { class Document; class Element; }
namespace bro::scene { class SceneGraph; }

namespace bro::engine {

/// Insets reserved by engine UI around the app document.
struct ContentInsets { int top = 0, right = 0, bottom = 0, left = 0; };

/// A face the page brought: its sheets' @font-face, or a script's
/// (document.fonts.add).
struct LoadedFont {
    std::string family;
    gfx::FaceRef face;             // the file's
    htmlayout::css::FontFaceDescriptors says;
    render::PageFaceRef page;      // the file's as `says` has it
    // The @font-face rule's sources, which tell it from another rule for the
    // same family; empty for a face a script made (document.fonts.add).
    std::string source;
    uint64_t id = 0;
};

/// Selection geometry snapshot — computed on the main thread from live
/// Range/Node pointers, then consumed by the raster thread without
/// touching the DOM.
struct SelectionSnapshot {
    struct Rect { float x, y, w, h; };
    std::vector<Rect> rects;
    bool hasCaret = false;
    float caretX = 0, caretY = 0, caretHeight = 0;
    bromath::Color caretColor{0.0f, 0.0f, 0.0f, 1.0f};
    bromath::Color highlight{0.0f, 0.0f, 0.0f, 0.0f};
    std::vector<Rect> compUnderlines;
    bromath::Color compColor{0.0f, 0.0f, 0.0f, 1.0f};
};

struct SceneGraphEntry {
    std::unique_ptr<scene::SceneGraph> graph;
    dom::Element* element = nullptr;
    dom::Document* document = nullptr;
    uint32_t elementId = 0;
    // The document of the canvas it was made for, whose script's it is: a
    // frame's graph goes with the frame, parked or shown elsewhere.
    dom::Document* home = nullptr;
};

/// In-progress IME composition inside a contenteditable host of the app document.
struct EditableComposition {
    bool active = false;
    dom::TextNodeHandle node;   // text node carrying the preedit
    dom::ElementHandle host;    // contenteditable host (event target)
    bool createdNode = false;   // `node` was created for this composition
    int start = 0;              // byte offset of the preedit in `node`
    int length = 0;             // byte length of the current preedit
    std::string preedit;        // current preedit text
    std::string hostBefore;     // host innerHTML before the composition
    DomUndoSel selBefore;       // selection before the composition
    bool replacedSelection = false;  // composition started over a selection
};

} // namespace bro::engine
