// A profile's samples made into a ProfileReport (profile_report.h): each
// distinct call path is walked once, weighed by the samples that were at it.

#include "bronze_host/profile_report.h"

#include "runtime/profiler.h"
#include "util/frame_phase.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace bro::bronze_host {
namespace {

namespace rt = bronze::runtime;

constexpr size_t kMostFunctions = 250;
constexpr size_t kMostLines = 60;
constexpr size_t kMostPaths = 60;
constexpr size_t kMostWaits = 24;
constexpr size_t kMostFrames = 12;     // of a call tree's entry
constexpr double kPathShare = 0.02;    // a call path shown is this much of the tree's time

std::string lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool startsWithAny(const std::string& s, std::initializer_list<const char*> prefixes) {
    return std::any_of(prefixes.begin(), prefixes.end(), [&](const char* p) { return s.rfind(p, 0) == 0; });
}

/// The OS, the C and C++ runtimes and the graphics driver: who waits in them
/// is their caller.
bool isSystemModule(const std::string& module) {
    static const std::initializer_list<const char*> kSystem = {
        "ntdll",   "kernelbase", "kernel32",   "ucrtbase", "vcruntime", "msvcp",       "win32u",    "user32",
        "combase", "gdi32",      "ws2_32",     "mswsock",  "dxgi",      "nvoglv",      "nvwgf",     "amdvlk",
        "igvk",    "vulkan-1",   "libc.",      "libc-",    "libstdc++", "ld-",         "libpthread", "linux-vdso",
        "[vdso]",  "libsystem_", "libc++",     "libdispatch", "libvulkan", "libnvidia", "libmoltenvk", "libgcc",
        "corefoundation", "skylight", "appkit", "hitoolbox"};
    return startsWithAny(lowered(module), kSystem);
}

/// Whether a thread whose innermost function this is sleeps in the kernel.
bool isWait(const rt::ProfilerFunction& f) {
    if (f.tier != "native" || !isSystemModule(f.module)) return false;
    std::string_view name = f.name;
    if (name.starts_with("__GI_")) name.remove_prefix(5);
    while (name.starts_with("_")) name.remove_prefix(1);
    if (name.starts_with("Nt") || name.starts_with("Zw")) {
        name.remove_prefix(2);
        return name.find("Wait") != std::string_view::npos || name.starts_with("DelayExecution") ||
               name.starts_with("RemoveIoCompletion") || name.starts_with("UserGetMessage");
    }
    if (const size_t end = name.find_first_of("(@+"); end != std::string_view::npos) name = name.substr(0, end);
    static const std::initializer_list<std::string_view> kExact = {
        "poll",   "ppoll",     "epoll_wait", "epoll_pwait", "epoll_pwait2", "select",     "pselect",
        "syscall", "nanosleep", "clock_nanosleep", "sigtimedwait", "sigwaitinfo", "accept", "recvmsg",
        "kevent", "kevent_id", "kevent_qos", "workq_kernreturn", "sleep", "usleep"};
    if (std::find(kExact.begin(), kExact.end(), name) != kExact.end()) return true;
    return name.starts_with("futex") || name.starts_with("mach_msg") || name.starts_with("psynch_") ||
           name.starts_with("semwait") || name.starts_with("semaphore_") || name.starts_with("ulock_wait") ||
           name.starts_with("pthread_cond_") || name.starts_with("lll_lock_wait") || name.starts_with("sem_wait");
}

std::string baseName(const std::string& path) {
    const size_t cut = path.find_last_of("/\\");
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

/// Source files read once, a line at a time asked for.
class Sources {
public:
    std::string line(const std::string& file, uint32_t line) {
        auto [it, fresh] = files_.try_emplace(file);
        if (fresh) {
            std::ifstream in(std::filesystem::path(std::u8string(file.begin(), file.end())));
            for (std::string text; std::getline(in, text);) it->second.push_back(std::move(text));
        }
        if (line == 0 || line > it->second.size()) return {};
        const std::string& s = it->second[line - 1];
        const size_t from = s.find_first_not_of(" \t"), to = s.find_last_not_of(" \t\r");
        if (from == std::string::npos) return {};
        std::string out = s.substr(from, to - from + 1);
        if (out.size() > 100) {
            size_t cut = 97;
            while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;  // a whole character
            out = out.substr(0, cut) + "...";
        }
        return out;
    }

private:
    std::map<std::string, std::vector<std::string>> files_;
};

/// The time of the samples at a path.
struct Weight {
    double runMs = 0;
    double blockedMs = 0;  // waiting, in the middle of work
    double ms() const { return runMs + blockedMs; }
};

struct TreeNode {
    uint32_t function = 0;
    double totalMs = 0;
    double selfMs = 0;
    std::map<uint32_t, uint32_t> children;  // by function
};

class Analysis {
public:
    explicit Analysis(const rt::ProfilerResult& r) : r_(r) {}

    ProfileReport run() {
        p_.hz = r_.hz;
        p_.truncated = r_.truncated;
        // A sampler that ran out of room stopped looking there.
        p_.durationMs = r_.truncated && !r_.log.empty() ? r_.log.back().timeMs : r_.durationMs;
        p_.sampleMs = p_.durationMs / double(std::max<uint64_t>(r_.passes, 1));
        otherSampleMs_ = p_.durationMs / double(std::max<uint64_t>(r_.otherPasses, 1));

        mergeFunctions();
        chooseThreads();
        takeSamples();
        walkPaths();
        finishFunctions();
        finishLines();
        finishPhases();
        finishThreads();
        for (const auto& [name, ms] : waits_) p_.waits.push_back({name, ms});
        std::sort(p_.waits.begin(), p_.waits.end(), [](const auto& a, const auto& b) { return a.ms > b.ms; });
        if (p_.waits.size() > kMostWaits) p_.waits.resize(kMostWaits);
        tree_.push_back({});
        buildTree();
        emitTree(0, 0);
        p_.functions = std::move(report_);
        return std::move(p_);
    }

private:
    // One row for a function whatever tiers it ran in.
    void mergeFunctions() {
        std::map<std::tuple<std::string, std::string, uint32_t>, uint32_t> rows;
        merged_.reserve(r_.functions.size());
        wait_.reserve(r_.functions.size());
        for (const rt::ProfilerFunction& f : r_.functions) {
            const bool js = f.tier != "native" && f.tier != "stub";
            const auto [it, fresh] = rows.try_emplace(
                js ? std::make_tuple(f.name, f.file, f.line) : std::make_tuple(f.name, "\n" + f.module, 0u),
                static_cast<uint32_t>(p_.functions.size()));
            if (fresh) {
                ProfileReport::Function row;
                row.name = f.name;
                row.kind = js ? "js" : "native";
                if (js) {
                    row.file = f.file;
                    row.line = f.line;
                } else {
                    row.module = f.module;
                }
                p_.functions.push_back(std::move(row));
                system_.push_back(!js && isSystemModule(f.module));
                stub_.push_back(f.tier == "stub");
                tiers_.emplace_back();
            }
            if (!f.tier1Rejected.empty()) p_.functions[it->second].note = f.tier1Rejected;
            merged_.push_back(it->second);
            wait_.push_back(isWait(f));
        }
    }

    void chooseThreads() {
        const auto sampled = [&](std::string_view kind) {
            return std::any_of(r_.threads.begin(), r_.threads.end(),
                               [&](const rt::ProfilerThread& t) { return t.kind == kind && t.samples > 0; });
        };
        p_.about = sampled("main") ? "main" : sampled("worker") ? "workers" : "all";
        for (const rt::ProfilerThread& t : r_.threads) {
            focus_.push_back(p_.about == "all" || t.kind == (p_.about == "main" ? "main" : "worker"));
            ProfileReport::Thread row;
            row.id = t.id;
            row.kind = t.kind;
            row.name = t.name;
            p_.threads.push_back(std::move(row));
            threadSelf_.emplace_back();
        }
    }

    // The function that waits: the innermost that is none of the system's.
    const std::string& waiterOf(uint32_t path) {
        const auto [it, fresh] = waiters_.try_emplace(path);
        if (!fresh) return it->second;
        for (uint32_t at = path; at != rt::kProfilerNoPath; at = r_.paths[at].parent) {
            const uint32_t f = merged_[r_.paths[at].function];
            const std::string& name = p_.functions[f].name;
            if (system_[f] || stub_[f] || name.starts_with("std::") || name.starts_with("_") || name[0] == '(') continue;
            it->second = p_.functions[f].kind == "js" ? name : shortFunctionName(name);
            return it->second;
        }
        it->second = p_.functions[merged_[r_.paths[path].function]].name;
        return it->second;
    }

    void takeSamples() {
        weights_.resize(r_.paths.size());
        for (const rt::ProfilerSample& s : r_.log) {
            const rt::ProfilerThread& t = r_.threads[s.thread];
            const double ms = t.kind == "other" ? otherSampleMs_ : p_.sampleMs;
            const uint32_t leaf = r_.paths[s.path].function;
            const bool waiting = wait_[leaf];
            ProfileReport::Thread& thread = p_.threads[s.thread];
            (waiting ? thread.waitMs : thread.busyMs) += ms;
            if (!waiting) threadSelf_[s.thread][merged_[leaf]] += ms;
            if (!focus_[s.thread]) continue;

            ++p_.samples;
            const bool main = t.kind == "main";
            if (main) {
                PhaseSum& phase = phases_[s.tag];
                phase.ms += ms;
                if (waiting) phase.waitMs += ms;
                else phase.self[merged_[leaf]] += ms;
            }
            const bool pacing = s.tag == static_cast<uint32_t>(util::FramePhase::Pacing);
            if (waiting && (!main || pacing)) {
                p_.idleMs += ms;
                continue;
            }
            Weight& w = weights_[s.path];
            if (waiting) {
                p_.waitMs += ms;
                w.blockedMs += ms;
                waits_[waiterOf(s.path)] += ms;
            } else {
                p_.busyMs += ms;
                w.runMs += ms;
            }
        }
    }

    // Own and total time, and the JS line each path is at.
    void walkPaths() {
        std::vector<uint32_t> seen(p_.functions.size(), UINT32_MAX);
        for (uint32_t path = 0; path < r_.paths.size(); ++path) {
            const Weight& w = weights_[path];
            if (w.ms() <= 0) continue;
            const uint32_t leaf = r_.paths[path].function;
            p_.functions[merged_[leaf]].selfMs += w.runMs;
            bool lined = false;
            for (uint32_t at = path; at != rt::kProfilerNoPath; at = r_.paths[at].parent) {
                const rt::ProfilerPath& node = r_.paths[at];
                const uint32_t f = merged_[node.function];
                if (seen[f] != path) {
                    seen[f] = path;
                    p_.functions[f].totalMs += w.ms();
                    if (p_.functions[f].kind == "js") tiers_[f][tierName(r_.functions[node.function].tier)] += w.ms();
                }
                if (!lined && node.site != 0) {
                    lined = true;
                    const rt::ProfilerLine& site = r_.sites[node.site];
                    LineSum& line = lines_[{site.file, site.line}];
                    line.ms += w.ms();
                    if (at != path) line.engineMs += w.ms();
                    line.functions[f] += w.ms();
                }
            }
        }
    }

    // A loop entered midway is the same tier's code.
    static std::string tierName(const std::string& tier) { return tier == "tier 2 osr" ? "tier 2" : tier; }

    void finishFunctions() {
        for (size_t i = 0; i < p_.functions.size(); ++i) {
            std::vector<std::pair<std::string, double>> tiers(tiers_[i].begin(), tiers_[i].end());
            std::sort(tiers.begin(), tiers.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
            for (const auto& [tier, ms] : tiers) {
                const double share = 100.0 * ms / p_.functions[i].totalMs;
                if (share < 1.0) continue;
                char text[48];
                std::snprintf(text, sizeof text, "%s%s %.0f%%", p_.functions[i].tiers.empty() ? "" : ", ", tier.c_str(),
                              share);
                p_.functions[i].tiers += text;
            }
        }
        names_.reserve(p_.functions.size());
        for (const ProfileReport::Function& f : p_.functions) names_.push_back(labelOf(f));

        std::vector<ProfileReport::Function> kept;
        for (const ProfileReport::Function& f : p_.functions) {
            if (f.totalMs > 0) kept.push_back(f);
        }
        std::sort(kept.begin(), kept.end(), [](const auto& a, const auto& b) {
            return std::tie(b.selfMs, b.totalMs, a.name) < std::tie(a.selfMs, a.totalMs, b.name);
        });
        // The hottest by own time, and of the rest the hottest by total.
        if (kept.size() > kMostFunctions) {
            const auto rest = kept.begin() + static_cast<std::ptrdiff_t>(kMostFunctions * 2 / 3);
            std::stable_sort(rest, kept.end(), [](const auto& a, const auto& b) { return a.totalMs > b.totalMs; });
            kept.resize(kMostFunctions);
            std::stable_sort(rest, kept.end(), [](const auto& a, const auto& b) { return a.selfMs > b.selfMs; });
        }
        report_ = std::move(kept);
    }

    static std::string labelOf(const ProfileReport::Function& f) {
        if (f.kind == "native") return shortFunctionName(f.name);
        return f.file.empty() ? f.name : f.name + " (" + baseName(f.file) + ":" + std::to_string(f.line) + ")";
    }

    void finishLines() {
        Sources sources;
        std::vector<std::pair<double, std::map<std::pair<std::string, uint32_t>, LineSum>::const_iterator>> order;
        for (auto it = lines_.cbegin(); it != lines_.cend(); ++it) order.emplace_back(it->second.ms, it);
        std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        if (order.size() > kMostLines) order.resize(kMostLines);
        for (const auto& [ms, it] : order) {
            const auto most = std::max_element(it->second.functions.begin(), it->second.functions.end(),
                                               [](const auto& a, const auto& b) { return a.second < b.second; });
            ProfileReport::Line line;
            line.file = it->first.first;
            line.line = it->first.second;
            line.function = p_.functions[most->first].name;
            line.source = sources.line(line.file, line.line);
            line.ms = ms;
            line.engineMs = it->second.engineMs;
            p_.lines.push_back(std::move(line));
        }
    }

    std::vector<std::pair<std::string, double>> hottest(const std::unordered_map<uint32_t, double>& self) const {
        std::vector<std::pair<std::string, double>> out;
        for (const auto& [f, ms] : self) out.emplace_back(names_[f], ms);
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        if (out.size() > 4) out.resize(4);
        return out;
    }

    void finishPhases() {
        // Samples all outside a frame say nothing of its parts.
        if (phases_.size() == 1 && phases_.begin()->first == 0) return;
        for (const auto& [tag, sum] : phases_) {
            p_.phases.push_back({util::framePhaseName(tag), sum.ms, sum.waitMs, hottest(sum.self)});
        }
        std::sort(p_.phases.begin(), p_.phases.end(), [](const auto& a, const auto& b) { return a.ms > b.ms; });
    }

    void finishThreads() {
        for (size_t i = 0; i < p_.threads.size(); ++i) p_.threads[i].top = hottest(threadSelf_[i]);
        std::stable_sort(p_.threads.begin(), p_.threads.end(),
                         [](const auto& a, const auto& b) { return a.busyMs > b.busyMs; });
    }

    // The paths as a tree by function, whatever line a call was made from.
    void buildTree() {
        std::vector<uint32_t> chain;
        for (uint32_t path = 0; path < r_.paths.size(); ++path) {
            const double ms = weights_[path].ms();
            if (ms <= 0) continue;
            chain.clear();
            for (uint32_t at = path; at != rt::kProfilerNoPath; at = r_.paths[at].parent) {
                const uint32_t f = merged_[r_.paths[at].function];
                if (!stub_[f] && (chain.empty() || chain.back() != f)) chain.push_back(f);
            }
            uint32_t node = 0;
            tree_[0].totalMs += ms;
            for (size_t i = chain.size(); i-- > 0;) {
                const auto [it, fresh] = tree_[node].children.try_emplace(chain[i], static_cast<uint32_t>(tree_.size()));
                node = it->second;
                if (fresh) {
                    TreeNode made;
                    made.function = chain[i];
                    tree_.push_back(std::move(made));
                }
                tree_[node].totalMs += ms;
            }
            tree_[node].selfMs += ms;
        }
    }

    std::vector<uint32_t> heavyChildren(uint32_t node) const {
        std::vector<uint32_t> out;
        for (const auto& [f, child] : tree_[node].children) {
            if (tree_[child].totalMs >= kPathShare * tree_[0].totalMs) out.push_back(child);
        }
        std::sort(out.begin(), out.end(), [&](uint32_t a, uint32_t b) { return tree_[a].totalMs > tree_[b].totalMs; });
        return out;
    }

    void emitTree(uint32_t node, uint32_t depth) {
        for (uint32_t child : heavyChildren(node)) {
            if (p_.paths.size() >= kMostPaths) return;
            ProfileReport::Path entry;
            entry.depth = depth;
            entry.totalMs = tree_[child].totalMs;
            entry.frames.push_back(names_[tree_[child].function]);
            // Down the calls that take nearly all of their caller's time.
            for (;;) {
                const std::vector<uint32_t> next = heavyChildren(child);
                if (next.size() != 1 || tree_[next[0]].totalMs < 0.9 * tree_[child].totalMs) break;
                child = next[0];
                entry.frames.push_back(names_[tree_[child].function]);
            }
            entry.selfMs = tree_[child].selfMs;
            if (entry.frames.size() > kMostFrames) {
                const size_t left = entry.frames.size() - (kMostFrames - 1);
                const auto from = entry.frames.begin() + 2;
                *from = "... " + std::to_string(left) + " more ...";
                entry.frames.erase(from + 1, from + static_cast<std::ptrdiff_t>(left));
            }
            p_.paths.push_back(std::move(entry));
            emitTree(child, depth + 1);
        }
    }

    struct PhaseSum {
        double ms = 0;
        double waitMs = 0;
        std::unordered_map<uint32_t, double> self;
    };
    struct LineSum {
        double ms = 0;
        double engineMs = 0;
        std::map<uint32_t, double> functions;
    };

    const rt::ProfilerResult& r_;
    ProfileReport p_;
    double otherSampleMs_ = 0;
    std::vector<uint32_t> merged_;  // by the profile's function: the report's
    std::vector<bool> wait_;        // by the profile's function
    std::vector<bool> system_, stub_;                   // by the report's function
    std::vector<std::map<std::string, double>> tiers_;  // "
    std::vector<std::string> names_;                    // "
    std::vector<ProfileReport::Function> report_;       // those kept, in order
    std::vector<bool> focus_;                           // by thread
    std::vector<std::unordered_map<uint32_t, double>> threadSelf_;
    std::vector<Weight> weights_;  // by path
    std::unordered_map<uint32_t, std::string> waiters_;
    std::map<std::string, double> waits_;
    std::map<uint32_t, PhaseSum> phases_;
    std::map<std::pair<std::string, uint32_t>, LineSum> lines_;
    std::vector<TreeNode> tree_;
};

} // namespace

ProfileReport analyzeProfile(const rt::ProfilerResult& r) { return Analysis(r).run(); }

std::string shortFunctionName(const std::string& name) {
    if (name.empty() || name[0] == '(') return name;
    const std::string_view all = name;
    std::string out;
    int depth = 0;  // in template arguments
    for (size_t i = 0; i < all.size(); ++i) {
        const std::string_view rest = all.substr(i);
        const char c = all[i];
        if (depth == 0) {
            if (rest.starts_with("(anonymous namespace)::") || rest.starts_with("`anonymous namespace'::") ||
                rest.starts_with("`anonymous-namespace'::")) {
                i += 22;
                continue;
            }
            const bool word = out.empty() || out.back() == ':' || out.back() == ' ';
            if (word && rest.starts_with("operator")) {
                out += "operator";
                i += 8;
                if (all.substr(i).starts_with("()")) {
                    out += "()";
                    i += 2;
                }
                while (i < all.size() && std::string_view("<>=!-+*/%&|^~[],").find(all[i]) != std::string_view::npos)
                    out += all[i++];
                --i;
                continue;
            }
            if (c == '(') {
                if (rest.find("{lambda") != std::string_view::npos) out += "::lambda";
                break;
            }
        }
        if (c == '<') {
            if (depth == 0 && rest.starts_with("<lambda")) out += "lambda";
            ++depth;
        } else if (c == '>' && depth > 0 && (i == 0 || all[i - 1] != '-')) {
            --depth;
        } else if (depth == 0) {
            out += c;
        }
    }
    // A template's name carries its return type.
    if (const size_t space = out.find_last_of(' ');
        space != std::string::npos && space + 1 < out.size() && out.find("operator") == std::string::npos) {
        out.erase(0, space + 1);
    }
    return out.empty() ? name : out;
}

bool writeProfileFile(const std::string& path, const std::string& text, std::string* error) {
    const std::filesystem::path p(std::u8string(path.begin(), path.end()));
    std::error_code ec;
    if (p.has_parent_path()) std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.close();
    if (out) return true;
    if (error) *error = "could not write " + path;
    return false;
}

} // namespace bro::bronze_host
