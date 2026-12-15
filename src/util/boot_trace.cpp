// The boot's timeline (boot_trace.h).

#include "util/boot_trace.h"
#include "util/crash_handler.h"
#include "util/log.h"
#include "util/page_pump.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#include <pthread.h>
#endif

namespace bro::util {

namespace {

using Clock = std::chrono::steady_clock;
const Clock::time_point kStart = Clock::now();

double sinceStart() { return std::chrono::duration<double, std::milli>(Clock::now() - kStart).count(); }

struct Record {
    double t;
    char kind;  // 'p' present, 'u' pump, 'm' mark
    std::string what, detail;
};

struct Trace {
    std::mutex mutex;
    FILE* file = nullptr;
    double endAt = 60000.0;
    std::vector<Record> records;
};

std::atomic<int> g_state{-1};  // -1 unread, 0 off, 1 on
Trace* g_trace = nullptr;

void endLocked(Trace& tr);

void atExit() { bootTraceEnd(); }

void addMark(const char* what, const std::string& detail);

// BRO_BOOT_TRACE_STACKS=<ms>: the page thread's stack, logged once in each
// stretch it goes that long without a pump (outside the OS's own pump), so
// what held it is named. Detached: it reads only atomics and ends with the
// trace.
// BRO_BOOT_TRACE_STACKS_ALL=1: every other thread's too (macOS), to see what
// holds a lock the page thread waits on.
void dumpOtherThreads(const char* what) {
#if defined(__APPLE__)
    thread_act_array_t threads = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &threads, &count) != KERN_SUCCESS) return;
    const mach_port_t self = pthread_mach_thread_np(pthread_self());
    for (mach_msg_type_number_t i = 0; i < count; ++i) {
        if (threads[i] != self) {
            if (pthread_t t = pthread_from_mach_thread_np(threads[i]);
                t && reinterpret_cast<uint64_t>(t) != pageThreadNativeId()) {
                std::string label = std::string(what) + ", another thread";
                dumpThreadBacktrace(reinterpret_cast<uint64_t>(t), label.c_str());
            }
        }
        mach_port_deallocate(mach_task_self(), threads[i]);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(threads), count * sizeof(thread_act_t));
#else
    (void)what;
#endif
}

void startStallStacks(double thresholdMs, double endAtMs) {
    const char* all = std::getenv("BRO_BOOT_TRACE_STACKS_ALL");
    const bool allThreads = all && *all == '1';
    std::thread([thresholdMs, endAtMs, allThreads] {
        // Within one stall: a stack each 40 ms, up to 8, so a stall that
        // moves from one wait to another names each.
        int reported = 0;
        double lastAt = 0;
        while (sinceStart() < endAtMs) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (pageThreadNativeId() == 0) continue;
            const double gap = msSinceLastPagePump();
            if (gap < thresholdMs || pageThreadInOsPump()) {
                if (gap < thresholdMs) reported = 0;
                continue;
            }
            if (reported >= 8 || (reported > 0 && sinceStart() - lastAt < 40)) continue;
            ++reported;
            lastAt = sinceStart();
            char what[64];
            std::snprintf(what, sizeof(what), "no pump for %.0f ms", gap);
            addMark("stall stack", what);
            dumpThreadBacktrace(pageThreadNativeId(), what);
            if (allThreads) dumpOtherThreads(what);
        }
    }).detach();
}

Trace* trace() {
    int s = g_state.load(std::memory_order_acquire);
    if (s == 0) return nullptr;
    if (s < 0) {
        static std::once_flag once;
        std::call_once(once, [] {
            const char* path = std::getenv("BRO_BOOT_TRACE");
            if (!path || !*path) {
                g_state.store(0, std::memory_order_release);
                return;
            }
            auto* tr = new Trace;
            tr->file = std::fopen(path, "w");
            if (!tr->file) {
                LOG_WARN("BRO_BOOT_TRACE: cannot write %s", path);
                delete tr;
                g_state.store(0, std::memory_order_release);
                return;
            }
            if (const char* secs = std::getenv("BRO_BOOT_TRACE_SECS"); secs && *secs)
                tr->endAt = std::max(1.0, std::atof(secs)) * 1000.0;
            tr->records.reserve(16384);
            g_trace = tr;
            std::atexit(atExit);
            g_state.store(1, std::memory_order_release);
            if (const char* stacks = std::getenv("BRO_BOOT_TRACE_STACKS"); stacks && *stacks)
                startStallStacks(std::max(20.0, std::atof(stacks)), tr->endAt);
        });
        s = g_state.load(std::memory_order_acquire);
        if (s != 1) return nullptr;
    }
    return g_trace;
}

void jsonString(std::string& out, const std::string& s) {
    out += '"';
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else {
            out += c;
        }
    }
    out += '"';
}

