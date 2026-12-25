#pragma once

// Which element takes focus for another: for a dialog or popover that opens,
// and for the host of a shadow tree that delegates its focus (HTML's "get the
// focus delegate").

namespace bro::dom { class Document; class Element; }

namespace bro::bronze_host {

/// `el` hosts a shadow tree attached with delegatesFocus.
bool delegatesFocus(const dom::Element* el);

/// The first element inside `el` with `autofocus` that can take focus, or null.
dom::Element* autofocusDelegateOf(dom::Element* el);

/// That one, else the first inside `el` that can take focus (in a dialog, that
/// Tab stops at), or null.
dom::Element* focusDelegateOf(dom::Element* el);

/// `inner` is `outer`, or in it through any shadow trees and slots.
bool holdsFocusOf(const dom::Element* outer, const dom::Element* inner);

/// In a task, takes focus from an element that is no longer shown or has
/// become inert.
void queueFocusFixup(dom::Document* doc);

}  // namespace bro::bronze_host
