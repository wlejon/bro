#pragma once

// `beforetoggle` and `toggle`, as popovers, dialogs and <details> fire them.

#include "bronze_host/host_builder.h"

namespace bro::dom { class Element; }

namespace bro::bronze_host {

/// What changed: an element can be a dialog and a popover at once, and each
/// of the two has its own pending `toggle`.
enum class ToggleKind : unsigned char { Details, Dialog, Popover };

/// Fires a trusted ToggleEvent at `el` now. False when a listener prevented it.
bool fireToggleEvent(dom::Element* el, const char* type, bool wasOpen, bool open, bool cancelable,
                     const ev::Persistent& source);

/// `toggle` in a task. Changes made before it runs become one event, from the
/// first old state to the last new one, at the place of the last.
/// `source` is the wrapper of the button that did it, or null.
void queueToggleEvent(dom::Element* el, ToggleKind kind, bool wasOpen, bool open, const ev::Persistent& source);

/// Hears of each <details> that opens or closes (dom/details_group.h).
void installToggleEvents();

}  // namespace bro::bronze_host
