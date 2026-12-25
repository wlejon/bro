#pragma once

// The attributes of a processing instruction: its data read as the
// pseudo-attributes of <?xml-stylesheet type="text/css" href="a.css"?>. They
// are not kept beside the data, which is what a script reads and edits.

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bro::dom {

using PseudoAttributes = std::vector<std::pair<std::string, std::string>>;

// None at all for data that is not pseudo-attributes from end to end, or
// names one twice.
PseudoAttributes parsePseudoAttributes(std::string_view data);
std::string writePseudoAttributes(const PseudoAttributes& attributes);

// XML's Name, and whether every character is XML's Char.
bool isXmlName(std::string_view name);
bool isXmlText(std::string_view text);

}  // namespace bro::dom
