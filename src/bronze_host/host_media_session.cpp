// navigator.mediaSession (docs/media-session-api.js) and the desktop's media
// controls (platform/desktop_now_playing.h). js/media_session.js holds what the
// page says; here, once a frame, it is joined with the media element that
// plays, the desktop is told when that changed, and what the desktop asks goes
// to the page's handler or, where it set none, to the element.

#include "bronze_host/host_media_session.h"

#include "bronze_host/host_builder.h"
#include "bronze_host/host_compartment.h"
#include "bronze_host/host_element.h"
#include "bronze_host/host_element_video.h"
#include "bronze_host/host_global_kinds.h"
#include "bronze_host/host_js_modules.h"
#include "bronze_host/host_runtime.h"
#include "dom/document.h"
#include "dom/element.h"
#include "engine/app_runtime.h"
#include "engine/engine.h"
#include "layout/el_video.h"
#include "platform/desktop_now_playing.h"
#include "util/asset_path.h"
#include "util/media_file.h"
#include "util/remote_asset.h"
#include "util/subresource_access.h"

#include "embed/embed.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <memory>
#include <string>
#include <thread>

extern "C" void bro_media_session_main();

namespace bro::bronze_host {

namespace ev = bronze::embed;
namespace desktop = platform::desktop;
using desktop::MediaAction;
using ev::Value;

namespace {

// A sound shorter than this is an effect, not something played: it takes no
// media keys (as in Chromium).
constexpr double kShortestSeconds = 5.0;
constexpr double kSeekSeconds = 10.0;
constexpr uint32_t kElementActions =
    desktop::mediaActionBit(MediaAction::Play) | desktop::mediaActionBit(MediaAction::Pause) |
    desktop::mediaActionBit(MediaAction::Stop) | desktop::mediaActionBit(MediaAction::SeekBackward) |
    desktop::mediaActionBit(MediaAction::SeekForward) | desktop::mediaActionBit(MediaAction::SeekTo);

double secondsNow() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Session {
    // What the page said.
    bool hasMetadata = false;
    std::string title, artist, album, artworkUrl, state = "none";
    uint32_t actions = 0;
    bool hasPosition = false;
    double duration = 0, rate = 1, position = 0, positionSetAt = 0;
    // The element whose sound is what plays, and the picture as a file.
    dom::Element* element = nullptr;
    std::string artworkLoading;
    std::future<std::shared_ptr<util::MediaFile>> artworkFetch;
    std::shared_ptr<util::MediaFile> artwork;
    double shownAt = 0;
};
Session g_session;

bool plays(const layout::ElVideo* v) {
    if (!v || !v->hasSound() || v->muted()) return false;
    const double d = v->duration();
    return !std::isfinite(d) || d <= 0 || d >= kShortestSeconds;
}

layout::ElVideo* controlOf(const dom::Document* doc, dom::Element* el) {
    if (!doc || !el || !doc->videoElements().count(el) || !doc->ownsNode(el)) return nullptr;
    auto* v = el->videoControl();
    return plays(v) ? v : nullptr;
}

// The one shown stays while it plays; else one that plays; else, paused, it stays.
layout::ElVideo* chooseElement(const dom::Document* doc) {
    layout::ElVideo* current = controlOf(doc, g_session.element);
    if (current && current->isPlaying()) return current;
    if (doc) {
        for (dom::Element* el : doc->videoElements()) {
            auto* v = controlOf(doc, el);
            if (!v || !v->isPlaying()) continue;
            g_session.element = el;
            return v;
        }
    }
    if (!current) g_session.element = nullptr;
    return current;
}

void loadArtwork() {
    Session& s = g_session;
    if (s.artworkUrl != s.artworkLoading) {
        s.artworkLoading = s.artworkUrl;
        s.artwork.reset();
        std::string path = util::pathForAppUrl(s.artworkUrl);
        if (path.empty()) path = util::appUrlPath(s.artworkUrl);
        if (path.empty()) path = s.artworkUrl;
        std::promise<std::shared_ptr<util::MediaFile>> done;
        s.artworkFetch = done.get_future();
        if (path.empty()) done.set_value(nullptr);
        else if (!util::isHttpUrl(path)) done.set_value(util::mediaFileOf(path));
        else if (!util::subresourceRefusal(path).empty()) done.set_value(nullptr);
        // Not waited for by anyone: it ends on its own thread.
        else std::thread([path, done = std::move(done)]() mutable { done.set_value(util::mediaFileOf(path)); }).detach();
    }
    if (s.artworkFetch.valid() && s.artworkFetch.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        s.artwork = s.artworkFetch.get();
}

desktop::NowPlaying describe(engine::Engine& engine, layout::ElVideo* v) {
    const Session& s = g_session;
    desktop::NowPlaying now;
    now.active = v || s.state != "none";
    if (!now.active) return now;
    now.playing = s.state == "playing" || (v && v->isPlaying());
    now.title = s.hasMetadata ? s.title : engine.document() ? engine.document()->title() : std::string();
    now.artist = s.artist;
    now.album = s.album;
    now.artwork = s.artwork ? s.artwork->path : std::string();
    now.actions = s.actions | (v ? kElementActions : 0u);
    const uint32_t both = desktop::mediaActionBit(MediaAction::Play) | desktop::mediaActionBit(MediaAction::Pause);
    if (now.actions & both) now.actions |= desktop::mediaActionBit(MediaAction::PlayPause);
    if (s.hasPosition) {
        now.duration = s.duration;
        now.rate = s.rate;
        const double run = now.playing ? (secondsNow() - s.positionSetAt) * s.rate : 0.0;
        now.position = std::clamp(s.position + run, 0.0, s.duration);
    } else if (v) {
        now.duration = v->duration();
        now.rate = v->playbackRate();
        now.position = v->currentTime();
    }
    if (!std::isfinite(now.duration)) now.duration = 0;
    return now;
}

// The position runs on by itself where it is shown: only a jump is told.
bool changed(const desktop::NowPlaying& a, const desktop::NowPlaying& b, double seconds) {
    if (a.active != b.active) return true;
    if (!b.active) return false;
    const double expected = a.position + (a.playing ? seconds * a.rate : 0.0);
    return a.playing != b.playing || a.title != b.title || a.artist != b.artist || a.album != b.album ||
           a.artwork != b.artwork || a.duration != b.duration || a.rate != b.rate || a.actions != b.actions ||
           std::abs(expected - b.position) > 1.0;
}

void callElement(const char* method) {
    ev::Persistent self(hostElementValue(g_session.element));
    ev::Persistent fn(ev::getProperty(self.get(), method));
    if (ev::isFunction(fn.get())) (void)ev::call(fn.get(), self.get(), {});
}

void seekElement(double to) { seekMedia(g_session.element, std::max(0.0, to)); }

const char* nameOf(MediaAction a) {
    switch (a) {
        case MediaAction::Play: return "play";
        case MediaAction::Pause: return "pause";
        case MediaAction::PlayPause: return "playpause";
        case MediaAction::Stop: return "stop";
        case MediaAction::Previous: return "previoustrack";
        case MediaAction::Next: return "nexttrack";
        case MediaAction::SeekBackward: return "seekbackward";
        case MediaAction::SeekForward: return "seekforward";
        case MediaAction::SeekTo: return "seekto";
    }
    return "";
}

void run(engine::Engine& engine, desktop::MediaCommand c) {
    layout::ElVideo* v = chooseElement(engine.document());
    if (c.action == MediaAction::PlayPause)
        c.action = describe(engine, v).playing ? MediaAction::Pause : MediaAction::Play;
    if (ev::GlobalValue fn = ev::globalValue("__bro_mediaAction"); fn.found && ev::isFunction(fn.value)) {
        ev::Persistent f(fn.value);
        ev::Persistent name(ev::fromUtf8(nameOf(c.action)));
        Value args[2] = {name.get(), ev::fromDouble(c.seconds)};
        ev::CallResult r = ev::call(f.get(), ev::undefined(), args);
        if (r.thrown || ev::toBool(r.value)) return;
    }
    if (!v) return;
    const double by = c.seconds > 0 ? c.seconds : kSeekSeconds;
    switch (c.action) {
        case MediaAction::Play: callElement("play"); break;
        case MediaAction::Pause:
        case MediaAction::Stop: callElement("pause"); break;
        case MediaAction::SeekBackward: seekElement(v->currentTime() - by); break;
        case MediaAction::SeekForward: seekElement(v->currentTime() + by); break;
        case MediaAction::SeekTo: seekElement(c.seconds); break;
        default: break;
    }
}

constexpr MediaAction kActions[] = {MediaAction::Play, MediaAction::Pause, MediaAction::PlayPause,
                                    MediaAction::Stop, MediaAction::Previous, MediaAction::Next,
                                    MediaAction::SeekBackward, MediaAction::SeekForward, MediaAction::SeekTo};

}  // namespace

Value nowPlayingValue() {
    const desktop::NowPlaying& now = desktop::nowPlaying();
    if (!now.active) return ev::null();
    std::vector<MediaAction> taken;
    for (MediaAction a : kActions)
        if (now.actions & desktop::mediaActionBit(a)) taken.push_back(a);
    ObjectBuilder o;
    o.set("playing", ev::fromBool(now.playing));
    o.set("title", ev::fromUtf8(now.title));
    o.set("artist", ev::fromUtf8(now.artist));
    o.set("album", ev::fromUtf8(now.album));
    o.set("artwork", ev::fromUtf8(now.artwork));
    o.set("duration", ev::fromDouble(now.duration));
    o.set("position", ev::fromDouble(now.position));
    o.set("rate", ev::fromDouble(now.rate));
    ev::Persistent list(hostArrayOf(taken.size(), [&taken](size_t i) { return ev::fromUtf8(nameOf(taken[i])); }));
    o.set("actions", list.get());
    return o.get();
}

bool sendMediaCommand(const std::string& name, double seconds) {
    for (MediaAction a : kActions) {
        if (name != nameOf(a)) continue;
        desktop::queueMediaCommand({a, seconds});
        return true;
    }
    return false;
}

void installMediaSession() {
    ev::Persistent nav(ev::globalValue("navigator").value);
    ObjectBuilder b(nav.get());
    const bool child = inChildCompartment();
    if (!child) g_session = Session{};
    b.def("__mediaSessionSet", 11, [child](Value, std::span<const Value> a) -> Value {
        // The desktop shows one session, the app's own page's.
        if (child || a.size() < 11) return ev::undefined();
        Session& s = g_session;
        s.hasMetadata = ev::toBool(a[0]);
        s.title = ev::toUtf8(a[1]);
        s.artist = ev::toUtf8(a[2]);
        s.album = ev::toUtf8(a[3]);
        s.artworkUrl = ev::toUtf8(a[4]);
        s.state = ev::toUtf8(a[5]);
        s.actions = static_cast<uint32_t>(ev::toDouble(a[6]));
        const double duration = ev::toDouble(a[8]), rate = ev::toDouble(a[9]), position = ev::toDouble(a[10]);
        const bool has = ev::toBool(a[7]);
        if (has != s.hasPosition || duration != s.duration || rate != s.rate || position != s.position)
            s.positionSetAt = secondsNow();
        s.hasPosition = has;
        s.duration = duration;
        s.rate = rate;
        s.position = position;
        return ev::undefined();
    });
    ev::runEntry(bro_media_session_main);
    for (const char* name : {"MediaMetadata", "MediaSession", "__bro_mediaAction"}) adoptGlobalProperty(name);
}

void installMediaSessionPump(engine::Engine& engine) {
    engine.addFramePump([&engine] {
        auto commands = desktop::takeMediaCommands();
        for (const auto& c : commands) run(engine, c);
        if (!commands.empty() && ev::microtasksPending()) ev::drainMicrotasks();
        layout::ElVideo* v = chooseElement(engine.document());
        loadArtwork();
        const desktop::NowPlaying now = describe(engine, v);
        const double t = secondsNow();
        if (!changed(desktop::nowPlaying(), now, t - g_session.shownAt)) return;
        g_session.shownAt = t;
        const engine::AppRuntimeInfo& app = engine::currentApp();
        desktop::nameNowPlaying(app.id, app.manifest.name.empty() ? app.id : app.manifest.name);
        desktop::setNowPlaying(now);
    });
    engine.addShutdownHook([] {
        desktop::setNowPlaying({});
        g_session = Session{};
    });
}

}  // namespace bro::bronze_host
