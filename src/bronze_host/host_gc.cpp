#include "bronze_host/host_gc.h"

#include "bronze_host/bronze_host.h"
#include "bronze_host/host_context.h"
#include "bronze_host/host_globals_internal.h"
#include "bronze_host/host_brokit.h"

#include "embed/embed.h"
#include "embed/embed_gc.h"

#include "util/log.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <psapi.h>
#elif defined(__linux__)
#  include <unistd.h>
#elif defined(__APPLE__)
#  include <mach/mach.h>
#endif

namespace bro::bronze_host {
namespace {

constexpr double kIdleQuiescentThresholdMs = 1000.0;  // 1 second quiescent before idle GC
constexpr double kIdlePeriodicIntervalMs = 10000.0;    // 10 seconds of idle between periodic GCs

// Memory pressure: a page that never goes quiescent (a rAF loop, a scan in
// flight, a worker streaming bitmaps) is still collected once the process has
// grown by this much since the last collection. Native memory held by JS
// wrappers does not count toward the JS heap's own allocation triggers, so a
// page that allocates little JS but much native memory would otherwise hold
// all of it until it next goes idle.
constexpr uint64_t kPressureMinGrowthBytes = 64ull << 20;  // at least 64 MB
constexpr uint64_t kPressureGrowthDivisor = 4;             // or a quarter of the baseline
constexpr double kPressureMinIntervalMs = 1000.0;          // at most one a second
constexpr double kPressureSampleIntervalMs = 250.0;        // sample private bytes 4x a second
constexpr double kPressureMaxWaitMs = 2000.0;              // then collect even on a busy frame
constexpr double kPressureQuietMs = 100.0;                 // quiet this long: collect now

// Between frames (hostCollectBetweenFrames): the heap is collected ahead of
// its own triggers, so they seldom fire in the middle of a frame. A minor
// collection once eden is this full, a full one once the old generation has
// grown this near its threshold. A frame allocating more than the rest of
// eden still collects where it fills it. Eden's capacity is the collector's
// adaptive limit (brass docs/gc_contract.md "Adaptive eden"), which shrinks
// while much of each eden survives so a minor collection's copying stays short; the
// fill is of that limit, so the early collection keeps the same bound.
constexpr double kBetweenFramesEdenFill = 0.5;
constexpr double kBetweenFramesOldFill = 0.75;

// The old generation is collected incrementally between frames by marking
// cycles (bronze embed_gc.h),
// paced: a cycle starts as late as lets it finish, at the frame budget's
// slices, by the time the old generation has grown to kCycleTargetFill of
// its threshold, judged from the promotion rate (old growth a frame, a
// running average) and the marking the last cycle took for its size. So
// cycles run about as often as the stop-the-world fulls did at
// kBetweenFramesOldFill, which is also the latest a cycle starts. Every
// cycle a heap's growth puts off is a whole heap's marking saved, and each
// frame of a cycle costs more than one outside it: a minor collection while
// marking shades the old objects its dirty cards and promotions name.
constexpr double kCycleTargetFill = 0.8;
// The marking estimate's margin (the program shades and allocates grey while
// the cycle marks) and the frames the finish and its minor take.
constexpr double kCyclePaceMargin = 1.5;
constexpr double kCycleFinishFrames = 4.0;
// No cycle starts below this, however the estimate comes out: a program
// promoting faster than the slices can mark gets the larger slices below.
constexpr double kCycleStartMin = 0.2;
// The marking per byte of threshold a heap is assumed to take before its
// first cycle has measured it: a single marker thread's rate, about 1.3 MB a
// ms, so a first cycle starts early rather than late.
constexpr double kDefaultMarkMsPerMB = 0.75;
// A cycle whose marking will not be done by kCycleTargetFill at the frame
// budget gets larger slices, up to kCyclePaceMaxFactor times the budget.
constexpr double kCyclePaceMaxFactor = 2.0;
// And a cycle still marking at this is finished now, one longer pause
// between frames, rather than by the heap's trigger inside a frame. While a
// cycle marks, the threshold the heap reports is its own plus a quarter of
// it (brass's headroom for an open cycle): the growth that would finish the
// cycle at an allocation. So the fills a cycle is paced and fallen back at
// are of that, and a cycle behind its estimate (one the boot started on a
// threshold left from a heap built in one turn) has that room to finish at
// its slices.
constexpr double kCycleFallbackFill = 0.9;
// The promotion rate's running average: the weight of each frame.
constexpr double kPromotionRateWeight = 0.05;
// The GC work a frame aims at, in ms: a minor collection
// due this frame comes out of it first, then a mark or sweep slice gets what
// is left, but a mark slice never less than kMinMarkSliceMs, so a program
// whose every frame fills eden still gets its marking done. The planet runs
// at 360 frames a second, 2.8 ms each; half a millisecond of that is the
// collector's.
constexpr double kFrameBudgetMs = 0.5;
// brass runs a slice on its marker threads only when its budget is over
// 0.2 ms (below that, starting and joining them costs too much of it), and a
// slice on one thread marks several times less: a shorter one is not worth
// having.
constexpr double kMinMarkSliceMs = 0.25;
// A sweep slice shorter than this waits for the next frame.
constexpr double kMinSweepSliceMs = 0.05;
// The finish marks the young generation in place with the old one and
// rescans the dirty cards, so its pause
// grows with the live young data. A cycle whose marking is done with eden
// this full runs a minor collection first, and a slice after it in the same
// slot, which leaves one frame's allocation in eden at the finish; what that
// minor promoted is grey, so that slice (and the next frames', if it is not
// enough) drain it before the finish, which then has only what the program
// shaded since.
constexpr double kPreFinishEdenFill = 0.1;

// The compiled functions' MIR bodies are released (Module::release_bodies:
// built again if a tier-up or deopt asks) on frames, not only when the page
// goes idle: a game draws every frame and never does, and Small Worlds held
// 1.6 GB of bodies it had run. The first release a while after the start,
// once the load's compile is done, then every kBodyReleasePeriodMs while the
// bodies held have grown past kBodyReleaseMinBytes.
// A release goes kBodyReleaseSliceBytes a frame (freeing 1.5 GB of bodies at
// once took 245 ms on an M2 Pro; a 2 MB slice took up to 2.7 ms, more than
// half a frame at 200 fps, so a slice is 1 MB).
constexpr double kBodyReleaseFirstMs = 20000.0;
constexpr double kBodyReleasePeriodMs = 30000.0;
constexpr uint64_t kBodyReleaseMinBytes = 32ull << 20;
constexpr size_t kBodyReleaseSliceBytes = 1u << 20;

// The marking cycle this file opened (hostCollectBetweenFrames). The heap may
// finish it itself (old-generation growth at an allocation, collectGarbage),
// so whether one is open is always read from the heap; this is the cycle's
// bookkeeping, for the policy and the log.
struct Cycle {
    bool open = false;
    bool markDone = false;  // the last slice drained the grey work: finish next
    bool preFinishMinor = false;  // the minor before the finish has run
    bool behind = false;          // a slice was paced above the frame budget
    bool sweeping = false;  // finished by this file, its sweep not yet done
    uint32_t frames = 0;
    uint32_t slices = 0;
    double startMs = 0.0;
    double markMs = 0.0;
    double sliceMaxMs = 0.0;
    double finishMs = 0.0;
    double sweepMs = 0.0;
    uint32_t sweepSlices = 0;
    uint64_t index = 0;
    double startFill = 0.0, finishFill = 0.0;
    double estimateMs = 0.0;  // the marking it was expected to take
    uint64_t threshold = 0;   // the threshold at its start, for the next estimate
};

struct HostGcState {
    double bodyReleaseWaitMs = kBodyReleaseFirstMs;
    bool bodyReleaseUnderWay = false;
    size_t bodyReleaseBytes = 0;
    size_t bodyReleaseSlices = 0;
    double bodyReleaseTotalMs = 0.0;
    double bodyReleaseLongestMs = 0.0;

