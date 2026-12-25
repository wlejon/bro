#pragma once

// Painting a text node's custom highlights (dom/highlight_registry.h): the
// stretches of it that CSS.highlights names, styled by ::highlight(name) and,
// for a highlight whose type says so, by ::spelling-error or ::grammar-error
// beneath that. DrawTraversal::drawText hands its lines here when the node has
// any and gives back the drawing of one plain line.

#include "layout/draw_traversal.h"
#include "render/renderer.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bro::dom {
class Element;
class TextNode;
}

namespace bro::layout {

// What one highlight changes about text.
struct HighlightLook;

class HighlightedText {
public:
    // The line in its own colours, or in `color` where that is given.
    using DrawLine = std::function<void(std::string_view line, float x, float baseline, const bromath::Color* color)>;
    using DrawDecorations = std::function<void(const std::vector<TextDecoration>& layers, float x, float baseline, float width)>;

    // `text` null: nothing is highlighted.
    HighlightedText(const dom::TextNode* text, dom::Element* parent, int viewportW, int viewportH);

    // Whether any highlight here paints something.
    explicit operator bool() const { return !spans_.empty(); }

    // A line of the node: `shown`, the text as drawn, stands for the bytes
    // [srcStart, srcEnd) of its data.
    void add(std::string_view shown, float x, float baseline, float top, float height, int srcStart, int srcEnd);

    // All the lines: every highlight's background, then the text with the
    // colours, shadows and decorations the highlights give it.
    void draw(render::Renderer* renderer, const render::FontRef& font, float letterSpacing, float wordSpacing,
              const DrawLine& drawLine, const DrawDecorations& drawDecorations) const;

private:
    struct Span {
        int start, end;
        uint32_t layer;
    };
    struct Line {
        std::string shown;
        float x, baseline, top, height;
        std::vector<Span> spans;  // in bytes of `shown`
    };
    // A visually contiguous piece of a line under the same highlights.
    struct Piece {
        float x0, x1;
        size_t byteStart, byteEnd;
        std::vector<uint32_t> layers;  // bottom first
    };
    std::vector<Piece> piecesOf(const Line& line, render::Renderer* renderer, const render::FontRef& font,
                                float letterSpacing, float wordSpacing) const;
    const HighlightLook& look(uint32_t layer) const { return *looks_.at(layer); }

    std::string source_;
    std::vector<Span> spans_;    // in bytes of the data, by start
    std::vector<int> reach_;     // the furthest end among spans_[0..i]
    std::map<uint32_t, std::shared_ptr<const HighlightLook>> looks_;
    std::vector<Line> lines_;
};

} // namespace bro::layout
