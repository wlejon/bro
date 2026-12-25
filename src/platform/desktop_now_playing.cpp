#include "platform/desktop_now_playing.h"

#include "platform/desktop_platform.h"

#include <mutex>
#include <utility>

#if defined(__linux__) && defined(BRO_HAVE_BRODBUS) && BRO_HAVE_BRODBUS
#define BRO_NOW_PLAYING_MPRIS 1
#else
#define BRO_NOW_PLAYING_MPRIS 0
#endif

namespace bro::platform::desktop {

namespace {
NowPlaying g_now;
std::mutex g_mutex;
std::vector<MediaCommand> g_commands;
}  // namespace

bool nowPlayingNative() {
#if defined(__APPLE__) || defined(_WIN32) || BRO_NOW_PLAYING_MPRIS
    return !isHeadless();
#else
    return false;
#endif
}

void setNowPlaying(const NowPlaying& now) {
    g_now = now;
#if defined(__APPLE__) || defined(_WIN32) || BRO_NOW_PLAYING_MPRIS
    if (nowPlayingNative()) showNowPlaying(now);
#endif
}

#if !BRO_NOW_PLAYING_MPRIS
void nameNowPlaying(const std::string&, const std::string&) {}
#endif

const NowPlaying& nowPlaying() { return g_now; }

void queueMediaCommand(const MediaCommand& command) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_commands.push_back(command);
}

std::vector<MediaCommand> takeMediaCommands() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return std::exchange(g_commands, {});
}

}  // namespace bro::platform::desktop