    double idleAccumulatorMs = 0.0;
    double timeSinceLastGcMs = 0.0;
    double timeSinceSampleMs = 0.0;
    double pressureWaitedMs = 0.0;
    uint64_t bytesAfterLastGc = 0;
    bool collectedForCurrentIdle = false;
    bool pressurePending = false;
    // A collection the frame's policy decided on, run between frames.
    const char* requested = nullptr;
    // The page's boot data is still young: the first frames' slot collects it
    // with a marking cycle (bootCycle), started once a sweep left by the boot
    // is done, so it is promoted once rather than aged through two minor
    // collections mid-animation, and not in a stop-the-world full, which for a
    // page that built a large heap in its boot turn is that heap's whole marking
    // in one pause (94 ms at 1 GB), in the first frame.
    bool bootCollected = false;
    bool bootCycle = false;
    std::atomic<int> evalDepth{0};

    Cycle cycle;
    uint64_t cycles = 0;
    uint64_t cyclesFinished = 0;
    uint32_t lastCycleFrames = 0;
    // The pacing's measures: old growth a frame (a running average), the growth
    // last seen, and the marking a cycle took per MB of its threshold.
    double promotionPerFrame = 0.0;
    uint64_t lastOldGrowth = 0;
    double markMsPerMB = kDefaultMarkMsPerMB;
};

HostGcState& gcState() {
    return hostContext().slot<HostGcState>(HostSlot::Gc);
}

HostGcState* gcStateIfPresent() {
    return hostContext().slotIfPresent<HostGcState>(HostSlot::Gc);
}

// BRO_GC_LOG=1 logs every collection this file starts, with why and how long
// it took.
bool gcLogEnabled() {
    static const bool on = [] {
        const char* v = std::getenv("BRO_GC_LOG");
        return v && *v && !(v[0] == '0' && v[1] == '\0');
    }();
    return on;
}

void collectFor(const char* why);

// Collections the frame's policy decides on run after the frame is
// presented, not in the frame (hostCollectBetweenFrames).
void requestFor(const char* why) {
    auto& st = gcState();
    if (st.requested) return;
    st.requested = why;
}

bool underMemoryPressure() {
    auto& st = gcState();
    if (st.timeSinceLastGcMs < kPressureMinIntervalMs) return false;
    if (st.timeSinceSampleMs < kPressureSampleIntervalMs) return false;
    st.timeSinceSampleMs = 0.0;
    const uint64_t now = hostProcessPrivateBytes();
    if (now == 0) return false;
    if (st.bytesAfterLastGc == 0) {
        st.bytesAfterLastGc = now;
        return false;
    }
    // The baseline is taken at a cycle's finish, before its sweep and the
    // finalizers have given the native memory back: it follows the process
    // down, or each collection would wait for a quarter more than the last
    // one's peak (a page with 0.5 MB of wrappers a frame climbed to 21 GB).
    st.bytesAfterLastGc = std::min(st.bytesAfterLastGc, now);
    const uint64_t growth = std::max(kPressureMinGrowthBytes, st.bytesAfterLastGc / kPressureGrowthDivisor);
    return now > st.bytesAfterLastGc + growth;
}

// Compiled JS frames on the stack do not block a collection (their Values are
// stack-map roots the collector walks to); a host eval in progress does.
bool isExecutionStackActive() {
    auto* st = gcStateIfPresent();
    return st && st->evalDepth.load(std::memory_order_relaxed) > 0;
}

}  // namespace

void hostEnterEval() {
    gcState().evalDepth.fetch_add(1, std::memory_order_relaxed);
}

void hostLeaveEval() {
    gcState().evalDepth.fetch_sub(1, std::memory_order_relaxed);
}

HostEvalSuspend::HostEvalSuspend() : depth_(gcState().evalDepth.exchange(0, std::memory_order_relaxed)) {}

HostEvalSuspend::~HostEvalSuspend() {
    gcState().evalDepth.fetch_add(depth_, std::memory_order_relaxed);
}

bool isHostEvaluating() {
    auto* st = gcStateIfPresent();
    return st && st->evalDepth.load(std::memory_order_relaxed) > 0;
}

namespace {
// After a full collection, or a cycle's finish: the memory-pressure and idle
// clocks start over from what is left.
void noteFullCollected() {
    auto& st = gcState();
    st.requested = nullptr;
    st.bootCollected = true;
    st.bootCycle = false;
    st.pressurePending = false;
    st.timeSinceLastGcMs = 0.0;
    st.timeSinceSampleMs = 0.0;
    st.bytesAfterLastGc = hostProcessPrivateBytes();
}
}  // namespace

void hostCollectGarbage() {
    if (isExecutionStackActive()) {
        return;
    }
    // A cycle open now is finished by this collection (and a whole one run
    // after it), and a sweep left is completed: its bookkeeping goes with it.
    bronze::embed::collectGarbage();
    auto& st = gcState();
    if ((st.cycle.open || st.cycle.sweeping) && gcLogEnabled())
        LOG_INFO("gc: cycle %llu ended by a full collection after %u frames",
                 static_cast<unsigned long long>(st.cycle.index), st.cycle.frames);
    st.cycle = Cycle{};
    noteFullCollected();
    st.collectedForCurrentIdle = true;
}

bool hostGcLogEnabled() {
    return gcLogEnabled();
}

namespace {
void collectFor(const char* why) {
    if (!gcLogEnabled()) {
        hostCollectGarbage();
        return;
    }
    const uint64_t before = hostProcessPrivateBytes();
    const auto t0 = std::chrono::steady_clock::now();
    hostCollectGarbage();
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    LOG_INFO("gc: %s collection in %.1f ms, private %.1f -> %.1f MB", why, ms, before / 1048576.0,
             hostProcessPrivateBytes() / 1048576.0);
}
}  // namespace

uint64_t hostProcessPrivateBytes() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return static_cast<uint64_t>(pmc.PrivateUsage);
    return 0;
#elif defined(__linux__)
    unsigned long size = 0, resident = 0;
    FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f) return 0;
    const int got = std::fscanf(f, "%lu %lu", &size, &resident);
    std::fclose(f);
    if (got != 2) return 0;
    return static_cast<uint64_t>(resident) * static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
