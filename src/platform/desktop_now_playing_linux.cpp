// What a Linux desktop shows of the media session (desktop_now_playing.h): the
// player org.mpris.MediaPlayer2.<app> on the session bus, which the desktop's
// media controls, the media keys and playerctl talk to. It has a thread and a
// bus connection of its own, there while something is playing or paused.

#include "platform/desktop_now_playing.h"

#include "util/log.h"

#include <brodbus/brodbus.h>
#include <systemd/sd-bus.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/eventfd.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace bro::platform::desktop {

namespace {

constexpr const char* kPath = "/org/mpris/MediaPlayer2";
constexpr const char* kRoot = "org.mpris.MediaPlayer2";
constexpr const char* kPlayer = "org.mpris.MediaPlayer2.Player";
constexpr const char* kNoTrack = "/org/mpris/MediaPlayer2/TrackList/NoTrack";
constexpr const char* kTrack = "/org/bro/track/";

using Clock = std::chrono::steady_clock;

double secondsSince(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }
std::int64_t micros(double seconds) {
    return std::isfinite(seconds) ? static_cast<std::int64_t>(std::llround(std::clamp(seconds, 0.0, 1e9) * 1e6)) : 0;
}

/// A file as a file:// URI.
std::string uriOf(const std::string& path) {
    if (path.empty()) return {};
    std::string uri = "file://";
    for (const char c : path) {
        const auto b = static_cast<unsigned char>(c);
        if ((b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9') || std::strchr("/-_.~", c)) {
            uri += c;
        } else {
            constexpr char hex[] = "0123456789ABCDEF";
            uri += '%';
            uri += hex[b >> 4];
            uri += hex[b & 15];
        }
    }
    return uri;
}

/// An id as one element of a bus name: letters, digits, _ and -, not a digit first.
std::string elementOf(const std::string& id) {
    std::string out;
    for (const char c : id) {
        const bool fits = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        out += fits ? c : '_';
    }
    if (out.empty()) return "bro";
    return out[0] >= '0' && out[0] <= '9' ? "_" + out : out;
}

class Player {
public:
    void name(const std::string& id, const std::string& title) {
        std::lock_guard<std::mutex> lock(mutex_);
        id_ = id;
        title_ = title;
    }

    void show(const NowPlaying& now) {
        if (!now.active) return stop();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            next_ = now;
            nextAt_ = Clock::now();
        }
        if (thread_.joinable() && !ended_.load(std::memory_order_acquire)) return wake();
        stop();         // (the bus has gone since)
        wake_ = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (wake_ < 0) return;
        over_.store(false, std::memory_order_relaxed);
        ended_.store(false, std::memory_order_relaxed);
        thread_ = std::thread([this] {
            run();
            ended_.store(true, std::memory_order_release);
        });
    }

    void stop() {
        if (!thread_.joinable()) return;
        over_.store(true, std::memory_order_release);
        wake();
        thread_.join();
        ::close(wake_);
        wake_ = -1;
    }

    ~Player() { stop(); }

private:
    void wake() {
        const std::uint64_t one = 1;
        [[maybe_unused]] const auto n = ::write(wake_, &one, sizeof one);
    }

    void run() {
        take();
        std::string err;
        bus_ = brodbus::Bus::open_user(&err);
        if (!bus_) {
            if (!warned_) LOG_WARN("media session: no session bus (%s)", err.c_str());
            warned_ = true;
            return;
        }
        brodbus::Slot root, player;
        sd_bus_slot *rootSlot = nullptr, *playerSlot = nullptr;
        const bool there = sd_bus_add_object_vtable(bus_->raw(), &rootSlot, kPath, kRoot, rootTable(), this) >= 0 &&
                           sd_bus_add_object_vtable(bus_->raw(), &playerSlot, kPath, kPlayer, playerTable(), this) >= 0;
        root.reset(rootSlot);
        player.reset(playerSlot);
        std::string name = std::string(kRoot) + "." + elementOf(appId_);
        // Another window of the app has the name: this is one more instance.
        bool named = there && bus_->request_name(name, 0, &err);
        if (there && !named) {
            name += ".instance" + std::to_string(::getpid());
            named = bus_->request_name(name, 0, &err);
        }
        if (!named) {
            if (!warned_) LOG_WARN("media session: not on the session bus (%s)", err.c_str());
            warned_ = true;
        }

        while (named) {
            int r = 0;
            while ((r = bus_->process()) > 0) {}
            if (r < 0 || over_.load(std::memory_order_acquire)) break;
            if (tell()) continue;
            std::uint64_t until = UINT64_MAX;
            sd_bus_get_timeout(bus_->raw(), &until);
            if (until == 0) continue;
            pollfd fds[2] = {{bus_->get_fd(), static_cast<short>(sd_bus_get_events(bus_->raw())), 0}, {wake_, POLLIN, 0}};
            ::poll(fds, 2, -1);     // (nothing is left waiting for an answer, so nothing times out)
            std::uint64_t n = 0;
            if (fds[1].revents) {
                [[maybe_unused]] const auto got = ::read(wake_, &n, sizeof n);
            }
        }
        player.reset();
        root.reset();
        bus_->flush();
        bus_.reset();
    }

    // ---- what is playing (the thread's own from here on)

    bool take() {
        std::lock_guard<std::mutex> lock(mutex_);
        appId_ = id_;
        appTitle_ = title_;
        if (!next_) return false;
        now_ = std::move(*next_);
        next_.reset();
        at_ = nextAt_;
        return true;
    }

    // Takes up what show() left, and says what is different. True when there was any.
    bool tell() {
        const NowPlaying was = now_;
        const double expected = position();
        if (!take()) return false;
        const bool other = was.title != now_.title || was.artist != now_.artist || was.album != now_.album ||
                           was.artwork != now_.artwork || was.duration != now_.duration;
        if (was.title != now_.title || was.artist != now_.artist || was.album != now_.album) ++track_;

        const char* changed[12];
        int n = 0;
        if (was.playing != now_.playing) changed[n++] = "PlaybackStatus";
        if (other) changed[n++] = "Metadata";
        if (was.rate != now_.rate) changed[n++] = "Rate";
        if (was.actions != now_.actions)
            for (const char* can : {"CanGoNext", "CanGoPrevious", "CanPlay", "CanPause", "CanSeek"}) changed[n++] = can;
        changed[n] = nullptr;
        if (n > 0) sd_bus_emit_properties_changed_strv(bus_->raw(), kPath, kPlayer, const_cast<char**>(changed));
        // The desktop runs the position on by itself, and has to be told of a jump.
        if (std::fabs(position() - expected) > 0.5)
            bus_->emit_signal(kPath, kPlayer, "Seeked", [this](brodbus::Message& m) {
                sd_bus_message_append(m.raw(), "x", micros(position()));
            });
        return true;
    }

    double position() const {
        const double at = now_.position + (now_.playing ? secondsSince(at_) * now_.rate : 0.0);
        return now_.duration > 0 ? std::clamp(at, 0.0, now_.duration) : std::max(0.0, at);
    }
    std::string trackPath() const { return kTrack + std::to_string(track_); }
    bool can(MediaAction a) const { return (now_.actions & mediaActionBit(a)) != 0; }
    bool canPlay() const { return can(MediaAction::Play) || can(MediaAction::PlayPause); }
    bool canPause() const { return can(MediaAction::Pause) || can(MediaAction::PlayPause); }
    bool canSeek() const { return can(MediaAction::SeekTo) || can(MediaAction::SeekForward) || can(MediaAction::SeekBackward); }

    // ---- org.mpris.MediaPlayer2

    static Player& self(void* p) { return *static_cast<Player*>(p); }
    static int done(sd_bus_message* m) { return sd_bus_reply_method_return(m, ""); }

    static int rootGet(sd_bus*, const char*, const char*, const char* name, sd_bus_message* reply, void* data, sd_bus_error*) {
        const Player& p = self(data);
        const std::string what = name;
        if (what == "Identity") return sd_bus_message_append(reply, "s", p.appTitle_.empty() ? "bro" : p.appTitle_.c_str());
        if (what == "DesktopEntry") return sd_bus_message_append(reply, "s", p.appId_.c_str());
        if (what == "SupportedUriSchemes" || what == "SupportedMimeTypes") return sd_bus_message_append(reply, "as", 0);
        return sd_bus_message_append(reply, "b", 0);    // CanQuit, CanRaise, HasTrackList
    }
    static int nothing(sd_bus_message* m, void*, sd_bus_error*) { return done(m); }

    static const sd_bus_vtable* rootTable() {
        static const sd_bus_vtable table[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("CanQuit", "b", rootGet, 0, 0),
            SD_BUS_PROPERTY("CanRaise", "b", rootGet, 0, 0),
            SD_BUS_PROPERTY("HasTrackList", "b", rootGet, 0, 0),
            SD_BUS_PROPERTY("Identity", "s", rootGet, 0, 0),
            SD_BUS_PROPERTY("DesktopEntry", "s", rootGet, 0, 0),
            SD_BUS_PROPERTY("SupportedUriSchemes", "as", rootGet, 0, 0),
            SD_BUS_PROPERTY("SupportedMimeTypes", "as", rootGet, 0, 0),
            SD_BUS_METHOD("Raise", "", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Quit", "", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_VTABLE_END,
        };
        return table;
    }

    // ---- org.mpris.MediaPlayer2.Player

    int appendMetadata(sd_bus_message* m) const {
        int r = sd_bus_message_open_container(m, 'a', "{sv}");
        if (r >= 0) r = sd_bus_message_append(m, "{sv}", "mpris:trackid", "o", trackPath().c_str());
        if (r >= 0 && now_.duration > 0 && std::isfinite(now_.duration))
            r = sd_bus_message_append(m, "{sv}", "mpris:length", "x", micros(now_.duration));
        const std::string art = uriOf(now_.artwork);
        if (r >= 0 && !art.empty()) r = sd_bus_message_append(m, "{sv}", "mpris:artUrl", "s", art.c_str());
        if (r >= 0 && !now_.title.empty()) r = sd_bus_message_append(m, "{sv}", "xesam:title", "s", now_.title.c_str());
        if (r >= 0 && !now_.artist.empty())
            r = sd_bus_message_append(m, "{sv}", "xesam:artist", "as", 1, now_.artist.c_str());
        if (r >= 0 && !now_.album.empty()) r = sd_bus_message_append(m, "{sv}", "xesam:album", "s", now_.album.c_str());
        return r < 0 ? r : sd_bus_message_close_container(m);
    }

    static int playerGet(sd_bus*, const char*, const char*, const char* name, sd_bus_message* reply, void* data, sd_bus_error*) {
        const Player& p = self(data);
        const std::string what = name;
        const auto yes = [&](bool b) { return sd_bus_message_append(reply, "b", b ? 1 : 0); };
        if (what == "PlaybackStatus") return sd_bus_message_append(reply, "s", p.now_.playing ? "Playing" : "Paused");
        if (what == "Metadata") return p.appendMetadata(reply);
        if (what == "Position") return sd_bus_message_append(reply, "x", micros(p.position()));
        if (what == "Rate" || what == "MinimumRate" || what == "MaximumRate")
            return sd_bus_message_append(reply, "d", p.now_.rate > 0 ? p.now_.rate : 1.0);
        if (what == "Volume") return sd_bus_message_append(reply, "d", 1.0);
        if (what == "CanGoNext") return yes(p.can(MediaAction::Next));
        if (what == "CanGoPrevious") return yes(p.can(MediaAction::Previous));
        if (what == "CanPlay") return yes(p.canPlay());
        if (what == "CanPause") return yes(p.canPause());
        if (what == "CanSeek") return yes(p.canSeek());
        return yes(true);       // CanControl
    }

    template <MediaAction kAction>
    static int press(sd_bus_message* m, void* data, sd_bus_error*) {
        const Player& p = self(data);
        const bool taken = kAction == MediaAction::PlayPause ? p.canPlay() || p.canPause()
                           : kAction == MediaAction::Play    ? p.canPlay()
                           : kAction == MediaAction::Pause   ? p.canPause()
                                                             : p.can(kAction);
        if (taken) queueMediaCommand({kAction, 0});
        return done(m);
    }

    static int seek(sd_bus_message* m, void* data, sd_bus_error*) {
        const Player& p = self(data);
        std::int64_t by = 0;
        if (const int r = sd_bus_message_read(m, "x", &by); r < 0) return r;
        const double seconds = static_cast<double>(by) * 1e-6;
        const MediaAction step = by < 0 ? MediaAction::SeekBackward : MediaAction::SeekForward;
        if (by == 0) return done(m);
        if (p.can(MediaAction::SeekTo)) {
            // Past the end is the next track, by the specification.
            if (p.now_.duration > 0 && p.position() + seconds > p.now_.duration && p.can(MediaAction::Next))
                queueMediaCommand({MediaAction::Next, 0});
            else
                queueMediaCommand({MediaAction::SeekTo, std::max(0.0, p.position() + seconds)});
        } else if (p.can(step)) {
            queueMediaCommand({step, std::fabs(seconds)});
        }
        return done(m);
    }

    static int setPosition(sd_bus_message* m, void* data, sd_bus_error*) {
        const Player& p = self(data);
        const char* track = nullptr;
        std::int64_t to = 0;
        if (const int r = sd_bus_message_read(m, "ox", &track, &to); r < 0) return r;
        // (Meant for a track that is over, or for no place in this one, it is ignored.)
        const double seconds = static_cast<double>(to) * 1e-6;
        const bool here = std::strcmp(track, kNoTrack) != 0 && p.trackPath() == track;
        if (here && to >= 0 && (p.now_.duration <= 0 || seconds <= p.now_.duration) && p.can(MediaAction::SeekTo))
            queueMediaCommand({MediaAction::SeekTo, seconds});
        return done(m);
    }

    static const sd_bus_vtable* playerTable() {
        constexpr auto kTold = SD_BUS_VTABLE_PROPERTY_EMITS_CHANGE;
        static const sd_bus_vtable table[] = {
            SD_BUS_VTABLE_START(0),
            SD_BUS_PROPERTY("PlaybackStatus", "s", playerGet, 0, kTold),
            SD_BUS_PROPERTY("Rate", "d", playerGet, 0, kTold),
            SD_BUS_PROPERTY("MinimumRate", "d", playerGet, 0, 0),
            SD_BUS_PROPERTY("MaximumRate", "d", playerGet, 0, 0),
            SD_BUS_PROPERTY("Metadata", "a{sv}", playerGet, 0, kTold),
            SD_BUS_PROPERTY("Volume", "d", playerGet, 0, 0),
            SD_BUS_PROPERTY("Position", "x", playerGet, 0, 0),
            SD_BUS_PROPERTY("CanGoNext", "b", playerGet, 0, kTold),
            SD_BUS_PROPERTY("CanGoPrevious", "b", playerGet, 0, kTold),
            SD_BUS_PROPERTY("CanPlay", "b", playerGet, 0, kTold),
            SD_BUS_PROPERTY("CanPause", "b", playerGet, 0, kTold),
            SD_BUS_PROPERTY("CanSeek", "b", playerGet, 0, kTold),
            SD_BUS_PROPERTY("CanControl", "b", playerGet, 0, 0),
            SD_BUS_METHOD("Next", "", "", press<MediaAction::Next>, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Previous", "", "", press<MediaAction::Previous>, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Pause", "", "", press<MediaAction::Pause>, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("PlayPause", "", "", press<MediaAction::PlayPause>, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Stop", "", "", press<MediaAction::Stop>, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Play", "", "", press<MediaAction::Play>, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("Seek", "x", "", seek, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("SetPosition", "ox", "", setPosition, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_METHOD("OpenUri", "s", "", nothing, SD_BUS_VTABLE_UNPRIVILEGED),
            SD_BUS_SIGNAL("Seeked", "x", 0),
            SD_BUS_VTABLE_END,
        };
        return table;
    }

    std::mutex mutex_;                  // the four below
    std::string id_, title_;
    std::optional<NowPlaying> next_;
    Clock::time_point nextAt_{};
    std::atomic<bool> over_{false}, ended_{false};
    int wake_ = -1;
    std::thread thread_;

    // The thread's own.
    std::unique_ptr<brodbus::Bus> bus_;
    std::string appId_, appTitle_;
    NowPlaying now_;
    Clock::time_point at_{};            // when now_.position was so
    std::uint64_t track_ = 1;
    bool warned_ = false;
};

Player& player() {
    static Player p;
    return p;
}

}  // namespace

void nameNowPlaying(const std::string& appId, const std::string& appName) { player().name(appId, appName); }
void showNowPlaying(const NowPlaying& now) { player().show(now); }

}  // namespace bro::platform::desktop
