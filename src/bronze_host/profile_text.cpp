// A ProfileReport as text (profile_report.h): what an agent reads first, so a
// screen of it, each table cut where its rows stop mattering.

#include "bronze_host/profile_report.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

namespace bro::bronze_host {
namespace {

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
void add(std::string& out, const char* format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    out += line;
}

std::string baseName(const std::string& path) {
    const size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

/// The end of a long name, where what tells it apart is.
std::string fitted(const std::string& s, size_t most) {
    if (s.size() <= most) return s;
    size_t from = s.size() - (most - 3);
    while (from < s.size() && (static_cast<unsigned char>(s[from]) & 0xC0) == 0x80) ++from;
    return "..." + s.substr(from);
}

std::string where(const ProfileReport::Function& f) {
    if (f.kind != "js") return "[" + f.module + "]";
    return f.file.empty() ? std::string() : baseName(f.file) + ":" + std::to_string(f.line);
}

std::string shownName(const ProfileReport::Function& f) {
    return fitted(f.kind == "js" ? f.name : shortFunctionName(f.name), 64);
}

std::string listed(const std::vector<std::pair<std::string, double>>& top, double divisor) {
    std::string out;
    for (size_t i = 0; i < top.size() && i < 3; ++i) {
        add(out, "%s%s %.2f", i ? ", " : "", fitted(top[i].first, 48).c_str(), top[i].second / divisor);
    }
    return out;
}

} // namespace

std::string profileText(const ProfileReport& p, size_t top) {
    std::string out;
    if (top == 0) top = 15;
    const double whole = std::max(p.busyMs + p.waitMs + p.idleMs, 1e-9);
    const double work = std::max(p.busyMs + p.waitMs, 1e-9);  // what the tables' shares are of

    add(out, "profile%s%s: %.2f s, %llu samples of %s, one each %.2f ms%s\n", p.label.empty() ? "" : " of ",
        fitted(p.label, 200).c_str(), p.durationMs / 1000.0, static_cast<unsigned long long>(p.samples),
        p.about == "main" ? "the main thread" : p.about == "workers" ? "the workers" : "all threads", p.sampleMs,
        p.truncated ? " (the sampler's memory was full; nothing after)" : "");
    if (p.samples == 0) {
        out += "nothing was sampled: the profile was shorter than a sample, or no thread of the kind asked for ran\n";
        return out;
    }
    add(out, "  running %.0f ms (%.0f%%), blocked %.0f ms (%.0f%%), idle %.0f ms (%.0f%%)\n", p.busyMs,
        100 * p.busyMs / whole, p.waitMs, 100 * p.waitMs / whole, p.idleMs, 100 * p.idleMs / whole);
    if (p.frames.count) {
        add(out, "  %llu frames: %.2f ms each, 95%% under %.2f, longest %.2f\n",
            static_cast<unsigned long long>(p.frames.count), p.frames.meanMs, p.frames.p95Ms, p.frames.maxMs);
    }

    if (!p.phases.empty()) {
        const double per = p.frames.count ? double(p.frames.count) : 1.0;
        add(out, "\nparts of the frame (%s, and the functions running in them)\n", p.frames.count ? "ms a frame" : "ms");
        for (const auto& phase : p.phases) {
            if (phase.ms < 0.005 * whole) break;
            add(out, "  %9.2f %4.0f%%  %-15s", phase.ms / per, 100 * phase.ms / whole, phase.name.c_str());
            if (phase.waitMs >= 0.1 * phase.ms) add(out, " (%.2f of it waiting)", phase.waitMs / per);
            const std::string hot = listed(phase.top, per);
            if (!hot.empty()) out += "  " + hot;
            out += "\n";
        }
    }

    out += "\nfunctions by own time\n     own ms    %   total ms    %\n";
    const auto row = [&](const ProfileReport::Function& f) {
        add(out, "  %9.1f %4.1f  %9.1f %4.1f  %s  %s", f.selfMs, 100 * f.selfMs / work, f.totalMs, 100 * f.totalMs / work,
            shownName(f).c_str(), where(f).c_str());
        if (!f.tiers.empty() && f.tiers.rfind("tier 2", 0) != 0 && f.tiers.rfind("aot", 0) != 0)
            out += "  (" + f.tiers + ")";
        out += "\n";
        if (!f.note.empty()) out += "                                 not baseline-compiled: " + fitted(f.note, 200) + "\n";
    };
    std::vector<const ProfileReport::Function*> shown;
    for (const auto& f : p.functions) {
        if (shown.size() >= top || f.selfMs < 0.004 * work) break;
        shown.push_back(&f);
        row(f);
    }
    if (shown.empty()) out += "  none stands out\n";

    // Of the rest, those that call it all: but not the frame loop's own.
    std::vector<const ProfileReport::Function*> callers;
    for (const auto& f : p.functions) {
        if (std::find(shown.begin(), shown.end(), &f) != shown.end()) continue;
        if (f.totalMs >= 0.04 * work && (f.kind == "js" || f.totalMs < 0.9 * work)) callers.push_back(&f);
    }
    std::sort(callers.begin(), callers.end(), [](const auto* a, const auto* b) { return a->totalMs > b->totalMs; });
    if (!callers.empty()) {
        out += "\nmore functions, by total time\n     own ms    %   total ms    %\n";
        for (size_t i = 0; i < callers.size() && i < std::max<size_t>(top * 2 / 3, 1); ++i) row(*callers[i]);
    }

    if (!p.lines.empty()) {
        out += "\nJavaScript lines (time at the line, what it calls in the engine included)\n";
        for (size_t i = 0; i < p.lines.size() && i < top; ++i) {
            const auto& l = p.lines[i];
            if (l.ms < 0.005 * work) break;
            add(out, "  %9.1f %4.1f%%  %s:%u", l.ms, 100 * l.ms / work, baseName(l.file).c_str(), l.line);
            if (l.engineMs >= 0.1 * l.ms) add(out, " (%.0f%% in the engine)", 100 * l.engineMs / l.ms);
            out += "  " + (l.source.empty() ? l.function : l.source) + "\n";
        }
    }

    if (!p.paths.empty()) {
        out += "\nheaviest call paths (total ms, own ms of the last)\n";
        const size_t most = top * 2;
        for (size_t i = 0; i < p.paths.size() && i < most; ++i) {
            const auto& path = p.paths[i];
            std::string chain;
            for (size_t k = 0; k < path.frames.size(); ++k) chain += (k ? " > " : "") + fitted(path.frames[k], 56);
            add(out, "  %9.1f %8.1f  ", path.totalMs, path.selfMs);
            out += std::string(std::min<size_t>(path.depth, 20) * 2, ' ') + chain + "\n";
        }
        if (p.paths.size() > most) add(out, "  %zu more in the JSON\n", p.paths.size() - most);
    }

    if (!p.waits.empty() && p.waitMs >= 0.01 * work) {
        out += "\nblocked in\n";
        for (size_t i = 0; i < p.waits.size() && i < 8; ++i) {
            if (p.waits[i].ms < 0.005 * work) break;
            add(out, "  %9.1f %4.1f%%  %s\n", p.waits[i].ms, 100 * p.waits[i].ms / work, fitted(p.waits[i].name, 80).c_str());
        }
    }

    if (p.gpu.known()) {
        out += "\nGPU\n";
        if (p.gpu.renders) {
            add(out, "  3D scene render %.2f ms, longest %.2f (%u read)\n", p.gpu.meanMs, p.gpu.maxMs, p.gpu.renders);
        }
        if (p.gpu.presentMs >= 0) add(out, "  the last present %.2f ms\n", p.gpu.presentMs);
        const auto passes = [&](const char* title, std::vector<ProfileReport::GpuPass> list) {
            if (list.empty()) return;
            std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) { return a.ms > b.ms; });
            add(out, "  %s:", title);
            for (size_t i = 0; i < list.size() && i < 10; ++i) {
                add(out, "%s %s %.2f", i ? "," : "", list[i].name.c_str(), list[i].ms);
            }
            out += "\n";
        };
        passes("its passes", p.gpu.passes);
        passes("beside it, async compute", p.gpu.compute);
        for (size_t i = 0; i < p.gpu.kernels.size() && i < 10; ++i) {
            const auto& k = p.gpu.kernels[i];
            add(out, "  %9.1f ms  kernel %s, %u dispatches\n", k.ms, fitted(k.name, 72).c_str(), k.dispatches);
        }
    }

    size_t others = 0;
    for (const auto& t : p.threads) {
        if ((p.about == "main" && t.kind == "main") || t.busyMs < 0.01 * p.durationMs) continue;
        if (others++ == 0) out += "\nother threads (running ms of the profile's, hottest functions)\n";
        if (others > 8) break;
        const std::string name = t.name.empty() ? "thread " + std::to_string(t.id) : t.name;
        add(out, "  %9.1f %4.0f%%  %s%s: ", t.busyMs, 100 * t.busyMs / std::max(p.durationMs, 1e-9),
            t.kind == "worker" ? "worker " : "", fitted(name, 48).c_str());
        out += listed(t.top, 1.0) + "\n";
    }
    return out;
}

} // namespace bro::bronze_host
