#include "bronze_host/host_speech_synthesis.h"

#include "broaudio/dsp/stream_resampler.h"
#include "broaudio/engine.h"
#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_realm_link.h"
#include "bronze_host/host_runtime.h"
#include "engine/engine.h"
#include "platform/speech.h"
#include "util/main_loop_wake.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

extern "C" void bro_speech_synthesis_main();

namespace bro::bronze_host {

namespace {

namespace speech = platform::speech;

// A thread's work, which the page's thread looks in on.
struct Job {
    std::atomic<bool> done{false}, cancelled{false};
    std::thread thread;
    // Filled before `done`:
    bool worked = false;
    speech::Rendered rendered;
    std::vector<speech::Voice> voices;

    template <typename Work>
    static std::shared_ptr<Job> start(Work work) {
        auto job = std::make_shared<Job>();
        Job* j = job.get();
        j->thread = std::thread([j, work = std::move(work)] {
            work(*j);
            j->done.store(true, std::memory_order_release);
            util::wakeMainLoop();
        });
        return job;
    }
    bool finished() const { return done.load(std::memory_order_acquire); }
    ~Job() {
        cancelled = true;
        if (thread.joinable()) thread.join();
    }
};

// One utterance being said for a realm.
struct Talk {
    uint64_t compartment = 0;
    uint64_t id = 0;   // the process's
    double utterance = 0;  // the module's
    double volume = 1;
    std::shared_ptr<Job> job;
    bool aloud = false;    // the system says it itself
    bool paused = false;
    int clip = -1, playback = -1;
    std::vector<speech::Boundary> boundaries;
    size_t next = 0;
    double seconds = 0;    // its samples' length
    double startedMs = 0;  // hostClockMs, of one the system says
    bool over = false;
};

struct State {
    std::vector<speech::Voice> voices;
    std::shared_ptr<Job> listing;
    std::vector<uint64_t> waitingForVoices;  // the realms to tell
    std::vector<std::unique_ptr<Talk>> talks;
    std::vector<std::shared_ptr<Job>> dropped;  // cancelled, still winding up
    uint64_t lastId = 0;
    bool listed = false;
    bool pumping = false;  // a render waits on speech::pump
    engine::Engine* pumped = nullptr;
};
// The page's thread only.
State& state() {
    static auto* s = new State();
    return *s;
}

broaudio::Engine* audio() {
    engine::Engine* eng = hostEngine();
    return eng ? eng->audioEngine() : nullptr;
}

// Whether what is played can be heard at all.
bool silent() {
    broaudio::Engine* a = audio();
    const std::string_view backend = a ? a->audioBackendName() : "none";
    return backend == "null" || backend == "none";
}

// What stands for a voice that would be heard: as long as the text takes to
// say, with nothing in it.
void renderSilence(const speech::Request& request, speech::Rendered& out) {
    constexpr double kUnitSeconds = 0.06;
    const double unit = kUnitSeconds / std::clamp(request.rate, 0.1, 10.0);
    out.sampleRate = 8000;
    double at = 0;
    for (const speech::Word& w : speech::wordsOf(request.text)) {
        speech::Boundary b;
        b.seconds = at;
        b.index = w.index;
        b.length = w.length;
        out.boundaries.push_back(b);
        at += (w.length + 1) * unit;
    }
    out.samples.assign(static_cast<size_t>((at + 0.05) * out.sampleRate), 0.0f);
}

// Calls the realm's module: (what, utterance, index, length, seconds).
void tell(uint64_t compartment, const char* what, double utterance, double index = 0, double length = 0,
          double seconds = 0) {
    Compartment* c = compartmentById(compartment);
    if (!c) return;
    runEntry(c, EntryKind::Async, [&] {
        const ev::Persistent word(ev::fromUtf8(what));
        const Value args[] = {word.get(), ev::fromDouble(utterance), ev::fromDouble(index), ev::fromDouble(length),
                              ev::fromDouble(seconds)};
        callRealmHook("speech", args);
        if (ev::microtasksPending()) ev::drainMicrotasks();
    });
}

void release(Talk& t) {
    t.over = true;
    if (t.aloud && !t.job) speech::stop();
    if (t.job) {
        t.job->cancelled = true;
        state().dropped.push_back(std::move(t.job));
    }
    engine::Engine* eng = hostEngine();
    if (broaudio::Engine* a = eng ? eng->existingAudioEngine() : nullptr) {
        if (t.playback >= 0) a->stopPlayback(t.playback);
        if (t.clip >= 0) a->deleteClip(t.clip);
    }
    t.playback = t.clip = -1;
}

bool startPlaying(Talk& t, speech::Rendered& r) {
    broaudio::Engine* a = audio();
    if (!a || r.samples.empty()) return false;
    std::vector<float> samples;
    const int to = a->sampleRate(), from = r.sampleRate, frames = static_cast<int>(r.samples.size());
    if (from == to) {
        samples = std::move(r.samples);
    } else {
        const auto resampler = broaudio::StreamResampler::create(1, from, to, frames);
        if (!resampler) return false;
        resampler->put(r.samples.data(), frames);
        resampler->flush();
        samples.resize(static_cast<size_t>(std::max(0, resampler->available())));
        samples.resize(static_cast<size_t>(resampler->get(samples.data(), static_cast<int>(samples.size()))));
    }
    if (samples.empty()) return false;
    t.seconds = static_cast<double>(samples.size()) / to;
    t.boundaries = std::move(r.boundaries);
    t.clip = a->createClip(samples.data(), static_cast<int>(samples.size()), 1);
    if (t.clip < 0) return false;
    t.playback = a->playClip(t.clip, static_cast<float>(t.volume));
    if (t.playback < 0) return false;
    a->setPlaybackGroup(t.playback, broaudio::SoundGroup::Voice);
    if (t.paused) a->setPlaybackPlaying(t.playback, false);
    return true;
}

// The events `t` has come to. The page's handlers may cancel it meanwhile.
void advance(Talk& t) {
    if (t.job) {
        if (!t.job->finished()) return;
        const std::shared_ptr<Job> job = std::move(t.job);
        t.job = nullptr;
        if (!job->worked || (!t.aloud && !startPlaying(t, job->rendered))) {
            release(t);
            tell(t.compartment, "error", t.utterance);
            return;
        }
        if (t.aloud) {
            if (t.paused) speech::pause();
            return;  // it says itself when it begins
        }
        tell(t.compartment, "start", t.utterance);
    }
    if (t.over || t.aloud || t.playback < 0) return;
    broaudio::Engine* a = audio();
    if (!a) return;
    using Playback = broaudio::Engine::PlaybackState;
    const Playback at = a->getPlaybackState(t.playback);
    const bool ended = at == Playback::Finished || at == Playback::Invalid;
    const double seconds = ended ? t.seconds : a->getPlaybackPositionSeconds(t.playback);
    while (!t.over && t.next < t.boundaries.size() && t.boundaries[t.next].seconds <= seconds) {
        const speech::Boundary b = t.boundaries[t.next++];
        tell(t.compartment, b.sentence ? "sentence" : "word", t.utterance, b.index, b.length, b.seconds);
    }
    if (t.over || !ended) return;
    release(t);
    tell(t.compartment, "end", t.utterance, 0, 0, t.seconds);
}

void takeReports() {
    for (const speech::Spoken& s : speech::takeSpoken()) {
        for (size_t i = 0; i < state().talks.size(); ++i) {
            Talk& t = *state().talks[i];
            if (t.id != s.id || t.over || !t.aloud) continue;
            const double seconds = (hostClockMs() - t.startedMs) / 1000.0;
            switch (s.what) {
            case speech::Spoken::What::Began:
                t.startedMs = hostClockMs();
                tell(t.compartment, "start", t.utterance);
                break;
            case speech::Spoken::What::Word:
                tell(t.compartment, "word", t.utterance, s.index, s.length, seconds);
                break;
            case speech::Spoken::What::Ended:
            case speech::Spoken::What::Stopped:
                t.over = true;
                tell(t.compartment, s.what == speech::Spoken::What::Ended ? "end" : "error", t.utterance, 0, 0, seconds);
                break;
            }
            break;
        }
    }
}

void pump() {
    State& s = state();
    std::erase_if(s.dropped, [](const std::shared_ptr<Job>& j) { return j->finished(); });
    if (s.listing && s.listing->finished()) {
        s.voices = std::move(s.listing->voices);
        s.listing = nullptr;
        s.listed = true;
        const std::vector<uint64_t> realms = std::exchange(s.waitingForVoices, {});
        for (const uint64_t id : realms) tell(id, "voices", 0);
    }
    if (s.talks.empty()) return;
    s.pumping = std::any_of(s.talks.begin(), s.talks.end(), [](const auto& t) { return t->job != nullptr; }) && speech::pump();
    if (speech::speaksItself()) takeReports();
    // By index: a handler may start another.
    for (size_t i = 0; i < s.talks.size(); ++i) {
        Talk& t = *s.talks[i];
        if (!t.over && !compartmentById(t.compartment)) release(t);
        if (!t.over) advance(t);
    }
    std::erase_if(s.talks, [](const std::unique_ptr<Talk>& t) { return t->over; });
}

void hookEngine() {
    engine::Engine* eng = hostEngine();
    State& s = state();
    if (!eng || s.pumped == eng) return;
    s.pumped = eng;
    eng->addFramePump(&pump);
    eng->addShutdownHook([] {
        State& st = state();
        for (auto& t : st.talks)
            if (!t->over) release(*t);
        // Their threads are waited for here, while the process is whole.
        st.talks.clear();
        st.dropped.clear();
        st.listing = nullptr;
        st.pumped = nullptr;
    });
}

// ---- the module's calls -----------------------------------------------------

// (): the voices, or null while the system is being asked: "voices" follows.
Value voiceList(Value, std::span<const Value>) {
    State& s = state();
    if (!s.listed) {
        const uint64_t id = currentCompartmentId();
        if (std::find(s.waitingForVoices.begin(), s.waitingForVoices.end(), id) == s.waitingForVoices.end())
            s.waitingForVoices.push_back(id);
        if (!s.listing) s.listing = Job::start([](Job& j) { j.voices = speech::voices(); });
        return ev::null();
    }
    return hostArrayOf(s.voices.size(), [&s](size_t i) -> Value {
        const speech::Voice& v = s.voices[i];
        ObjectBuilder o;
        o.set("voiceURI", v.id);
        o.set("name", v.name);
        o.set("lang", v.lang);
        o.set("default", v.isDefault);
        return o.get();
    });
}

// (utterance, text, voiceURI, lang, rate, pitch, volume)
Value speakCall(Value, std::span<const Value> a) {
    speech::Request request;
    request.text = ev::toUtf8(argAt(a, 1));
    request.voice = ev::toUtf8(argAt(a, 2));
    request.lang = ev::toUtf8(argAt(a, 3));
    request.rate = numAt(a, 4);
    request.pitch = numAt(a, 5);
    request.volume = numAt(a, 6);

    auto t = std::make_unique<Talk>();
    t->compartment = currentCompartmentId();
    t->id = ++state().lastId;
    t->utterance = numAt(a, 0);
    t->volume = request.volume;
    const bool unheard = silent();
    t->aloud = speech::speaksItself() && !unheard;
    t->job = Job::start([request, id = t->id, aloud = t->aloud](Job& j) {
        if (aloud) {
            j.worked = !j.cancelled && speech::speak(id, request);
            if (j.worked && j.cancelled) speech::stop();
        } else if (speech::speaksItself()) {
            renderSilence(request, j.rendered);
            j.worked = true;
        } else {
            j.worked = speech::render(request, j.rendered, j.cancelled);
        }
    });
    state().talks.push_back(std::move(t));
    return ev::undefined();
}

Value cancelCall(Value, std::span<const Value>) {
    for (auto& t : state().talks)
        if (!t->over && t->compartment == currentCompartmentId()) release(*t);
    return ev::undefined();
}

// (paused)
Value pauseCall(Value, std::span<const Value> a) {
    const bool paused = boolAt(a, 0);
    for (auto& t : state().talks) {
        if (t->over || t->compartment != currentCompartmentId() || t->paused == paused) continue;
        t->paused = paused;
        if (t->job) continue;
        if (t->aloud) paused ? speech::pause() : speech::resume();
        else if (broaudio::Engine* e = audio()) e->setPlaybackPlaying(t->playback, !paused);
    }
    return ev::undefined();
}

}  // namespace

double speechDueInMs() {
    double due = state().pumping ? 10.0 : std::numeric_limits<double>::infinity();
    for (const auto& t : state().talks) {
        // A thread or the speaker wakes the loop itself.
        if (t->over || t->paused || t->job || t->aloud || t->playback < 0) continue;
        broaudio::Engine* a = audio();
        const double at = a ? a->getPlaybackPositionSeconds(t->playback) : 0;
        const double next = t->next < t->boundaries.size() ? t->boundaries[t->next].seconds : t->seconds;
        due = std::min(due, std::max(5.0, (next - at) * 1000.0));
    }
    return due;
}

void installSpeechSynthesisModule() {
    hookEngine();
    const ev::Persistent global(ev::globalValue("globalThis").value);
    ObjectBuilder native;
    native.def("on", 1, [](Value, std::span<const Value> a) -> Value {
        setRealmHook("speech", argAt(a, 0));
        return ev::undefined();
    });
    native.def("voices", 0, voiceList);
    native.def("speak", 7, speakCall);
    native.def("cancel", 0, cancelCall);
    native.def("pause", 1, pauseCall);
    ev::setProperty(global.get(), "__bro_speech", native.get());
    ev::runEntry(bro_speech_synthesis_main);
    ev::deleteProperty(global.get(), "__bro_speech");
    for (const char* name : {"speechSynthesis", "SpeechSynthesis", "SpeechSynthesisUtterance", "SpeechSynthesisVoice",
                             "SpeechSynthesisEvent", "SpeechSynthesisErrorEvent"})
        adoptGlobalProperty(name);
}

}  // namespace bro::bronze_host