const char* kindName(char k) { return k == 'p' ? "present" : k == 'u' ? "pump" : "mark"; }

void writeLine(Trace& tr, const Record& r) {
    std::string line;
    char head[64];
    std::snprintf(head, sizeof(head), "{\"t\":%.1f,\"k\":\"%s\",\"w\":", r.t, kindName(r.kind));
    line += head;
    jsonString(line, r.what);
    if (!r.detail.empty()) {
        line += ",\"d\":";
        jsonString(line, r.detail);
    }
    line += "}\n";
    std::fputs(line.c_str(), tr.file);
    std::fflush(tr.file);
}

void add(char kind, const char* what, const std::string& detail) {
    Trace* tr = trace();
    if (!tr) return;
    std::lock_guard<std::mutex> lock(tr->mutex);
    if (!tr->file) return;
    Record r{sinceStart(), kind, what ? what : "", detail};
    if (r.t > tr->endAt) {
        endLocked(*tr);
        return;
    }
    writeLine(*tr, r);
    tr->records.push_back(std::move(r));
}

struct Gap {
    double from = 0, to = 0;
    std::string during;  // the marks inside it, and the last one before it
};

// The longest stretches between records of `kind`, from the first of them.
std::vector<Gap> longestGaps(const std::vector<Record>& recs, char kind, size_t keep, double minMs) {
    std::vector<Gap> gaps;
    double last = -1.0;
    std::string lastMark, inside;
    for (const Record& r : recs) {
        if (r.kind == 'm') {
            std::string m = r.what + (r.detail.empty() ? "" : " (" + r.detail + ")");
            if (last >= 0.0) {
                if (!inside.empty()) inside += "; ";
                inside += m;
            }
            lastMark = std::move(m);
            continue;
        }
        if (r.kind != kind) continue;
        if (last >= 0.0 && r.t - last >= minMs)
            gaps.push_back({last, r.t,
                            (inside.empty() ? "after " + lastMark : inside) + " [ended by " + r.what + "]"});
        last = r.t;
        inside.clear();
    }
    std::sort(gaps.begin(), gaps.end(), [](const Gap& a, const Gap& b) { return a.to - a.from > b.to - b.from; });
    if (gaps.size() > keep) gaps.resize(keep);
    return gaps;
}

void writeGaps(Trace& tr, const char* name, const std::vector<Gap>& gaps) {
    for (const Gap& g : gaps) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "%.0f ms from %.0f to %.0f", g.to - g.from, g.from, g.to);
        writeLine(tr, Record{g.to, 'm', std::string("gap ") + name, std::string(buf) + ": " + g.during});
    }
}

void endLocked(Trace& tr) {
    if (!tr.file) return;
    const auto presentGaps = longestGaps(tr.records, 'p', 8, 34.0);
    const auto pumpGaps = longestGaps(tr.records, 'u', 5, 34.0);
    size_t presents = 0, pumps = 0;
    double firstPresent = -1.0;
    for (const Record& r : tr.records) {
        if (r.kind == 'p') {
            ++presents;
            if (firstPresent < 0.0) firstPresent = r.t;
        }
        if (r.kind == 'u') ++pumps;
    }
    writeGaps(tr, "present", presentGaps);
    writeGaps(tr, "pump", pumpGaps);
    char sum[256];
    std::snprintf(sum, sizeof(sum),
                  "%zu presents (first at %.0f ms), %zu pumps; longest without a present %.0f ms, without a pump %.0f ms",
                  presents, firstPresent, pumps, presentGaps.empty() ? 0.0 : presentGaps[0].to - presentGaps[0].from,
                  pumpGaps.empty() ? 0.0 : pumpGaps[0].to - pumpGaps[0].from);
    writeLine(tr, Record{sinceStart(), 'm', "summary", sum});
    LOG_INFO("boot trace: %s", sum);
    for (const Gap& g : presentGaps)
        LOG_INFO("boot trace: no present for %.0f ms (%.0f-%.0f): %s", g.to - g.from, g.from, g.to, g.during.c_str());
    std::fclose(tr.file);
    tr.file = nullptr;
    tr.records.clear();
    tr.records.shrink_to_fit();
}

}  // namespace

bool bootTraceOn() {
    Trace* tr = trace();
    return tr && tr->file;
}

void bootMark(const char* what, const std::string& detail) { add('m', what, detail); }

namespace {
void addMark(const char* what, const std::string& detail) { add('m', what, detail); }
}  // namespace
void bootPresent(const char* what) { add('p', what, {}); }
void bootPump(const char* why) { add('u', why, {}); }

void bootTraceEnd() {
    if (g_state.load(std::memory_order_acquire) != 1 || !g_trace) return;
    std::lock_guard<std::mutex> lock(g_trace->mutex);
    endLocked(*g_trace);
}

}  // namespace bro::util
