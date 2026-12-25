// A profile as a Chrome trace (profile_report.h). Samples are moments; a call
// is drawn from the first sample it was seen in to the first it was not,
// nested as the stacks were.

#include "bronze_host/profile_report.h"

#include "runtime/profiler.h"
#include "util/frame_phase.h"
#include "util/json_out.h"

#include <algorithm>

namespace bro::bronze_host {
namespace {

namespace rt = bronze::runtime;
using util::JsonOut;

constexpr int64_t kPhaseTrack = 0;  // no thread has this id

class Trace {
public:
    explicit Trace(const rt::ProfilerResult& r)
        : r_(r), sampleMs_(r.durationMs / double(std::max<uint64_t>(r.passes, 1))),
          otherSampleMs_(r.durationMs / double(std::max<uint64_t>(r.otherPasses, 1))) {}

    std::string run() {
        for (const rt::ProfilerFunction& f : r_.functions) {
            const bool js = f.tier != "native" && f.tier != "stub";
            labels_.push_back(js ? f.name : shortFunctionName(f.name));
        }
        j_.beginObject();
        j_.key("displayTimeUnit").string("ms");
        j_.key("traceEvents").beginArray();
        nameTrack(kPhaseTrack, "parts of the frame", 0);
        std::vector<Track> tracks(r_.threads.size());
        for (size_t i = 0; i < r_.threads.size(); ++i) {
            const rt::ProfilerThread& t = r_.threads[i];
            nameTrack(t.id, t.kind + (t.name.empty() || t.name == t.kind ? "" : " " + t.name),
                      t.kind == "main" ? 1 : t.kind == "worker" ? 2 : 3);
            tracks[i].id = t.id;
            tracks[i].everyMs = t.kind == "other" ? otherSampleMs_ : sampleMs_;
        }
        for (const rt::ProfilerSample& s : r_.log) {
            sample(tracks[s.thread], s);
            if (r_.threads[s.thread].kind == "main") phase(s);
        }
        for (Track& t : tracks) close(t, 0, t.lastMs + t.everyMs);
        endPhase(phaseLastMs_ + sampleMs_);
        j_.endArray();
        j_.endObject();
        return j_.take();
    }

private:
    struct Open {
        uint32_t function;
        double fromMs;
    };
    struct Track {
        int64_t id = 0;
        double everyMs = 1;
        double lastMs = -1e9;
        std::vector<Open> open;  // outermost first
    };

    void nameTrack(int64_t id, const std::string& name, int order) {
        j_.beginObject();
        j_.key("name").string("thread_name").key("ph").string("M").key("pid").integer(1).key("tid").integer(id);
        j_.key("args").beginObject().key("name").string(name).endObject();
        j_.endObject();
        j_.beginObject();
        j_.key("name").string("thread_sort_index").key("ph").string("M").key("pid").integer(1).key("tid").integer(id);
        j_.key("args").beginObject().key("sort_index").integer(order).endObject();
        j_.endObject();
    }

    void beginEvent(const std::string& name, int64_t track, double fromMs, double toMs) {
        j_.beginObject();
        j_.key("name").string(name).key("ph").string("X").key("pid").integer(1).key("tid").integer(track);
        j_.key("ts").number(fromMs * 1000.0, 0).key("dur").number(std::max(toMs - fromMs, 0.0) * 1000.0, 0);
    }

    // Ends the calls of `t` from the `kept`-th in, at `ms`.
    void close(Track& t, size_t kept, double ms) {
        while (t.open.size() > kept) {
            const Open call = t.open.back();
            t.open.pop_back();
            const rt::ProfilerFunction& f = r_.functions[call.function];
            beginEvent(labels_[call.function], t.id, call.fromMs, ms);
            j_.key("args").beginObject();
            if (!f.file.empty()) j_.key("at").string(f.file + ":" + std::to_string(f.line));
            else j_.key("module").string(f.module);
            j_.key("tier").string(f.tier);
            j_.endObject();
            j_.endObject();
        }
    }

    void sample(Track& t, const rt::ProfilerSample& s) {
        // A thread that was not seen for a while was not there.
        if (s.timeMs - t.lastMs > std::max(8 * t.everyMs, 50.0)) close(t, 0, t.lastMs + t.everyMs);
        t.lastMs = s.timeMs;
        stack_.clear();
        for (uint32_t at = s.path; at != rt::kProfilerNoPath; at = r_.paths[at].parent) {
            stack_.push_back(r_.paths[at].function);
        }
        std::reverse(stack_.begin(), stack_.end());
        size_t same = 0;
        while (same < stack_.size() && same < t.open.size() && t.open[same].function == stack_[same]) ++same;
        close(t, same, s.timeMs);
        for (size_t i = same; i < stack_.size(); ++i) t.open.push_back({stack_[i], s.timeMs});
    }

    void phase(const rt::ProfilerSample& s) {
        if (s.tag != phase_) {
            endPhase(s.timeMs);
            phase_ = s.tag;
            phaseFromMs_ = s.timeMs;
        }
        phaseLastMs_ = s.timeMs;
    }

    void endPhase(double ms) {
        if (phase_ == 0) return;
        beginEvent(util::framePhaseName(phase_), kPhaseTrack, phaseFromMs_, ms);
        j_.endObject();
        phase_ = 0;
    }

    const rt::ProfilerResult& r_;
    double sampleMs_, otherSampleMs_;
    JsonOut j_;
    std::vector<std::string> labels_;  // by function
    std::vector<uint32_t> stack_;
    uint32_t phase_ = 0;
    double phaseFromMs_ = 0, phaseLastMs_ = 0;
};

} // namespace

std::string profileTrace(const rt::ProfilerResult& r) { return Trace(r).run(); }

} // namespace bro::bronze_host
