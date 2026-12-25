#pragma once

// What makes a <select> and a <form> more than elements: a select is a list of
// its options (`select[0]`, `select.length = 3`, `select.add(option)`), a form
// of its controls, by index and by name (`form[0]`, `form.email`).

#include "embed/embed.h"
#include "embed/embed_object_builder.h"

#include <cstdint>
#include <string>
#include <vector>

namespace bro::dom {
class Element;
}  // namespace bro::dom

namespace bro::bronze_host {

namespace ev = bronze::embed;
using Value = bronze::Value;
using ObjectBuilder = bronze::embed::ObjectBuilder;

// ---- host_indexed_elements.cpp ----------------------------------------------

/// The wrapper of a <form> or a <select> over its handle: the same object, with
/// the indexed and named properties the element supports. Any other element's
/// handle is answered as it is.
Value indexedElementValue(dom::Element* el, Value handle);

/// The handle under such a wrapper, or undefined for any other value.
Value indexedElementHandle(Value v);

/// form.elements: the controls a form owns, without its image buttons.
std::vector<dom::Element*> listedElementsOf(dom::Element* form);

/// "0", "17"; not "01", "-1", "1.5".
bool isIndexKey(const std::string& key, uint32_t& out);

// ---- host_select_options.cpp ------------------------------------------------

/// HTMLSelectElement's list members, and HTMLDataListElement's.
void decorateSelectOptions(ObjectBuilder& b);
void decorateDataListProto(ObjectBuilder& b);
/// HTMLOptionsCollection.prototype's, once the list interfaces are installed.
void installOptionsCollectionMembers();

/// `select[index] = value`: an option goes there, null takes the one there out.
void setOptionAt(dom::Element* select, uint32_t index, Value value);

// ---- host_text_selection.cpp ------------------------------------------------

/// An input's and a textarea's selection: select, selectionStart and its kin,
/// setSelectionRange and setRangeText.
void decorateTextSelection(ObjectBuilder& b);

}  // namespace bro::bronze_host
