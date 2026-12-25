#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bro::platform::desktop {

/// What the desktop's media controls and keys can ask of a player.
enum class MediaAction : uint8_t { Play, Pause, PlayPause, Stop, Previous, Next, SeekBackward, SeekForward, SeekTo };
constexpr uint32_t mediaActionBit(MediaAction a) { return 1u << static_cast<uint32_t>(a); }

/// What the app is playing, as the desktop shows it.
struct NowPlaying {
    bool active = false;       // false: nothing, and the media keys go elsewhere
    bool playing = false;
    std::string title, artist, album;
    std::string artwork;       // an image file, "" for none
    double duration = 0;       // seconds; 0 when it has no end or none is known
    double position = 0;       // at the time it was set; it runs on at `rate`
    double rate = 1;
    uint32_t actions = 0;      // mediaActionBit of each that is answered
};

struct MediaCommand {
    MediaAction action = MediaAction::Play;
    double seconds = 0;        // SeekTo: where to. SeekBackward/Forward: how far, 0 when not said
};

/// Shows `now` in the desktop's media controls and takes the media keys, or
/// with `active` false gives both up. Main thread. macOS: Control Center's Now
/// Playing (MediaPlayer). Windows: the main window's SystemMediaTransportControls.
/// Linux: an MPRIS player on the session bus. Headless it is only recorded.
void setNowPlaying(const NowPlaying& now);
/// Whose it is, for the desktops that do not know it from the window (Linux).
/// Before the first setNowPlaying.
void nameNowPlaying(const std::string& appId, const std::string& appName);
/// What was last set.
const NowPlaying& nowPlaying();
/// Whether the desktop is told: not headless, nor on a Linux build without D-Bus.
bool nowPlayingNative();

/// A command from the desktop (any thread), and all that have come since the
/// last take, oldest first.
void queueMediaCommand(const MediaCommand& command);
std::vector<MediaCommand> takeMediaCommands();

/// The platform's half: desktop_now_playing_mac.mm, _win.cpp, _linux.cpp.
void showNowPlaying(const NowPlaying& now);

}  // namespace bro::platform::desktop
