#pragma once

// Elements shown fullscreen (Fullscreen API). dom::Document keeps each
// document's stack of them; here the window follows: it goes fullscreen with
// the first, and back with the last if it was a window before. The <iframe> a
// document is shown in is fullscreen in its own document with it.

#include "embed/embed.h"

namespace bro::dom { class Document; class Element; }
namespace bro::engine { class Engine; }

namespace bro::bronze_host {

/// element.requestFullscreen(): a promise. `fullscreenElement` answers at
/// once; `fullscreenchange` and the promise follow in a task.
bronze::Value requestFullscreen(dom::Element* el);

/// document.exitFullscreen(): the last element of `doc` leaves.
bronze::Value exitFullscreen(dom::Document* doc);

/// document.fullscreenEnabled: false in an <appview> its page gave neither
/// `allowfullscreen` nor `allow="fullscreen"`, and where no window follows.
bool fullscreenEnabled(dom::Document* doc);

/// Escape at `el`: when it is what its document shows fullscreen, everything
/// in the window leaves. False when it is not.
bool fullscreenCloseRequest(dom::Element* el);

/// Once a frame: an element that left its document, and a window the viewer
/// or bro.window took out of fullscreen.
void installFullscreenPump(engine::Engine& engine);

}  // namespace bro::bronze_host
