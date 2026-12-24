#pragma once

#include "dom/node_handle.h"
#include "engine/dom_undo_sel.h"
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

/// Loaded custom font data, registered on the raster thread's renderer
struct LoadedFont {
    std::string family;
    // The file's bytes, one copy shared by every renderer the face is
    // registered on (render::Renderer::FontBytes).
    std::shared_ptr<const void> keep;
    const void* data = nullptr;
    size_t size = 0;
    int weight;
    bool italic;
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
    bromath::Color highlight{0.0f, 0.0f, 0.0f, 0.0f};
    std::vector<Rect> compUnderlines;
    bromath::Color compColor{0.0f, 0.0f, 0.0f, 1.0f};
};

struct SceneGraphEntry {
    std::unique_ptr<scene::SceneGraph> graph;
    dom::Element* element = nullptr;
    dom::Document* document = nullptr;
    uint32_t elementId = 0;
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
