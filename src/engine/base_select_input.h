#pragma once

// The mouse and the keyboard on a base select (dom/base_select.h), whose list is
// elements of the page and not an overlay: opening and closing it, moving
// through it and choosing from it. A list box is one that is always open.

namespace bro::dom {
class Document;
class Element;
}  // namespace bro::dom

namespace bro::engine {

/// Where a press on `target` puts the focus when that is a matter of a base
/// select's: the select, for its button and what is in it; an option that can be
/// chosen. Null when it is none, and the page's own rules hold.
dom::Element* baseSelectFocus(dom::Element* target);

/// The default action of the primary button's press: on the select's button it
/// opens the list or closes it. False when the press was on neither that nor an
/// option, or the list is the one other selects have.
bool pressBaseSelect(dom::Element* target);

/// The base select whose button `target` is in, when its list is the one other
/// selects have, or null.
dom::Element* selectWithPlainList(dom::Element* target);

/// The option that a click on `el` chooses, in an open list or a list box: `el`
/// itself, or null.
dom::Element* choosableOption(dom::Element* el);

/// Chooses it: closes the list and puts the focus on the select; in a list box,
/// selects it, or with `multiple` selects or deselects it. Fires input and
/// change when that changed anything.
void chooseOption(dom::Element* option);

/// Whether `el` is the <button> a base select is shown by. A click on it does
/// what one on the select does.
bool isSelectButton(dom::Element* el);

/// A key that `el`, which has the focus, got and no listener cancelled: Enter,
/// Space and the arrows open the list; in it the arrows, Home and End move the
/// focus, Enter and Space choose, Escape closes. Tab closes it and is not used
/// up. Letters typed within a second of each other find the option whose label
/// begins with them, or one typed again and again the next that does.
bool baseSelectKey(dom::Element* el, int keycode, int mod);

/// showPicker().
void showBaseSelectPicker(dom::Element* select);

}  // namespace bro::engine
