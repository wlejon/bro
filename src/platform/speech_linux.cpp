// speech.h on Linux: speech-dispatcher, through its client library when that is
// installed. The daemon plays the voice itself; the library's thread reports
// what it has come to. Each word is preceded by an SSML mark named after its
// place in the text, which comes back as the word is spoken.
#include "platform/speech.h"

#include "util/main_loop_wake.h"

#include <dlfcn.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <type_traits>
#include <utility>

namespace bro::platform::speech {

namespace {

// libspeechd's interface, as its header has it.
enum SpdMode { kThreaded = 1 };
enum SpdPriority { kText = 3 };
enum SpdDataMode { kSsml = 1 };
enum SpdNotification { kAllNotifications = 0x3f };
enum SpdEvent { kBegin = 0, kEnd = 1, kIndexMark = 2, kCancel = 3 };
using SpdCallback = void (*)(size_t message, size_t client, int event);
using SpdMarkCallback = void (*)(size_t message, size_t client, int event, char* mark);
struct SpdConnection {  // the public front of it
    SpdCallback begin, end, cancel, pause, resume;
    SpdMarkCallback mark;
};
struct SpdVoice {
    char* name;
    char* language;
    char* variant;
};

struct Library {
    SpdConnection* (*open)(const char* client, const char* connection, const char* user, int mode) = nullptr;
    int (*say)(SpdConnection*, int priority, const char* text) = nullptr;
    int (*cancel)(SpdConnection*) = nullptr;
    int (*pause)(SpdConnection*) = nullptr;
    int (*resume)(SpdConnection*) = nullptr;
    int (*setDataMode)(SpdConnection*, int) = nullptr;
    int (*setNotifications)(SpdConnection*, int) = nullptr;
    int (*setRate)(SpdConnection*, int) = nullptr;
    int (*setPitch)(SpdConnection*, int) = nullptr;
    int (*setVolume)(SpdConnection*, int) = nullptr;
    int (*setLanguage)(SpdConnection*, const char*) = nullptr;
    int (*setVoice)(SpdConnection*, const char*) = nullptr;
    SpdVoice** (*listVoices)(SpdConnection*) = nullptr;
    void (*freeVoices)(SpdVoice**) = nullptr;  // since 0.9
    SpdConnection* connection = nullptr;
};

struct Report {
    int event = 0;
    size_t message = 0;
    std::string mark;
};

std::mutex g_libraryMutex;  // the calls into the library
std::mutex g_reportMutex;
std::vector<Report> g_reports;
size_t g_message = 0;   // the message being spoken, and whose it is
uint64_t g_speaking = 0;

void report(size_t message, int event, const char* mark) {
    {
        const std::lock_guard<std::mutex> lock(g_reportMutex);
        g_reports.push_back({event, message, mark ? mark : ""});
    }
    util::wakeMainLoop();
}
void onEvent(size_t message, size_t, int event) { report(message, event, nullptr); }
void onMark(size_t message, size_t, int event, char* mark) { report(message, event, mark); }

// The library with a connection to the daemon, or null. Holds g_libraryMutex.
Library* library() {
    static Library lib;
    static bool tried = false;
    if (tried) return lib.connection ? &lib : nullptr;
    tried = true;
    void* so = dlopen("libspeechd.so.2", RTLD_NOW | RTLD_LOCAL);
    if (!so) return nullptr;
    auto load = [so](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(so, name));
        return fn != nullptr;
    };
    const bool whole = load(lib.open, "spd_open") && load(lib.say, "spd_say") && load(lib.cancel, "spd_cancel") &&
                       load(lib.pause, "spd_pause") && load(lib.resume, "spd_resume") &&
                       load(lib.setDataMode, "spd_set_data_mode") &&
                       load(lib.setNotifications, "spd_set_notification_on") &&
                       load(lib.setRate, "spd_set_voice_rate") && load(lib.setPitch, "spd_set_voice_pitch") &&
                       load(lib.setVolume, "spd_set_volume") && load(lib.setLanguage, "spd_set_language") &&
                       load(lib.setVoice, "spd_set_synthesis_voice") && load(lib.listVoices, "spd_list_synthesis_voices");
    load(lib.freeVoices, "free_spd_voices");
    if (!whole) return nullptr;
    lib.connection = lib.open("bro", "speechSynthesis", nullptr, kThreaded);
    if (!lib.connection) return nullptr;
    lib.connection->begin = lib.connection->end = lib.connection->cancel = &onEvent;
    lib.connection->mark = &onMark;
    lib.setNotifications(lib.connection, kAllNotifications);
    lib.setDataMode(lib.connection, kSsml);
    return &lib;
}

std::string markup(const std::string& text) {
    std::string xml = "<speak>";
    size_t at = 0;
    auto copy = [&](size_t end) {
        for (; at < end; ++at) {
            const char c = text[at];
            if (c == '<') xml += "&lt;";
            else if (c == '>') xml += "&gt;";
            else if (c == '&') xml += "&amp;";
            else xml += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
        }
    };
    for (const Word& w : wordsOf(text)) {
        copy(w.byte);
        xml += "<mark name=\"" + std::to_string(w.index) + ":" + std::to_string(w.length) + "\"/>";
        copy(w.byte + w.bytes);
    }
    copy(text.size());
    return xml + "</speak>";
}

}  // namespace

