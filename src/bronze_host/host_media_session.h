#pragma once

#include "embed/embed.h"

#include <string>

namespace bro::engine {
class Engine;
}

namespace bro::bronze_host {

/// `navigator.mediaSession` and `MediaMetadata` in the current realm, over the
/// navigator already there (host_media_session.cpp).
void installMediaSession();
/// The frame pump between the page and the desktop's media controls. Once.
void installMediaSessionPump(engine::Engine& engine);

/// Headless nowPlaying(): what the desktop was last told, null for nothing.
bronze::Value nowPlayingValue();
/// Headless mediaCommand(): one of the desktop's buttons, by its Media Session
/// action name or "playpause". False for a name that is none.
bool sendMediaCommand(const std::string& name, double seconds);

}  // namespace bro::bronze_host
