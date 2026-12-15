#pragma once

/// The boot's timeline, for seeing what a user in front of a window sees while
/// an app loads: every frame presented and what drew it, every time the page
/// thread let the OS process the window's messages, and the boot's phases.
///
/// Off unless BRO_BOOT_TRACE names a file. Each record is one line of JSON,
/// written as it happens (a killed process keeps what it wrote):
///
///   {"t":812.4,"k":"present","w":"splash"}
///   {"t":815.0,"k":"mark","w":"compile","d":"main.js 42%"}
///
/// `t` is ms since the process started. `k` is the kind: present, pump, mark,
/// or the summary records the end writes (gap, summary). The trace runs for
/// BRO_BOOT_TRACE_SECS seconds (default 60) after the start, then writes its
/// summary: the longest stretches with no present and with no pump, and the
/// phases each spanned. The summary is logged too.
/// scripts/boot-trace.sh runs an app windowed with the trace on and prints
/// the summary.

#include <string>

namespace bro::util {

/// BRO_BOOT_TRACE is set and the trace has not ended.
bool bootTraceOn();
/// A phase of the boot began (or something happened): `what` is a short
/// name, `detail` anything more.
void bootMark(const char* what, const std::string& detail = {});
/// A frame was presented to the window; `what` drew it (splash, boot, frame).
void bootPresent(const char* what);
/// The page thread let the OS in; `why` names the place (frame, wait,
/// interrupt, os...).
void bootPump(const char* why);
/// End the trace now and write its summary (the process is going away).
void bootTraceEnd();

}  // namespace bro::util
