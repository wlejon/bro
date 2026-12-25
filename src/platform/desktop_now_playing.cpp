#include "platform/desktop_now_playing.h"

#include "platform/desktop_platform.h"

#include <mutex>
#include <utility>

namespace bro::platform::desktop {

namespace {
NowPlaying g_now;
std::mutex g_mutex;
std::vector<MediaCommand> g_commands;
}  // namespace

bool nowPlayingNative() {
#ifdef __APPLE__
    return !isHeadless();
#else
    return false;
#endif
}

void setNowPlaying(const NowPlaying& now) {
    g_now = now;
#ifdef __APPLE__
    if (nowPlayingNative()) showNowPlaying(now);
#endif
}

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