std::vector<Voice> voices() {
    const std::lock_guard<std::mutex> lock(g_libraryMutex);
    std::vector<Voice> all;
    Library* lib = library();
    SpdVoice** list = lib ? lib->listVoices(lib->connection) : nullptr;
    for (SpdVoice** v = list; v && *v; ++v) {
        Voice voice;
        voice.id = voice.name = (*v)->name ? (*v)->name : "";
        voice.lang = (*v)->language ? (*v)->language : "";
        voice.isDefault = all.empty();
        if (!voice.name.empty()) all.push_back(std::move(voice));
    }
    if (list && lib->freeVoices) lib->freeVoices(list);
    return all;
}

bool render(const Request&, Rendered&, const std::atomic<bool>&) { return false; }

bool speaksItself() { return true; }

bool speak(uint64_t id, const Request& request) {
    const std::lock_guard<std::mutex> lock(g_libraryMutex);
    Library* lib = library();
    if (!lib) return false;
    SpdConnection* c = lib->connection;
    if (!request.lang.empty()) lib->setLanguage(c, request.lang.c_str());
    if (!request.voice.empty()) lib->setVoice(c, request.voice.c_str());
    // All of its settings run from -100 to 100, 0 being a person's.
    auto setting = [](double v) { return static_cast<int>(std::lround(std::clamp(v, -100.0, 100.0))); };
    lib->setRate(c, setting(100.0 * std::log(std::clamp(request.rate, 0.1, 10.0)) / std::log(3.0)));
    lib->setPitch(c, setting((request.pitch - 1.0) * 100.0));
    lib->setVolume(c, setting(request.volume * 200.0 - 100.0));
    const int message = lib->say(c, kText, markup(request.text).c_str());
    if (message < 0) return false;
    const std::lock_guard<std::mutex> reports(g_reportMutex);
    g_message = static_cast<size_t>(message);
    g_speaking = id;
    return true;
}

void stop() {
    const std::lock_guard<std::mutex> lock(g_libraryMutex);
    if (Library* lib = library()) lib->cancel(lib->connection);
}
void pause() {
    const std::lock_guard<std::mutex> lock(g_libraryMutex);
    if (Library* lib = library()) lib->pause(lib->connection);
}
void resume() {
    const std::lock_guard<std::mutex> lock(g_libraryMutex);
    if (Library* lib = library()) lib->resume(lib->connection);
}

std::vector<Spoken> takeSpoken() {
    const std::lock_guard<std::mutex> lock(g_reportMutex);
    std::vector<Spoken> out;
    std::vector<Report> early;
    for (const Report& r : g_reports) {
        // Messages are numbered upwards: one from before is of an utterance
        // since stopped, one from after of an utterance speak() is starting.
        if (r.message > g_message) early.push_back(r);
        if (r.message != g_message) continue;
        Spoken s;
        s.id = g_speaking;
        if (r.event == kBegin) s.what = Spoken::What::Began;
        else if (r.event == kEnd) s.what = Spoken::What::Ended;
        else if (r.event == kCancel) s.what = Spoken::What::Stopped;
        else if (r.event == kIndexMark && std::sscanf(r.mark.c_str(), "%u:%u", &s.index, &s.length) == 2)
            s.what = Spoken::What::Word;
        else continue;
        out.push_back(s);
    }
    g_reports = std::move(early);
    return out;
}

}  // namespace bro::platform::speech
