#pragma once

// <selectedcontent>: in a <select> without `multiple` it holds a copy of what
// the selected option holds. Which elements those are, and when a change may
// have made a copy out of date, is told here; the copying is the host's, as it
// runs custom elements' code (bronze_host/host_selected_content.cpp).

#include <cstdint>
#include <vector>

namespace bro::dom {

class Document;
class Element;

/// Whether any <selectedcontent> was ever put in a tree. Nothing else here
/// costs anything while there was none.
bool selectedContentInUse();
void noteSelectedContentElement();

/// The select `content` shows the option of: its one ancestor select. Null
/// also for one in an option or in another <selectedcontent>.
Element* selectShownBy(const Element* content);
/// The select's <selectedcontent>s, in tree order.
std::vector<Element*> selectedContentsOf(const Element* select);

enum class SelectednessNews : uint8_t {
    Changed,  // it may be another option now: the copies follow before the call returns
    Single,   // `multiple` is gone: they are made anew
    Left,     // an option went or moved: they follow in a microtask
    Parsed,   // the select came from the parser
};
using SelectednessHook = void (*)(Element* select, SelectednessNews news);
void setSelectednessHook(SelectednessHook hook);
/// `select` may be null.
void tellSelectedness(Element* select, SelectednessNews news);

/// For a document just parsed.
void fillSelectedContents(Document* doc);

}  // namespace bro::dom
