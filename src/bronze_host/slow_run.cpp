#include "bronze_host/slow_run.h"

#include "embed/embed_profiler.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace bro::bronze_host {
namespace {

namespace ev = bronze::embed;
namespace rt = bronze::runtime;
using Clock = std::chrono::steady_clock;

constexpr double kQuiet = 3.0;    // seconds before the sampler starts
constexpr double kFirst = 10.0;   // before the first report

using Line = std::pair<std::string, uint32_t>;

struct Place {
    double seconds = 0;
    std::map<std::vector<Line>, double> from;   // the calls around it, innermost first
};

struct Watch {
    std::mutex mutex;
    std::condition_variable wake;
    std::thread thread;
    bool stop = false, sampling = false;
    Clock::time_point start = Clock::now();
    std::map<Line, Place> places;
    double seen = 0, outside = 0;   // seconds sampled, and those of them in no script
    std::map<std::string, std::vector<std::string>> sources;
};
Watch* g_watch = nullptr;

double secondsSince(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

// Under the mutex.
void take(Watch& w) {
    if (!w.sampling) return;
    w.sampling = false;
    rt::ProfilerStopOptions options;
    options.functions = false;
    options.lines = [](std::string_view file) { return !file.empty(); };
    rt::ProfilerResult r;
    std::string error;
    if (!ev::profilerStop(options, r, &error) || r.samples == 0) return;
    const double each = r.durationMs / 1000.0 / double(r.samples);
    for (const rt::ProfilerLineStack& s : r.lineStacks) {
        const double t = double(s.count) * each;
        w.seen += t;
        if (s.lines.empty()) {
            w.outside += t;
            continue;
        }
        std::vector<Line> around;
        for (size_t i = 1; i < s.lines.size() && around.size() < 3; ++i) around.emplace_back(s.lines[i].file, s.lines[i].line);
        Place& p = w.places[{s.lines[0].file, s.lines[0].line}];
        p.seconds += t;
        p.from[around] += t;
    }
}

void begin(Watch& w) {
    if (w.sampling || ev::profilerRunning()) return;
    rt::ProfilerOptions options;
    options.hz = 50;
    std::string error;
    w.sampling = ev::profilerStart(options, &error);
}

std::string sourceOf(Watch& w, const Line& at) {
    auto [it, fresh] = w.sources.try_emplace(at.first);
    if (fresh) {
        std::ifstream in(std::filesystem::path(std::u8string(at.first.begin(), at.first.end())));
        for (std::string line; std::getline(in, line);) it->second.push_back(std::move(line));
    }
    if (at.second == 0 || at.second > it->second.size()) return {};
    std::string s = it->second[at.second - 1];
    const size_t from = s.find_first_not_of(" \t"), to = s.find_last_not_of(" \t\r");
    if (from == std::string::npos) return {};
    s = s.substr(from, to - from + 1);
    if (s.size() > 100) s = s.substr(0, 97) + "...";
    return s;
}

std::string nameOf(const Line& at) {
    const size_t cut = at.first.find_last_of("/\\");
    return (cut == std::string::npos ? at.first : at.first.substr(cut + 1)) + ":" + std::to_string(at.second);
}

void report(Watch& w, bool last) {
    if (w.seen < 1.0) return;
    std::vector<std::pair<Line, const Place*>> order;
    for (const auto& [at, p] : w.places) order.emplace_back(at, &p);
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.second->seconds > b.second->seconds; });
    std::string out;
    char text[64];
    std::snprintf(text, sizeof text, "[slow] %.0f s %s. The page's thread was at:\n", secondsSince(w.start), last ? "in all" : "so far");
    out += text;
    const auto row = [&](double seconds, const std::string& what) {
        std::snprintf(text, sizeof text, "[slow] %5.1f s %3.0f%%  ", seconds, 100 * seconds / w.seen);
        out += text + what + "\n";
    };
    size_t shown = 0;
    for (const auto& [at, p] : order) {
        if (shown == 6 || p->seconds < 0.03 * w.seen) break;
        ++shown;
        row(p->seconds, nameOf(at) + "  " + sourceOf(w, at));
        const auto most = std::max_element(p->from.begin(), p->from.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        for (const Line& l : most->first) out += "[slow]                 from " + nameOf(l) + "  " + sourceOf(w, l) + "\n";
    }
    if (w.outside >= 0.03 * w.seen) row(w.outside, "the engine, outside any script");
    if (last) out += "[slow] By function, and inside the engine: bro.profiler (docs/profiler-api.js).\n";
    std::fputs(out.c_str(), stderr);
    std::fflush(stderr);
}

void run(Watch& w) {
    std::unique_lock lock(w.mutex);
    const auto until = [&](double at) {
        const auto left = std::chrono::duration<double>(at - secondsSince(w.start));
        return !w.wake.wait_for(lock, left, [&] { return w.stop; });
    };
    if (!until(kQuiet)) return;
    begin(w);
    for (double next = kFirst; until(next); next = next < 30 ? 30 : next * 2) {
        take(w);
        report(w, false);
        begin(w);
    }
}

} // namespace

void startSlowRunWatch() {
    const char* const said = std::getenv("BRO_SLOW_RUN");
    if (g_watch || (said && said[0] == '0')) return;
    g_watch = new Watch;
    g_watch->thread = std::thread([w = g_watch] { run(*w); });
}

void endSlowRunWatch() {
    Watch* const w = g_watch;
    if (!w) return;
    g_watch = nullptr;
    {
        std::lock_guard lock(w->mutex);
        w->stop = true;
    }
    w->wake.notify_all();
    w->thread.join();
    take(*w);
    if (secondsSince(w->start) >= kFirst) report(*w, true);
    delete w;
}

void pauseSlowRunWatch() {
    if (!g_watch) return;
    std::lock_guard lock(g_watch->mutex);
    take(*g_watch);
}

bool slowRunWatchSampling() {
    if (!g_watch) return false;
    std::lock_guard lock(g_watch->mutex);
    return g_watch->sampling;
}

} // namespace bro::bronze_host
