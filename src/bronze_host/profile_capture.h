#pragma once

// A profile of the whole app, taken and read (docs/profiler-api.js): bronze's
// sampler over the threads asked for, the frame's parts, the frames' times and
// the GPU's, made into a ProfileReport. One at a time, on the engine's thread.
// bro-headless --profile, bro-ctl profile and bro.profiler.hotspots are this.
//
// Nothing is sampled, timed or counted while no capture runs: what is left in
// the engine is the word that says which part of its frame it is in
// (util/frame_phase.h) and, once an engine has been profiled, a test of a flag
// each frame.

#include "bronze_host/profile_report.h"

#include <cstdint>
#include <string>

namespace bro::engine {
class Engine;
struct HeadlessProfile;
}

namespace bro::bronze_host {

struct ProfileCaptureOptions {
    uint32_t hz = 1000;
    /// "main", "workers", "js" (both) or "all": every thread of the process,
    /// those that run no JavaScript a hundred times a second.
    std::string threads = "all";
    std::string label;
};

struct CapturedProfile {
    ProfileReport report;
    std::string trace;  // profileTrace's text, when asked for
};

/// Whether `threads` is one of the four.
bool isProfileThreads(const std::string& threads);

/// Starts sampling. `engine` null when there is none yet (attachProfile gives
/// it later). False with why in *error, a profile already running included.
bool startCapture(const ProfileCaptureOptions& options, engine::Engine* engine, std::string* error);
/// Counts `engine`'s frames and times its GPU work for the capture running.
void attachProfile(engine::Engine& engine);
bool captureRunning();
/// Stops sampling and reads the profile.
bool finishCapture(bool wantTrace, CapturedProfile& out, std::string* error);
/// Stops it and throws it away.
void dropCapture();

/// Writes a profile the way the file's name asks: .trace.json a Chrome trace,
/// .txt the text, anything else the JSON.
bool isTraceName(const std::string& path);
bool writeProfileAs(const CapturedProfile& profile, const std::string& path, std::string* error);

/// bro-headless's half (engine/headless_driver.h, HeadlessHooks): a capture
/// around a run, whose text goes to stderr and whose files are written at the
/// end, and two kept profiles compared on stdout.
bool startHeadlessProfile(const engine::HeadlessProfile& asked);
bool finishHeadlessProfile();
int compareProfileFiles(const std::string& before, const std::string& after);

/// The agent-control commands `profile` and `heap` (docs/agent-control.md).
void registerProfileControlCommand(engine::Engine& engine);
void registerHeapControlCommand(engine::Engine& engine);

} // namespace bro::bronze_host
