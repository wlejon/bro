#pragma once

// Bold, colour, links: what an editing command does to the look of a stretch
// of text. The tree only; see edit_tree.h.

#include "engine/edit_tree.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace bro::engine::edit {

/// One of the commands that change how text looks.
struct Format {
    const char* command;    // "bold", as execCommand's names in lower case
    const char* inputType;  // the beforeinput event's
    const char* tag;        // the element it makes; SPAN with `property` set where it has a value
    std::vector<const char*> tags;  // elements that already mean it
    const char* property;   // the CSS property that shows it; "" for none
    const char* off;        // its value where the format is off; null for one with a value
};
const Format* formatOf(const std::string& command);

/// Whether text at `leaf` has the format, by its style and what it stands in.
bool hasFormat(const Format& f, dom::Node* leaf, dom::Element* host);
/// The format's value there ("rgb(255, 0, 0)", "Georgia"); a link's address.
std::string formatValue(const Format& f, dom::Node* leaf, dom::Element* host);

/// Gives the leaves the format, with the value it takes, or takes it from them.
void setFormat(dom::Document* doc, dom::Element* host, const std::vector<dom::Node*>& leaves, const Format& f,
               const std::string& value);
void clearFormat(dom::Document* doc, dom::Element* host, const std::vector<dom::Node*>& leaves, const Format& f);
/// Takes all formats but links from them.
void clearAll(dom::Document* doc, dom::Element* host, const std::vector<dom::Node*>& leaves);

}  // namespace bro::engine::edit
