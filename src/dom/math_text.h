#pragma once

// A formula read as one line of text, for what cannot show it: its accessible
// name (dom/accessibility.h) and the agent view.
//
//   x^2 + 1    (a + b)/2    √(x + 1)    root(3, x)    ∑_(i = 1)^n i
//   hat(x)     [1, 2; 3, 4] for a table

#include <string>

namespace bro::dom {

class Element;

/// `math` as text: its own `alttext`, else what is read from its elements.
std::string mathText(const Element* math);

}  // namespace bro::dom
