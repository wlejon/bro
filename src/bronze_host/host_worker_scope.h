#pragma once

// What a worker's global scope has whatever kind of worker it is: a clock of
// its own behind `performance` and its timers, its `location` and `name`, and
// the classes js/common_events.js makes. On the worker's thread.

#include <optional>
#include <string>

namespace bro::bronze_host {

// `performance`, an EventTarget with `now()` and `timeOrigin`, and the time
// brokit's timers run on, both this thread's steady clock from here on. Before
// brokit's timers, which put their marks and measures on it.
void installWorkerClock();
// That clock, in milliseconds. 0 on a thread without one.
double workerClockMs();
bool hasWorkerClock();

// After `navigator` is there. `name` is what the worker was called, for the
// kinds that have one; a confined worker keeps the language's own `navigator`.
void installWorkerScope(const std::string& url, const std::optional<std::string>& name, bool confined);

// The URL of the script at `path` (absolute), of the app in `appDir`:
// bro://app/ for one in its folder, a file: URL for another. With the query
// and fragment of `given`, what the page called it by, when that is a URL.
std::string workerScriptUrl(const std::string& path, const std::string& appDir, const std::string& given);

}  // namespace bro::bronze_host
