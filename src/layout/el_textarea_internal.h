#pragma once

#include "layout/el_textarea.h"

#include <cstddef>
#include <string>
#include <vector>

namespace bro::layout::detail {

struct TextareaVisLine {
    size_t start;
    size_t end;
};

std::string readTextareaValue(dom::Element* el);
bool shouldTextareaSoftWrap(dom::Element* el);
std::vector<TextareaVisLine> buildTextareaVisualLines(
    const std::string& text, float maxWidth,
    const render::FontRef& fr, render::Renderer* r);
int caretTextareaVisualLine(const std::vector<TextareaVisLine>& vls, int pos);

} // namespace bro::layout::detail
