#pragma once

// The script watchdog: keeps the page thread answering through a long
// stretch of script, as the page boots and after (util/page_pump.h).
//
// A thread of its own looks at the page thread's last pump; once it is
// kPumpIntervalMs old as the page boots (from the window to the first frame),
// or kStallPumpIntervalMs old after that (each frame pumps of itself, so only
// a frame that runs long is interrupted), it requests a bronze host interrupt
// on the page thread (embed::requestHostInterrupt), so the next loop backedge
// or call of the script running there pumps (PumpReason::Interrupt: the
// window's messages processed and left queued, nothing drawn, no script run).
// Natives are not interrupted; those that block do their own pumping
// (waitPumping).

namespace bro::bronze_host {

// On the page thread. Idempotent.
void startScriptPumpWatchdog();
// On the page thread: stops it and waits for its thread.
void stopScriptPumpWatchdog();

}  // namespace bro::bronze_host
