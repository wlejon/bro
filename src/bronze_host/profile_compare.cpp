// Two profiles set against each other (profile_report.h): what each function,
// line, part of the frame and GPU pass took per frame before and after, and
// which of the changes are more than chance.

#include "bronze_host/profile_report.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <map>

namespace bro::bronze_host {
namespace {

std::string baseName(const std::string& path) {
    const size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

/// One side's times by name. Names leave out what an edit elsewhere in a file
/// moves: a function's line, and a line's number where its text is known.
struct Side {
    std::map<std::pair<std::string, std::string>, double> sampled;  // (what, name) -> ms of the profile
    std::map<std::pair<std::string, std::string>, double> perFrame; // GPU times, already a frame's
    std::map<std::string, uint32_t> lineOf;                         // a line row's name -> its number there
    double divisor = 1;  // frames, or seconds
    double sampleMs = 0;
};

Side sideOf(const ProfileReport& p, bool perFrame) {
    Side s;
    s.divisor = std::max(perFrame ? double(p.frames.count) : p.durationMs / 1000.0, 1e-9);
    s.sampleMs = p.sampleMs;
    for (const auto& x : p.phases) {
        if (x.name != "pacing" && x.name != "outside a frame") s.sampled[{"phase", x.name}] += x.ms;
    }
    for (const auto& f : p.functions) {
        const std::string name = f.kind == "js" ? f.name + (f.file.empty() ? "" : " (" + baseName(f.file) + ")")
                                                : shortFunctionName(f.name) + " [" + f.module + "]";
        s.sampled[{"function", name}] += f.selfMs;
    }
    for (const auto& l : p.lines) {
        const std::string name =
            baseName(l.file) + "  " + (l.source.empty() ? l.function + ":" + std::to_string(l.line) : l.source);
        s.sampled[{"line", name}] += l.ms;
        s.lineOf[name] = l.line;
    }
    for (const auto& w : p.waits) s.sampled[{"wait", w.name}] += w.ms;
    for (const auto& g : p.gpu.passes) s.perFrame[{"pass", g.name}] += g.ms;
    for (const auto& g : p.gpu.compute) s.perFrame[{"pass", g.name + " (async compute)"}] += g.ms;
    for (const auto& k : p.gpu.kernels) s.perFrame[{"kernel", k.name}] += k.ms / s.divisor;
    return s;
}

double valueIn(const std::map<std::pair<std::string, std::string>, double>& of,
               const std::pair<std::string, std::string>& key) {
    const auto it = of.find(key);
    return it == of.end() ? 0.0 : it->second;
}

template <class Map>
std::vector<std::pair<std::string, std::string>> keysOf(const Map& a, const Map& b) {
    std::vector<std::pair<std::string, std::string>> keys;
    for (const auto& [key, ms] : a) keys.push_back(key);
    for (const auto& [key, ms] : b) {
        if (!a.contains(key)) keys.push_back(key);
    }
    return keys;
}

} // namespace

ProfileComparison compareProfiles(const ProfileReport& before, const ProfileReport& after) {
    ProfileComparison c;
    const bool perFrame = before.frames.count > 0 && after.frames.count > 0;
    c.per = perFrame ? "frame" : "second";
    const Side a = sideOf(before, perFrame), b = sideOf(after, perFrame);
    c.beforeMs = before.busyMs / a.divisor;
    c.afterMs = after.busyMs / b.divisor;
    if (before.gpu.renders) c.beforeGpuMs = before.gpu.meanMs;
    if (after.gpu.renders) c.afterGpuMs = after.gpu.meanMs;

    const auto keep = [&](ProfileComparison::Row row) {
        const double delta = row.deltaMs();
        if (std::abs(delta) <= row.noiseMs) return;
        (delta > 0 ? c.slower : c.faster).push_back(std::move(row));
    };
    // The number of samples in a time varies as its square root; a change
    // counts from two and a half deviations, and from half a percent of the
    // frame.
    const double least = 0.005 * std::max(c.beforeMs, c.afterMs);
    for (const auto& key : keysOf(a.sampled, b.sampled)) {
        const double was = valueIn(a.sampled, key), is = valueIn(b.sampled, key);
        const double deviation = std::sqrt((was + a.sampleMs) * a.sampleMs / (a.divisor * a.divisor) +
                                           (is + b.sampleMs) * b.sampleMs / (b.divisor * b.divisor));
        ProfileComparison::Row row{key.first, key.second, was / a.divisor, is / b.divisor,
                                   std::max(2.5 * deviation, least)};
        if (key.first == "line") {
            const auto now = b.lineOf.find(key.second);
            const auto at = now != b.lineOf.end() ? now : a.lineOf.find(key.second);
            // "file  source" to "file:line  source".
            const size_t gap = row.name.find("  ");
            row.name.insert(gap, ":" + std::to_string(at->second));
        }
        keep(std::move(row));
    }
    // Only where both sides timed the GPU: a pass that is absent then is gone.
    if (!before.gpu.passes.empty() || !after.gpu.passes.empty() || !before.gpu.kernels.empty() ||
        !after.gpu.kernels.empty()) {
        const double leastGpu = std::max(0.02, 0.02 * std::max(before.gpu.meanMs, after.gpu.meanMs));
        for (const auto& key : keysOf(a.perFrame, b.perFrame)) {
            const bool kernel = key.first == "kernel";
            if (!kernel && (before.gpu.passes.empty() || after.gpu.passes.empty())) continue;
            if (kernel && (before.gpu.kernels.empty() || after.gpu.kernels.empty())) continue;
            keep({key.first, key.second, valueIn(a.perFrame, key), valueIn(b.perFrame, key), leastGpu});
        }
    }
    const auto larger = [](const ProfileComparison::Row& x, const ProfileComparison::Row& y) {
        return std::abs(x.deltaMs()) > std::abs(y.deltaMs());
    };
    std::sort(c.slower.begin(), c.slower.end(), larger);
    std::sort(c.faster.begin(), c.faster.end(), larger);
    return c;
}

std::string comparisonText(const ProfileComparison& c, size_t top) {
    std::string out;
    const auto add = [&out](const char* format, auto... args) {
        char line[768];
        std::snprintf(line, sizeof line, format, args...);
        out += line;
    };
    const auto change = [](double was, double is) { return was > 1e-6 ? 100.0 * (is - was) / was : 0.0; };
    if (top == 0) top = 12;
    add("against the earlier profile, in ms a %s\n", c.per.c_str());
    add("  running  %.2f -> %.2f  (%+.0f%%)\n", c.beforeMs, c.afterMs, change(c.beforeMs, c.afterMs));
    if (c.beforeGpuMs >= 0 && c.afterGpuMs >= 0) {
        add("  3D scene on the GPU  %.2f -> %.2f  (%+.0f%%)\n", c.beforeGpuMs, c.afterGpuMs,
            change(c.beforeGpuMs, c.afterGpuMs));
    }
    // A function's time is in its line's and its part's too, so each kind has
    // a table of its own.
    static constexpr std::pair<const char*, const char*> kKinds[] = {
        {"phase", "parts of the frame"},     {"function", "functions, own time"}, {"line", "JavaScript lines"},
        {"wait", "blocked in"},              {"pass", "GPU passes"},              {"kernel", "GPU kernels"}};
    for (const auto& [title, rows] : {std::pair{"SLOWER", &c.slower}, std::pair{"faster", &c.faster}}) {
        if (rows->empty()) {
            add("\n%s: nothing by more than chance\n", title);
            continue;
        }
        add("\n%s\n", title);
        for (const auto& [kind, heading] : kKinds) {
            size_t shown = 0;
            for (const ProfileComparison::Row& r : *rows) {
                if (r.what != kind) continue;
                if (shown == top) break;
                if (shown++ == 0) add(" %s\n", heading);
                add("  %+8.3f  %8.3f -> %-8.3f ", r.deltaMs(), r.beforeMs, r.afterMs);
                out += r.name;
                if (r.beforeMs <= 0) out += "  (new)";
                else if (r.afterMs <= 0) out += "  (gone)";
                out += "\n";
            }
        }
    }
    return out;
}

} // namespace bro::bronze_host