#elif defined(__APPLE__)
    // The task's physical footprint: what Activity Monitor calls its memory,
    // and macOS's measure of what a process costs the machine (without it the
    // memory-pressure collection never fired on macOS).
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return 0;
    return static_cast<uint64_t>(info.phys_footprint);
#else
    return 0;
#endif
}

void hostResetIdleGCTimer() {
    auto& st = gcState();
    st.idleAccumulatorMs = 0.0;
    st.timeSinceLastGcMs = 0.0;
    st.timeSinceSampleMs = 0.0;
    st.bytesAfterLastGc = 0;
    st.collectedForCurrentIdle = false;
    st.requested = nullptr;
    st.bootCollected = false;
    st.bootCycle = false;
}

namespace {
void releaseCompiledBodiesOnFrame(double delta) {
    auto& st = gcState();
    if (!st.bodyReleaseUnderWay) {
        st.bodyReleaseWaitMs -= delta;
        if (st.bodyReleaseWaitMs > 0.0) return;
        st.bodyReleaseWaitMs = kBodyReleasePeriodMs;
        if (compiledBodyStats().liveBytes < kBodyReleaseMinBytes) return;
        st.bodyReleaseBytes = 0;
        st.bodyReleaseSlices = 0;
        st.bodyReleaseTotalMs = 0.0;
        st.bodyReleaseLongestMs = 0.0;
    }
    bool finished = true;
    const auto t0 = std::chrono::steady_clock::now();
    st.bodyReleaseBytes += bronze::embed::releaseIdleCompiledBodies(kBodyReleaseSliceBytes, &finished);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    ++st.bodyReleaseSlices;
    st.bodyReleaseTotalMs += ms;
    st.bodyReleaseLongestMs = std::max(st.bodyReleaseLongestMs, ms);
    st.bodyReleaseUnderWay = !finished;
    if (finished && st.bodyReleaseBytes > 0)
        LOG_INFO("js: released %.1f MB of compiled function bodies over %zu frames, %.1f ms (longest %.2f ms)",
                 st.bodyReleaseBytes / 1048576.0, st.bodyReleaseSlices, st.bodyReleaseTotalMs, st.bodyReleaseLongestMs);
}
}  // namespace

