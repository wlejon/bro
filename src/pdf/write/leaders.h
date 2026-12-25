#pragma once

// leader() in generated content: its string repeated until what follows it on
// the line ends where the line does, as the dots of a table of contents.

#include "css/cascade.h"

#include <functional>
#include <string>

namespace bro::dom { struct PagedContent; }
namespace bro::render { class Renderer; }

namespace bro::pdf::write {

/// How far `text` goes on a line in this style, its spacing with it.
float advanceOf(const std::string& text, const htmlayout::css::ComputedStyle& style, render::Renderer& shaper);

/// Every leader once, as it is measured. True when one was not.
bool clearLeaders(dom::PagedContent& paged);

/// Fills the lines of a document laid out after clearLeaders(). `layOut` lays
/// it out again with the leaders there are then. No leader takes more lines
/// than it does with its string once.
void fillLeaders(dom::PagedContent& paged, render::Renderer& shaper, const std::function<void()>& layOut);

} // namespace bro::pdf::write
