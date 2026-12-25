#pragma once

// A <select> styled `appearance: base-select` is laid out and drawn from
// elements, not by the control that draws other selects. They are in a closed
// shadow tree of the <select>,
//
//     <slot><span>label</span></slot>       its first child, when that is a
//                                           <button>; else the selected label
//     <div>▾</div>                          ::picker-icon
//     <div popover><slot></slot></div>      ::picker(select), and all the rest
//
// made when it is first styled so. The user agent style sheet asks for such a
// select, and what is in one, with `:state(-x-base)`.

#include "css/computed_style.h"

namespace htmlayout::css {
class Cascade;
}

namespace bro::dom {

class Element;

/// Whether `el` is a <select> shown from that tree now.
bool isBaseSelect(const Element* el);

/// `:state(-x-base)`: such a select, or an element whose nearest <select> is one.
bool inBaseSelect(const Element* el);

/// The base select `el` is in or of, through its shadow tree too, or null.
/// Another select between them hides it.
Element* baseSelectAround(Element* el);

/// Whether `el` has a drop-down list: a <select> that is no list box.
bool hasPicker(const Element* el);

/// Whether `el` is a base select that is a list box: its options are in it, in
/// the page, and it has neither button nor picker.
bool isBaseListBox(const Element* el);

/// `:state(-x-base-list)`: such a list box, or an element whose nearest <select>
/// is one.
bool inBaseListBox(const Element* el);

/// Whether a base select's list is the elements in it: when ::picker(select) has
/// `appearance: base-select` too. The list drawn for other selects is its otherwise.
bool hasBasePicker(const Element* select);

/// Its ::picker(select) box, or null.
Element* pickerOf(const Element* select);

/// The element that is `select`'s "picker:select" or "picker-icon" while it is a
/// base select, or null.
Element* baseSelectPart(const Element* select, const char* pseudo);

/// The <select> `el` is the picker or the icon of, or null.
Element* selectOfPart(const Element* el);

/// Whether `el` is in the part of `select` a press on opens the list by: not
/// in the list.
bool inSelectButton(const Element* select, const Element* el);

/// The style of a picker or an icon: what the rules for the pseudo-element give
/// it. A picker that is not open has no box. The icon's text follows its `content`.
/// `starting`: its starting style, with the @starting-style rules.
htmlayout::css::ComputedStyle selectPartStyle(const htmlayout::css::Cascade& cascade, Element* part,
                                              const htmlayout::css::ComputedStyle& selectStyle, bool starting = false);

/// After `select` was styled: makes its tree, or stops using it, as its style and
/// attributes now ask, and keeps the label. True when which of the two it is
/// changed, so that rules may match it and what is in it otherwise.
bool updateBaseSelect(Element* select);

/// Whether an option begins with its ::checkmark: one of a base select, unless
/// the page's rules take it away.
bool showsCheckmark(const htmlayout::css::Cascade& cascade, Element* option);

/// The picker in the top layer.
bool isPickerOpen(const Element* select);
void openPicker(Element* select);
void closePicker(Element* select);

}  // namespace bro::dom