void hostNotifyIdleFrame(double dtMs) {
    if (!isWebHostGlobalsInstalled()) return;
    if (isExecutionStackActive()) return;

    auto& st = gcState();
    const double delta = (dtMs > 0.0) ? dtMs : 16.67;
    releaseCompiledBodiesOnFrame(delta);
    st.timeSinceLastGcMs += delta;
    st.timeSinceSampleMs += delta;

    const bool microtasks = bronze::embed::microtasksPending();
    const bool rafs = hasPendingAnimationFrames();
    const bool brokit = brokitHasWorkInFlight();
    const bool isQuiescent = (!microtasks && !rafs && !brokit);

    if (isQuiescent) {
        st.idleAccumulatorMs += delta;
        if (!st.collectedForCurrentIdle && st.idleAccumulatorMs >= kIdleQuiescentThresholdMs)
            requestFor("idle");
        else if (st.timeSinceLastGcMs >= kIdlePeriodicIntervalMs)
            requestFor("periodic");
        else if (st.pressurePending && st.idleAccumulatorMs >= kPressureQuietMs)
            requestFor("pressure (quiet)");
    } else {
        st.idleAccumulatorMs = 0.0;
        st.collectedForCurrentIdle = false;
        // Under pressure a busy page is collected at its next quiescent
        // frame, or, if it never has one, once the pressure has waited
        // kPressureMaxWaitMs: not in the frame that made it (a big bitmap
        // arriving is a frame the page is busy showing it).
        if (!st.pressurePending && underMemoryPressure()) {
            st.pressurePending = true;
            st.pressureWaitedMs = 0.0;
        } else if (st.pressurePending) {
            st.pressureWaitedMs += delta;
            if (st.pressureWaitedMs >= kPressureMaxWaitMs) {
                requestFor("pressure (busy)");
            }
        }
    }
}

