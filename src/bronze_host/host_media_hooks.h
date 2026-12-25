#pragma once

// WebCodecs, the media streams and MediaRecorder: JavaScript
// (js/webcodecs_data.js, js/codecs.js, js/image_decoder.js, js/media_capture.js,
// js/media_recorder.js, js/media_play.js) over
// `__bro_media` (host_media_hooks.cpp, host_media_capture.cpp,
// host_media_play.cpp).

#include "bronze_host/host_builder.h"

#include <memory>

namespace broaudio { struct MediaElementOutput; }
namespace bro::layout { class LiveSound; }
namespace bro::video { class CodecWork; }

namespace bro::bronze_host {

/// A codec on a thread of its own, as `__bro_media` hands one to its modules.
Value makeCodecSession(std::unique_ptr<video::CodecWork> work);

/// VideoFrame, the codecs and ImageDecoder: on the page, and on a worker's thread.
void installWebCodecsModule();
/// captureStream, the tracks, MediaRecorder and MediaSource: the page's.
void installMediaCaptureModule();

/// What a `VideoEncoder` whose config has an `output` callback is; undefined for any other config.
Value makeWebCodecsVideoEncoder(Value config);
/// MediaStream, once broaudio has made it, with its tracks.
void extendMediaStream();
/// A reload: what the page was encoding, decoding and capturing goes with it.
void shutdownMediaHooks();

/// `__bro_media`'s part about canvases, media elements and the microphone.
void addCaptureHooks(ObjectBuilder& b);
void closeMicrophones();

/// And about playing a MediaStream (host_media_play.cpp).
void addPlayHooks(ObjectBuilder& b);
void closeLiveSounds();
/// And about MediaSource (host_media_source.cpp).
void addMediaSourceHooks(ObjectBuilder& b);
/// And about text tracks and the cues they show (host_text_tracks.cpp).
void addTextTrackHooks(ObjectBuilder& b);
/// And about the controls of an element with `controls` (host_media_controls.cpp).
void addMediaControlHooks(ObjectBuilder& b);
/// What a `playSound` of `__bro_media` is; null for anything else.
std::shared_ptr<layout::LiveSound> liveSoundOf(Value v);
/// What createMediaStreamSource's node writes its level to; null when it is the microphone's own stream.
std::shared_ptr<broaudio::MediaElementOutput> mediaStreamOutputOf(Value stream);

/// What a module put on `__bro_media` as `name`, called; undefined when it put nothing.
ev::CallResult callMediaHook(const char* name, Value arg);

}  // namespace bro::bronze_host
