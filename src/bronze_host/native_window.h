#pragma once

#include <string>

#include "embed/embed.h"

namespace bro::bronze_host {

/// Dispatches focus / blur event to bro.window JS listeners.
void dispatchWindowFocus(bool gained);

/// Dispatches an array of CLI args (JSON) to bro.window.requestSingleInstance listener.
bool dispatchWindowSingleInstance(const std::string& argsJson);
/// Binds headless's window test hooks (simulateFocus, getBeepCount, ...) onto
/// `hostWindowObj`, the `__host.window` object installHeadlessTestHooks makes.
void installWindowTestHooks(bronze::embed::Value hostWindowObj);

} // namespace bro::bronze_host
