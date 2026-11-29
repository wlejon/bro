#pragma once

#include <string>

namespace bro::bronze_host {

/// Dispatches focus / blur event to bro.window JS listeners.
void dispatchWindowFocus(bool gained);

/// Dispatches an array of CLI args (JSON) to bro.window.requestSingleInstance listener.
bool dispatchWindowSingleInstance(const std::string& argsJson);

} // namespace bro::bronze_host
