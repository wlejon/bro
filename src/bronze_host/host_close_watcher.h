#pragma once

// What Escape closes besides the top layer: the page's CloseWatchers
// (js/close_watcher.js) and the dialogs that are open but not modal
// (host_dialog.cpp). The newest is asked first, and one made before something
// that entered the top layer is asked after it.

#include <cstdint>
#include <functional>

namespace bro::dom { class Document; }

namespace bro::bronze_host {

/// `wants` is whether it can be closed so now, `ask` closes it or has the page
/// say no. Both run on the page's thread.
uint64_t addCloseWatcher(dom::Document* doc, std::function<bool()> wants, std::function<void()> ask);
void removeCloseWatcher(uint64_t id);

/// Whether Escape has any of them to close.
bool hasCloseWatchers(dom::Document* doc);

/// Asks the newest that wants it, and answers whether there was one. With
/// `aheadOfTopLayer`, only of those newer than all that is in the top layer.
bool askCloseWatchers(dom::Document* doc, bool aheadOfTopLayer);

/// The page went.
void clearCloseWatchers();

/// CloseWatcher.
void installCloseWatcherModule();

}  // namespace bro::bronze_host
