#pragma once

// Where a long headless run's time goes, told without being asked: the source
// lines the page's thread was at, sampled fifty times a second from a few
// seconds into the run (embed/embed_profiler.h), printed on stderr ten seconds
// in, at 30, 60, 120 and so on, and at the end. A run stopped from outside has
// then said what it was doing.
//
// BRO_SLOW_RUN=0 turns it off.

namespace bro::bronze_host {

void startSlowRunWatch();
/// The last report, and the watch's end. Nothing of a run shorter than ten seconds.
void endSlowRunWatch();

/// A profile of the script's own is about to start: the watch lets go of the
/// sampler, and takes it up again when it next looks and finds it free.
void pauseSlowRunWatch();
/// Whether the sampler is running for the watch.
bool slowRunWatchSampling();

} // namespace bro::bronze_host
