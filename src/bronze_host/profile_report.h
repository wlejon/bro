#pragma once

// Where an app's time went, from a profile (bronze's sampling profiler,
// runtime/profiler.h, with every sample's call path) and what the engine knows
// of the same stretch: the parts of its frames (util/frame_phase.h), the
// flight recorder's frame times and the GPU's. A ProfileReport is that answer:
// small, readable as text, kept as JSON, and comparable with another run's.
// profile_capture.h makes one; docs/profiler-api.js documents the JSON.
//
// All times are milliseconds. A sample stands for the time between two looks
// of the sampler (ProfilerResult::durationMs / passes).

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace bronze::runtime { struct ProfilerResult; }

namespace bro::bronze_host {

struct ProfileReport {
    /// A function, whatever tiers it ran in.
    struct Function {
        std::string name;
        std::string kind;    // "js", or "native" (the engine, a library, the OS)
        std::string module;  // a native one's image
        std::string file;    // a JS one's source, and the line it is defined at
        uint32_t line = 0;
        std::string tiers;   // a JS one's, most time first: "tier 2 81%, interpreter 19%"
        std::string note;    // why the baseline tier rejected it, when it did
        double selfMs = 0;   // running
        double totalMs = 0;  // it and what it called, blocked or running
    };
    /// A line of the call tree of the heaviest paths, parents before children.
    /// Calls that go one way are one entry.
    struct Path {
        uint32_t depth = 0;
        std::vector<std::string> frames;  // outermost first
        double totalMs = 0;
        double selfMs = 0;  // in the last of them itself
    };
    /// A JS line: the time it was the innermost line running, what it called
    /// in the engine included.
    struct Line {
        std::string file;
        uint32_t line = 0;
        std::string function;
        std::string source;  // the line's text, when its file can be read
        double ms = 0;
        double engineMs = 0;  // of ms, in native code the line called
    };
    /// Time waiting (a lock, the GPU, a sleep, the window system), by who waits.
    struct Wait {
        std::string name;
        double ms = 0;
    };
    struct Phase {
        std::string name;
        double ms = 0;
        double waitMs = 0;  // of ms
        std::vector<std::pair<std::string, double>> top;  // its hottest functions' own time
    };
    struct Thread {
        uint32_t id = 0;
        std::string kind;  // "main", "worker", "other"
        std::string name;
        double busyMs = 0;
        double waitMs = 0;
        std::vector<std::pair<std::string, double>> top;
    };
    struct Frames {
        uint64_t count = 0;
        double meanMs = 0, p95Ms = 0, maxMs = 0;  // work: without the waits for the next frame's time
    };
    struct GpuPass {
        std::string name;
        double ms = 0;
    };
    struct GpuKernel {
        std::string name;
        double ms = 0;  // over the profile
        uint32_t dispatches = 0;
    };
    struct Gpu {
        uint32_t renders = 0;  // 3D scene renders read
        double meanMs = 0, maxMs = 0;
        double presentMs = -1;  // the newest present's; -1 not known
        std::vector<GpuPass> passes;   // the last scene render's
        std::vector<GpuPass> compute;  // its async compute stream's
        std::vector<GpuKernel> kernels;
        bool known() const { return renders > 0 || presentMs >= 0 || !kernels.empty(); }
    };

    std::string label;  // what was profiled
    double durationMs = 0;
    double sampleMs = 0;  // what a sample stands for
    uint32_t hz = 0;
    uint64_t samples = 0;  // of the threads the report is about
    bool truncated = false;
    /// The threads functions, paths, lines and waits are about: "main", or
    /// "workers" / "all" when the main thread was not sampled.
    std::string about;
    double busyMs = 0;  // theirs, running
    double waitMs = 0;  // blocked in the middle of work
    /// Nothing to do: the wait for the next frame's time, a worker or another
    /// thread without a job. In the phases and the threads' waitMs, but not in
    /// functions, paths, lines or waits.
    double idleMs = 0;
    Frames frames;
    std::vector<Phase> phases;        // by ms
    std::vector<Function> functions;  // by selfMs, then totalMs
    std::vector<Path> paths;
    std::vector<Line> lines;  // by ms
    std::vector<Wait> waits;  // by ms
    std::vector<Thread> threads;  // by busyMs
    Gpu gpu;
};

/// The CPU half of the report from a profile stopped with `paths`.
ProfileReport analyzeProfile(const bronze::runtime::ProfilerResult& r);

/// The report as text, `top` rows a table.
std::string profileText(const ProfileReport& p, size_t top = 15);

std::string profileJson(const ProfileReport& p);
/// profileJson's text read back. False with why in *error.
bool readProfileJson(const std::string& text, ProfileReport& out, std::string* error);
bool readProfileFile(const std::string& path, ProfileReport& out, std::string* error);

/// The profile as a Chrome trace (chrome://tracing, ui.perfetto.dev): each
/// thread's calls over time, and the frame's parts as a track of their own.
std::string profileTrace(const bronze::runtime::ProfilerResult& r);

/// What changed from `before` to `after`.
struct ProfileComparison {
    struct Row {
        std::string what;  // "phase", "function", "line", "wait", "pass", "kernel"
        std::string name;
        double beforeMs = 0;
        double afterMs = 0;
        double noiseMs = 0;  // a sampled time's change smaller than this is chance; rows are larger
        double deltaMs() const { return afterMs - beforeMs; }
    };
    /// What the times are per: "frame" when both profiles have frames, else
    /// "second" (of the profile).
    std::string per;
    double beforeMs = 0, afterMs = 0;        // busy time
    double beforeGpuMs = -1, afterGpuMs = -1;  // a scene render's mean; -1 not known
    std::vector<Row> slower;  // by how much, most first
    std::vector<Row> faster;
};
ProfileComparison compareProfiles(const ProfileReport& before, const ProfileReport& after);
std::string comparisonText(const ProfileComparison& c, size_t top = 12);
std::string comparisonJson(const ProfileComparison& c);

/// A function's name short enough for a table: a C++ one without its
/// parameters and template arguments.
std::string shortFunctionName(const std::string& name);

/// Writes `text` to the UTF-8 path, its folder made. False with why in *error.
bool writeProfileFile(const std::string& path, const std::string& text, std::string* error);

} // namespace bro::bronze_host