namespace {

double msSince(std::chrono::steady_clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// One frame's GC work, for the frame recorder and the log.
struct FrameGc {
    uint32_t work = 0;
    double minorMs = 0.0, startMs = 0.0, markMs = 0.0, finishMs = 0.0, sweepMs = 0.0, fullMs = 0.0;
    const char* note = nullptr;

    double total() const { return minorMs + startMs + markMs + finishMs + sweepMs + fullMs; }
    void log() const {
        if (!work || !gcLogEnabled()) return;
        char parts[256];
        int n = 0;
        auto part = [&](const char* name, double ms) {
            if (ms > 0.0 && n < static_cast<int>(sizeof parts))
                n += std::snprintf(parts + n, sizeof parts - n, " %s %.3f", name, ms);
        };
        part("minor", minorMs);
        part("start", startMs);
        part("mark", markMs);
        part("finish", finishMs);
        part("sweep", sweepMs);
        part("full", fullMs);
        LOG_INFO("gc: between frames %.3f ms:%s%s%s", total(), n ? parts : "", note ? " | " : "", note ? note : "");
    }
};

void runMinor(FrameGc& f) {
    const auto t0 = std::chrono::steady_clock::now();
    bronze::embed::collectYoungGarbage();
    f.minorMs = msSince(t0);
    f.work |= kGcWorkMinor;
}

bool minorIsDue(const bronze::embed::HeapPressure& p) {
    return p.edenCapacity > 0 &&
           static_cast<double>(p.edenUsed) >= kBetweenFramesEdenFill * static_cast<double>(p.edenCapacity);
}

void minorIfDue(const bronze::embed::HeapPressure& p, FrameGc& f) {
    if (!minorIsDue(p)) return;
    runMinor(f);
}

double fillOf(const bronze::embed::HeapPressure& p) {
    return p.fullThreshold > 0 ? static_cast<double>(p.oldGrowth) / static_cast<double>(p.fullThreshold) : 0.0;
}

// The old generation's growth since the last frame, into the promotion rate.
// A finish or full collection starts the growth over: that frame is skipped.
void notePromotion(const bronze::embed::HeapPressure& p) {
    auto& st = gcState();
    if (p.oldGrowth >= st.lastOldGrowth) {
        const double delta = static_cast<double>(p.oldGrowth - st.lastOldGrowth);
        st.promotionPerFrame += kPromotionRateWeight * (delta - st.promotionPerFrame);
    }
    st.lastOldGrowth = p.oldGrowth;
}

// Frames until the old generation grows to `fill` of its threshold at the
// promotion rate; a very large number when it is not growing.
double framesUntil(const bronze::embed::HeapPressure& p, double fill) {
    const double room = fill * static_cast<double>(p.fullThreshold) - static_cast<double>(p.oldGrowth);
    if (room <= 0.0) return 0.0;
    const double rate = gcState().promotionPerFrame;
    if (rate <= 1.0) return 1e12;
    return room / rate;
}

// The marking a cycle started now is expected to take, in ms: the last
// cycle's rate for its threshold (about the old generation's live bytes
// after the last collection, growth_factor 1) at this one.
double markEstimateMs(const bronze::embed::HeapPressure& p) {
    return gcState().markMsPerMB * static_cast<double>(p.fullThreshold) / 1048576.0;
}

// Whether a cycle starts this frame: once the growth left to
// kCycleTargetFill is no more than its estimated marking (with the margin)
// needs at the frame budget, never below kCycleStartMin, always by
// kBetweenFramesOldFill.
bool cycleDue(const bronze::embed::HeapPressure& p, double fill) {
    if (p.fullThreshold == 0) return false;
    if (fill >= kBetweenFramesOldFill) return true;
    if (fill < kCycleStartMin) return false;
    const double needed = kCyclePaceMargin * markEstimateMs(p) / kFrameBudgetMs + kCycleFinishFrames;
    return framesUntil(p, kCycleTargetFill) <= needed;
}

// A mark slice's budget: the frame's budget, or more (up to
// kCyclePaceMaxFactor times it) when the marking the estimate says is left
// would not be done by kCycleTargetFill at it. The start left the margin for
// a cycle that marks what was estimated; past the estimate, a quarter of it
// is taken to be left.
double markBudgetMs(const bronze::embed::HeapPressure& p) {
    const auto& c = gcState().cycle;
    const double budget = kFrameBudgetMs;
    const double left = std::max(c.estimateMs - c.markMs, 0.25 * c.estimateMs);
    const double frames = std::max(1.0, framesUntil(p, kCycleTargetFill) - kCycleFinishFrames);
    return std::clamp(left / frames, budget, kCyclePaceMaxFactor * budget);
}

void openCycle(double startMs, const bronze::embed::HeapPressure& p) {
    auto& st = gcState();
    st.cycle = Cycle{};
    st.cycle.open = true;
    st.cycle.frames = 1;
    st.cycle.startMs = startMs;
    st.cycle.index = ++st.cycles;
    st.cycle.startFill = fillOf(p);
    st.cycle.estimateMs = markEstimateMs(p);
    st.cycle.threshold = p.fullThreshold;
}

bool tryOpenCycle(const bronze::embed::HeapPressure& p, FrameGc& f, bool due) {
    const auto t0 = std::chrono::steady_clock::now();
    if (!bronze::embed::startGcCycle()) return false;
    f.startMs = msSince(t0);
    f.work |= kGcWorkStart;
    openCycle(f.startMs, p);
    auto& st = gcState();
    if (st.bootCycle && !due) f.note = "boot";
    st.bootCycle = false;
    return true;
}

void finishCycle(FrameGc& f, double fill, const char* why) {
    const auto t0 = std::chrono::steady_clock::now();
    bronze::embed::finishGcCycle();
    f.finishMs = msSince(t0);
    f.work |= kGcWorkFinish;
    if (why) f.note = why;
    auto& st = gcState();
    st.cycle.finishMs = f.finishMs;
    st.cycle.finishFill = fill;
    // The marking it took, for the next one's estimate. Cycles opened on an
    // almost-empty old generation (boot, memory pressure) mark far less than a
    // full threshold and must not pull the rate down; an early fallback finish
    // may still push an underestimate upward using its mark + finish pause.
    if (st.cycle.threshold > 0) {
        const double thresholdMB = static_cast<double>(st.cycle.threshold) / 1048576.0;
        if (st.cycle.markDone && st.cycle.startFill >= kCycleStartMin) {
            st.markMsPerMB = st.cycle.markMs / thresholdMB;
        } else if (!st.cycle.markDone) {
            st.markMsPerMB = std::max(st.markMsPerMB, (st.cycle.markMs + st.cycle.finishMs) / thresholdMB);
        }
    }
    ++st.cyclesFinished;
    st.lastCycleFrames = st.cycle.frames;
    st.cycle.open = false;
    st.cycle.markDone = false;
    st.cycle.sweeping = true;
    st.lastOldGrowth = 0;
    noteFullCollected();
}

// The cycle's summary, once its sweep is done (or the heap took it over).
void logCycleEnd(const char* how) {
    if (!gcLogEnabled()) return;
    const auto& st = gcState();
    const Cycle& c = st.cycle;
    LOG_INFO("gc: cycle %llu %s: %u frames from %.0f%% to %.0f%% of the threshold, start %.3f ms, %u mark slices "
             "%.3f ms (estimated %.3f, longest %.3f), finish %.3f ms, %u sweep slices %.3f ms%s; promotion %.1f KB "
             "a frame, marking %.3f ms a MB",
             static_cast<unsigned long long>(c.index), how, c.frames, c.startFill * 100.0, c.finishFill * 100.0,
             c.startMs, c.slices, c.markMs, c.estimateMs, c.sliceMaxMs, c.finishMs, c.sweepSlices, c.sweepMs,
             c.behind ? ", slices paced up" : "", st.promotionPerFrame / 1024.0, st.markMsPerMB);
}

// The incremental half of the between-frames policy: a cycle started when
// it is due (cycleDue), then each frame a slice of what its budget has left
// after a minor collection, the finish in a frame of its own once a slice
// drained the grey work, then sweep slices.
void cycleStep(bronze::embed::HeapPressure p, FrameGc& f) {
    using clock = std::chrono::steady_clock;
    auto& st = gcState();
    double fill = fillOf(p);
    notePromotion(p);
    if (st.cycle.open && !p.marking) {
        // Finished by the heap's own trigger or a full collection: the pause
        // happened where the heap wanted it.
        logCycleEnd("finished by the heap");
        st.cycle = Cycle{};
    }
    if (p.marking && st.cycle.open) {
        ++st.cycle.frames;
        const bool minorDue = !(f.work & kGcWorkMinor) && minorIsDue(p);
        const double postMinorFill =
            p.fullThreshold > 0
                ? (static_cast<double>(p.oldGrowth) + static_cast<double>(minorDue ? p.edenUsed : 0)) /
                      static_cast<double>(p.fullThreshold)
                : 0.0;
        if (fill >= kCycleFallbackFill || postMinorFill >= kCycleFallbackFill) {
            st.cycle.behind = true;
            finishCycle(f, fill, "fallback: the old generation reached 90% of its threshold while marking");
            return;
        }
        if (st.cycle.markDone) {
            const double preFinishFill =
                p.fullThreshold > 0
                    ? (static_cast<double>(p.oldGrowth) + static_cast<double>(p.edenUsed)) /
                          static_cast<double>(p.fullThreshold)
                    : 0.0;
            if (!st.cycle.preFinishMinor && p.edenCapacity > 0 &&
                static_cast<double>(p.edenUsed) >= kPreFinishEdenFill * static_cast<double>(p.edenCapacity) &&
                preFinishFill < kCycleFallbackFill) {
                st.cycle.preFinishMinor = true;
                // What it promotes is grey: a slice in this slot drains it
                // (more slices after, if it does not), so the finish has
                // one frame's allocation young rather than two.
                st.cycle.markDone = false;
                runMinor(f);
                f.note = "before the finish";
            } else {
                // The frame's work is the finish alone: the young data it
                // marks is the last minor's survivors and about a frame's
                // allocation, the grey work what the program shaded since
                // the last slice.
                finishCycle(f, fill, nullptr);
                return;
            }
        }
        if (!(f.work & kGcWorkMinor)) minorIfDue(p, f);
        if ((f.work & kGcWorkMinor) && !bronze::embed::heapPressure().marking) {
            // The minor promoted past the full threshold, and the heap's
            // escalation to a full collection finished the cycle: no slice
            // is left to mark (brass stops the process on one).
            logCycleEnd("finished by the heap after a minor");
            st.cycle = Cycle{};
            return;
        }
        const double paced = markBudgetMs(p);
        if (paced > kFrameBudgetMs) {
            st.cycle.behind = true;
            f.note = "paced: a larger slice to finish in time";
        }
        const double budget = std::max(kMinMarkSliceMs, paced - f.total());
        const auto t0 = clock::now();
        st.cycle.markDone = bronze::embed::gcMarkSlice(static_cast<uint64_t>(budget * 1e6));
        f.markMs = msSince(t0);
        f.work |= kGcWorkMark;
        ++st.cycle.slices;
        st.cycle.markMs += f.markMs;
        st.cycle.sliceMaxMs = std::max(st.cycle.sliceMaxMs, f.markMs);
        return;
    }
    if (p.marking) {
        // A cycle someone else opened: theirs to drive, and the boot's.
        st.bootCycle = false;
        return;
    }
    const bool minorDue = minorIsDue(p);
    const bool dueNow =
        cycleDue(p, fill) ||
        (minorDue && p.fullThreshold > 0 &&
         (static_cast<double>(p.oldGrowth) + static_cast<double>(p.edenUsed)) >=
             kBetweenFramesOldFill * static_cast<double>(p.fullThreshold));
    if (!p.sweeping && (dueNow || st.bootCycle)) {
        if (st.cycle.sweeping) {
            // Swept by the allocator, or by a full collection.
            logCycleEnd("swept by the heap");
            st.cycle = Cycle{};
        }
        tryOpenCycle(p, f, dueNow);
        return;
    }
    minorIfDue(p, f);
    if (f.work & kGcWorkMinor) {
        p = bronze::embed::heapPressure();
        fill = fillOf(p);
        if (p.marking) {
            st.bootCycle = false;
            return;
        }
    }
    const double budget = kFrameBudgetMs - f.total();
    // The boot's cycle waits for the sweep like a paced one (it is not due:
    // its start would finish the sweep in its own pause).
    const bool due = cycleDue(p, fill);
    const bool wanted = due || st.bootCycle;
    if (p.sweeping) {
        if (budget < kMinSweepSliceMs && !due) return;
        const auto t0 = clock::now();
        const bool swept =
            bronze::embed::gcSweepSlice(static_cast<uint64_t>(std::max(budget, kMinSweepSliceMs) * 1e6));
        f.sweepMs = msSince(t0);
        f.work |= kGcWorkSweep;
        if (st.cycle.sweeping) {
            st.cycle.sweepMs += f.sweepMs;
            ++st.cycle.sweepSlices;
            if (swept) {
                logCycleEnd("swept");
                st.cycle = Cycle{};
            }
        }
        // A cycle starts only once the last one is swept (its start would
        // finish the sweep in its own pause), unless it is due.
        if (!swept && !due) return;
    } else if (st.cycle.sweeping) {
        // Swept by the allocator, or by a full collection.
        logCycleEnd("swept by the heap");
        st.cycle = Cycle{};
    }
    if (!wanted) return;
    tryOpenCycle(p, f, due);
}

}  // namespace

HostGcCycleStats hostGcCycleStats() {
    HostGcCycleStats out;
    if (auto* st = gcStateIfPresent()) {
        out.finished = st->cyclesFinished;
        out.lastFrames = st->lastCycleFrames;
        out.open = st->cycle.open;
    }
    return out;
}

void hostStartGcHelpers() {
    static bool started = false;
    if (started || !isWebHostGlobalsInstalled()) return;
    started = true;
    const auto t0 = std::chrono::steady_clock::now();
    const unsigned helpers = bronze::embed::startGcHelperThreads();
    if (gcLogEnabled()) LOG_INFO("gc: %u helper threads started in %.3f ms", helpers, msSince(t0));
}

uint32_t hostCollectBetweenFrames() {
    if (!isWebHostGlobalsInstalled()) return 0;
    if (isExecutionStackActive()) return 0;
    // The first slot after a frame is presented: the helpers start here
    // rather than in the first collection that wants them.
    hostStartGcHelpers();
    auto& st = gcState();
    FrameGc f;
    if (!st.bootCollected) {
        st.bootCollected = true;
        st.bootCycle = true;
        // External memory's ask for a full collection (ArrayBuffers a
        // Worker transfers in: a mesh, a decoded image) comes here instead
        // of stopping the world at the page's next allocation.
        bronze::embed::deferExternalPressure(true);
    }
    // A busy page under memory pressure (the process grown, or external
    // buffers made) is collected by a cycle like any other (its native
    // memory comes back at the finish, a few frames on) rather than in one
    // pause in the middle of what keeps it busy.
    const bool external = bronze::embed::takeExternalPressure();
    const bool busy = st.requested && std::strcmp(st.requested, "pressure (busy)") == 0;
    if (external || busy) {
        if (busy) st.requested = nullptr;
        st.pressurePending = false;
        st.timeSinceLastGcMs = 0.0;
        const bronze::embed::HeapPressure p = bronze::embed::heapPressure();
        if (!p.marking) {
            const auto t0 = std::chrono::steady_clock::now();
            if (bronze::embed::startGcCycle()) {
                f.startMs = msSince(t0);
                f.work |= kGcWorkStart;
                openCycle(f.startMs, p);
                f.note = busy ? "memory pressure" : "external memory";
            }
        }
        f.log();
        return f.work;
    }
    // What is left stops the world: the idle, periodic and quiet-pressure
    // collections are asked for only on a quiescent page (no animation frame
    // pending, nothing in flight), whose next frame is not waiting on this
    // one, and which wants its memory back now rather than a cycle's frames
    // on.
    if (st.requested) {
        const auto t0 = std::chrono::steady_clock::now();
        collectFor(st.requested);
        f.fullMs = msSince(t0);
        f.work |= kGcWorkFull;
        f.log();
        return f.work;
    }
    cycleStep(bronze::embed::heapPressure(), f);
    f.log();
    return f.work;
}

}  // namespace bro::bronze_host
