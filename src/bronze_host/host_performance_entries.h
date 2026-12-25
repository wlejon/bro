#pragma once

// What the engine measures of the app's page, for js/performance_entries.js to
// make performance entries of: its paints, layout shifts, long frames and
// tasks, input events, loads and navigation.
//
// All of it is taken at the frame seam. A frame's own work ends after the seam
// (layout, paint, present), so each seam first closes the books of the frame
// before: what that one laid out and painted, how long it took, and the events
// it was the first to answer.

#include <cstdint>
#include <string>

namespace bro::engine { class Engine; }

namespace bro::bronze_host {

// Starts listening to the DOM's dispatch and brokit's fetches.
void startPerformanceTiming();
// The app's page is about to be read from `url`: its navigation starts here.
void notePerformanceNavigation(const std::string& url);
// The URL of what a loader read from a path or URL. Any thread.
std::string loadedResourceUrl(const std::string& source, const engine::Engine* engine);

// hostFrame, once the clock has moved.
void beginFrameTiming();
// Where the time since the last mark went.
enum class FrameSpan : uint8_t { Tasks, Timers, Animation, Observers };
void markFrameTiming(FrameSpan span);
// The end of the seam's script.
void endFrameTiming();

// Entries wait for a frame to be made and handed over in, with a module there
// to take them.
bool performanceFrameDue();

// js/performance_entries.js in this realm. A worker's has marks, measures and
// the fetches the worker made, timed on its own clock (host_worker_scope.h),
// and these classes only.
void installPerformanceEntriesModule();
inline constexpr const char* kWorkerPerformanceGlobals[] = {
    "PerformanceObserver", "PerformanceObserverEntryList", "PerformanceEntry",
    "PerformanceMark",     "PerformanceMeasure",           "PerformanceResourceTiming",
};
// Each turn of a worker's loop: hands over the entries that wait.
void tellWorkerPerformance();

}  // namespace bro::bronze_host
