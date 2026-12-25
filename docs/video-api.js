// =============================================================================
// bro Video API, <video> playback + WebM/GIF encoders
// =============================================================================
//
// Two surfaces, always built into bro (vcpkg: libvpx/Opus):
//
//   1. <video> element playback, an HTMLMediaElement subset backed by the
//      engine's own pipeline for local files: WebM, Matroska, MP4 and
//      QuickTime. Video is VP8, VP9 or AV1 (CPU), or H.264 or H.265 (the
//      GPU's decoder on Windows and Linux, macOS's own there); audio is Opus,
//      AAC (LC, HE, HE v2) or PCM. HDR (PQ, HLG) is shown as SDR. See the
//      "<video> playback" section at the bottom of this file. Subtitles,
//      captions and other text tracks are in docs/text-track-api.js,
//      audioTracks and videoTracks in docs/media-tracks-api.js.
//   2. VideoEncoder / GifEncoder, RGBA frames in, .webm / .mp4 / .gif file out.
//
// Both reach files as `fs` would (docs/apps.md, Permissions): a <video> src
// outside the app's own folders needs `files` (refused, the load fails with
// MEDIA_ERR_SRC_NOT_SUPPORTED and the reason in error.message), and an
// encoder's `path` is written only where the app may write (refused, the
// constructor throws an Error with code 'EACCES' and the path).
//
// In a video-less build the encoders are absent (feature-detect
// `typeof VideoEncoder`); <video> elements still exist with the full JS
// surface callable, but nothing decodes, the element paints a black box,
// load() fails, duration stays NaN.
//
// VideoEncoder writes a WebM or MP4 file with a video track, VP9 encoded on the CPU
// (libvpx), AV1 encoded by the GPU's hardware encoder (`codec: 'av1'`,
// brovideo) or H.264 (`codec: 'h264'`), and an optional Opus or AAC audio track.
// For a film to be sent to people, `codec: 'h264'` into an .mp4: phones,
// televisions and QuickTime play that, and not always the others. Frames are RGBA in; audio is
// caller-provided interleaved float PCM (libopus). The audio track is only
// created when audioSampleRate is set in the constructor config.
//
// With an `output` callback and no `path`, VideoEncoder is WebCodecs' instead:
// VideoFrames in, chunks out (docs/webcodecs-api.js). MediaRecorder
// (docs/media-recorder-api.js) records a canvas, a media element or the
// microphone into WebM Blobs.
//
// GifEncoder writes an animated GIF89a with a per-frame 256-color palette
// (median-cut quantization). Suitable for sprite/animation export and for
// quick sharing of pixel art; for natural-image content prefer WebM.
//
// Available in both windowed and headless, and in a Worker: a worker that
// renders frames encodes them itself with addFrameRGBA, so the frames never
// cross to the page (addCanvasFrame / addViewportFrame are the page's; a
// worker has no canvas element or viewport, and they throw a TypeError
// there). An encoder is used on the thread that made it. Output paths are taken as-is
// (resolved against the engine's cwd), matching how `screenshot()` and
// `screenshotCanvas()` treat paths, no implicit basePath prepending.
// =============================================================================


// -----------------------------------------------------------------------------
// new VideoEncoder({ path, width, height, codec?, hdr?, fps?, fpsDen?, bitrateKbps?,
//                    keyframeIntervalSec?, quality?, threads?, rotation?,
//                    faststart?, fragmented? })
// -----------------------------------------------------------------------------
//
// Required:
//   path, output file path (string). One that ends in .mp4, .m4v, .m4a or
//                   .mov is an MP4 file with the same tracks (and H.264
//                   and AAC, which go into nothing else); any other name is a WebM file.
//   width,
//   height, frame size in pixels. Both must be even (4:2:0 chroma)
//                   and at most 16384.
//                   Omit BOTH, with audioSampleRate set, to write a
//                   sound-only file: an Opus track and no video track at
//                   all. addFrameRGBA() then refuses rather than silently
//                   dropping frames there is no track for.
//
// Optional:
//   codec, 'vp9' (default) | 'av1' | 'h264'. 'h264' is the system's encoder
//                   (Media Foundation, VideoToolbox, VA-API), hardware
//                   where there is one, at a constant `bitrateKbps`, into
//                   .mp4 or .mov. 'vp9' is libvpx on the CPU. 'av1' is
//                   the GPU's hardware encoder through brovideo (Media
//                   Foundation on Windows, VA-API on Linux), at a constant
//                   `bitrateKbps`; quality and threads do not apply. There
//                   is no software AV1: without a hardware encoder (or on
//                   macOS) the constructor throws, saying so. An RTX 4090
//                   encodes 4K60 AV1 faster than real time where 'good' VP9
//                   manages about 9 fps. On fine moving detail (fur at 4K)
//                   NVIDIA's lets colours drift between keyframes, into
//                   patches of green and red, at 150 Mb/s too: 'vp9' for a
//                   film that is kept. Either is BT.709 and says so. The
//                   container is by the path's name either way.
//   hdr, true: HDR10 (codec 'av1', Windows / Media Foundation; default
//                   false). A 10-bit stream in BT.2020 with the PQ transfer,
//                   said in the track's Colour element with a 1000-nit
//                   mastering display, so a player on an HDR display shows
//                   it as HDR. For a recording of the viewport
//                   (addViewportFrame): while the encoder is open (until
//                   finish) the engine renders HDR. Every 3D scene
//                   tonemaps for HDR: below SDR white the picture is the
//                   SDR one, and the highlights the SDR curve squeezes into
//                   its last few levels (the sun on glass, lit windows at
//                   night) go on up to about 1000 nits. The compositor
//                   keeps that at 16 bits, the UI carried to it at SDR white
//                   (203 nits), and each frame is read back as P010,
//                   converted on the GPU. The viewport must be even in both
//                   dimensions and opaque. addFrameRGBA and addCanvasFrame
//                   are refused (8-bit sRGB is not what it encodes).
//                   Everything else the page reads meanwhile (screenshot(),
//                   a scene's toImageData / captureFrame) is still SDR: the
//                   HDR picture clipped at SDR white.
//   fps, integer frames per second (default 30).
//   fpsDen, fps denominator if you need a non-integer rate
//                   (e.g. fps=24000, fpsDen=1001 for 23.976). Default 1.
//   bitrateKbps, VBR target. Default auto: ~0.07 bits/pixel/frame,
//                   clamped to [200, 8000]; for 'h264' ~0.12, up to 24000.
//   keyframeIntervalSec, max gap between keyframes (default 2). The
//                   encoder may insert extra keyframes on top of this.
//   quality, 'realtime' | 'good' | 'best' (default 'good').
//                   Maps to libvpx VPX_DL_REALTIME / GOOD / BEST and
//                   tunes cpu-used (7 / 3 / 0). On a 1080p flight with
//                   16 threads 'good' encodes about 36 fps, 'realtime' 160.
//   threads, encoder threads (default the machine's cores, up to 16).
//   rotation, 0 | 90 | 180 | 270 (default 0). How far a player has to
//                   turn the picture CLOCKWISE to show it the right way up.
//                   Metadata, not a pass over the pixels: the frames are
//                   written exactly as handed over, so a portrait clip is
//                   stored as landscape frames plus this tag - which is what
//                   a phone does. 0 writes no rotation metadata at all, so
//                   an ordinary file is unchanged. Anything that is not a
//                   quarter turn is ignored.
//   audioCodec, 'opus' (default) | 'aac' (default with 'h264'; into .mp4,
//                      .mov and .m4a). AAC-LC by broaudio's encoder.
//   audioSampleRate, 8000 / 12000 / 16000 / 24000 / 48000, for AAC 44100 and
//                      the others of its rates too. Set to enable the audio
//                      track; 0 (default) = no audio.
//   audioChannels, 1 (mono) or 2 (stereo). Default 2.
//   audioBitrateKbps, VBR target. Default 96; for AAC 80 a channel.
//   faststart, of an MP4: its header comes first, so that it plays over a
//                   network before all of it is there (default true). It is
//                   put there by finish(). false leaves it at the end.
//   fragmented, of an MP4: written in fragments (default false). It can be
//                   appended to a SourceBuffer (docs/media-source-api.js),
//                   and one that was cut short plays as far as it goes.
//
// Throws on invalid config or file open failure. Constructor returns an
// open encoder ready for frames.

const enc = new VideoEncoder({
    path: 'output/clip.webm',
    width: 256,
    height: 192,
    fps: 30,
    quality: 'realtime',
});


// -----------------------------------------------------------------------------
// enc.addFrameRGBA(uint8Array [, stride])
// -----------------------------------------------------------------------------
//
// Push one RGBA frame, top-down, 4 bytes per pixel. The buffer must hold at
// least stride*height bytes. `stride` defaults to width*4 and may not be less
// than that (a RangeError: rows would overlap past the buffer). Returns true; on
// encoder failure throws with the libvpx error string.
//
// The encoder copies the pixels and encodes them on its own thread, so the
// call returns at once (waiting only while a few frames are already queued)
// and the caller can reuse the same Uint8Array for the next frame; a page
// renders its next frame while this one encodes. An encode that fails throws
// at the next add*Frame call or at finish().

const frame = new Uint8Array(256 * 192 * 4);
for (let i = 0; i < 60; i++) {
    drawSomethingInto(frame);
    enc.addFrameRGBA(frame);
}


// -----------------------------------------------------------------------------
// enc.addCanvasFrame(canvasElement)
// -----------------------------------------------------------------------------
//
// Snapshot the canvas's surface (preserves alpha, no
// framebuffer flatten) and encode it. Same pixel-source path as the
// headless screenshotCanvas helper.
//
// The canvas dimensions must match the encoder dimensions. There's no
// implicit resize. RangeError if they differ.

const sheet = document.querySelector('#sheet');
sheet.width = 256;
sheet.height = 192;
const ctx = sheet.getContext('2d');
for (let i = 0; i < 60; i++) {
    drawFrame(ctx, i);
    flush();                         // ensure the surface picks up new commands
    enc.addCanvasFrame(sheet);
}


// -----------------------------------------------------------------------------
// enc.addViewportFrame()
// -----------------------------------------------------------------------------
//
// Capture the full composited viewport (canvas scene layers + HTML/CSS
// overlay) - same pixel source as screenshot() - and encode it. Use this
// when the app draws part of its UI as DOM elements that addCanvasFrame
// would miss. Viewport size must match encoder size.
//
// It does not wait for the GPU: the frame is rendered and submitted, and
// read back when the next frame is added (or at finish), by which time the
// GPU is done with it, so a recording loop keeps the GPU busy rather than
// idling on each readback. With codec 'av1' the frame is converted to the
// hardware encoder's NV12 on the GPU, before the copy (a third of the bytes,
// and no conversion on the CPU), or with `hdr` to P010: 2560x1440 at render
// scale 2 records at ~96 fps on an RTX 4090. In a recording loop move the clock with
// advanceTime alone: a flush() after it renders the 3D scene a second time.

enc.addViewportFrame();


// -----------------------------------------------------------------------------
// enc.addAudioFramesPCM(float32Array)
// -----------------------------------------------------------------------------
//
// Push interleaved float PCM at the configured sample rate / channel count.
// Length must be a multiple of audioChannels. Samples are buffered and
// encoded into 20 ms Opus packets; any trailing partial chunk is zero-padded
// inside finish(). Throws if the encoder was not configured with audio.
//
// Mono example (1 second of 440 Hz sine at 48 kHz):
//   const sr = 48000;
//   const enc = new VideoEncoder({ path: 'out.webm', width: 256, height: 256,
//                                   audioSampleRate: sr, audioChannels: 1 });
//   const samples = new Float32Array(sr);
//   for (let i = 0; i < sr; i++) samples[i] = 0.2 * Math.sin(2*Math.PI*440*i/sr);
//   enc.addAudioFramesPCM(samples);
//
// Stereo input is interleaved L,R,L,R,..., same shape as Web Audio's
// channel-interleaved buffers.


// -----------------------------------------------------------------------------
// enc.finish() → boolean
// -----------------------------------------------------------------------------
//
// Flush remaining frames out of the encoder and write the file's index.
// Idempotent, subsequent calls return true. The encoder also calls finish()
// when garbage-collected, but the file isn't fully written until you do
// (or the encoder is collected and finalized).

enc.finish();


// -----------------------------------------------------------------------------
// Read-only properties
// -----------------------------------------------------------------------------
//
// enc.width, enc.height, configured frame size
// enc.framesWritten, number of compressed packets muxed so far
// enc.lastError, last encoder / muxer error string (empty if ok)
// enc.codec, 'vp9' or 'av1' ('' for a sound-only file)
// enc.hdr, true for an HDR10 encoder (`hdr`)
// enc.backend, what encodes the video: 'libvpx vp9 (software)', or the
//                 hardware encoder's own account (its API, codec and GPU)


// -----------------------------------------------------------------------------
// Recipe: record a procedural animation in headless
// -----------------------------------------------------------------------------
//
// Combine with advanceTime() to drive a virtual clock and render frame-by-frame.

const fps = 24;
const enc2 = new VideoEncoder({
    path: 'output/anim.webm', width: 320, height: 240, fps,
});
for (let i = 0; i < fps * 4; i++) {
    advanceTime(1000 / fps);
    flush();
    enc2.addCanvasFrame(document.querySelector('#stage'));
}
enc2.finish();


// =============================================================================
// GifEncoder
// =============================================================================
//
// new GifEncoder({ path, width, height, fps?, delayCs?, paletteBits?, loopCount? })
//
//   path, output .gif file path.
//   width, height, frame size in pixels (no even-size requirement; at
//                   most 65535, the GIF format's own limit).
//   fps, frames per second (default 25). Converted internally to
//                   delayCs = round(100 / fps).
//   delayCs, frame delay in centiseconds (1/100 sec). Used if fps
//                   isn't set. Default 4 (≈25 fps).
//   paletteBits, 1..8 (default 8 = 256 colors per frame).
//   loopCount, 0 = loop forever (default), 1 = play once,
//                   N = repeat N times.
//
// Pixels with alpha < 128 become the GIF transparent index; partial alpha
// is treated as opaque. Each frame carries its own quantized local palette.

const gif = new GifEncoder({
    path: 'output/clip.gif',
    width: 64, height: 64,
    fps: 12,
});
for (let i = 0; i < 24; i++) {
    drawSomethingInto(frame);
    gif.addFrameRGBA(frame);
}
gif.finish();

// Per-frame delay override:
gif.setNextFrameDelayCs(50);   // hold the next frame for 0.5 seconds
gif.addCanvasFrame(canvas);

// gif.addViewportFrame() - the composited viewport, same as VideoEncoder's.
// Reach for it whenever the picture is a 3D scene or WebGL: addCanvasFrame
// refuses those canvases (it would capture the auxiliary overlay layer, not
// the render), so this is the only way to record them.
gif.addViewportFrame();

// Same canvas-snapshot path as VideoEncoder, gif and webm encoders are
// interchangeable from the addFrame side.


// =============================================================================
// <video> playback, HTMLMediaElement subset
// =============================================================================
//
// A plain HTML <video> element plays local WebM, Matroska, MP4 and QuickTime
// files through the engine's demux → decode → present pipeline. The decoded
// frame renders into the element's CSS content box each frame; audio routes
// through the shared broaudio engine (the same output AudioContext uses).
//
// A file with NO video track plays too, as sound with no picture. It is an
// ordinary <video> in every other respect - duration, currentTime, play,
// pause, seek and 'ended' all work - but videoWidth and videoHeight are 0 and
// nothing is drawn. The box keeps the spec's 300x150 replaced-element
// fallback, so a playing element does not collapse out of the page; give it a
// size in CSS, or `display: none` it, if you are only after the sound.
// Position then comes from the media clock rather than from frame
// timestamps, so it is continuous instead of snapping to a frame boundary.
//
//   <video id="clip" src="assets/intro.webm"></video>
//
// <audio> and `new Audio(url)` are the same element without a picture. They
// also open files of sound alone (WAV, FLAC, MP3, Ogg), as <video> does, and
// play out of the document. One that is taken out of the document pauses.
//
// Sources: files, resolved like other element URLs (relative to the document
// base; asset mounts like /lib and /system work), file:, blob: and data: URLs, and
// http(s) URLs, which are fetched whole before they open (a stream without an
// end never does), and the URL of a MediaSource, whose pieces the page appends
// itself (docs/media-source-api.js). Without `src`, the first <source> child whose `type` can be
// played. The sound is
// decoded as it plays, whatever the film's length; 5.1 and 7.1 are mixed to
// stereo. canPlayType() answers for this machine: 'probably' when each codec
// named has a decoder here, 'maybe' for a container with none named, ''
// otherwise:
//
//   v.canPlayType('video/webm; codecs="vp9,opus"')              // "probably"
//   v.canPlayType('video/mp4; codecs="avc1.640028,mp4a.40.2"')  // "probably" where H.264 is decoded
//   v.canPlayType('video/mp4')                                  // "maybe"
//
// `v.srcObject = stream` plays a MediaStream instead (docs/media-recorder-api.js):
// a capture, a graph's or a peer connection's (docs/webrtc-api.js), its first
// picture track and all of its sound tracks. duration is Infinity, there is no
// seeking, and it has 'ended' when the last of its tracks has. A paused one shows
// its first picture. null takes it off again, and src has its turn. A
// MediaSource, the handle of a Worker's (docs/media-source-api.js) and a Blob are
// taken too, and play as they would by a URL; currentSrc is '' then.
//
// A src attribute present at parse time loads immediately (metadata + first
// frame are primed synchronously, so videoWidth/duration are readable right
// after layout). Assigning `v.src = url`, or calling v.load() with a src
// attribute set, (re)loads the same way. An http(s) source loads later: wait
// for 'loadedmetadata'; play() before then is remembered. With `autoplay` the
// element starts when it can, sound or not.
//
// Clock behavior (matters for testing): a video that is playing its sound
// follows that sound, and headless advanceTime() renders the sound, so it
// moves with virtual time. A silent or muted one advances on the host wall
// clock, which advanceTime() does not move (use wallSleep). Headless moves
// media once per advanceTime step, before rAF: a frame callback and the line
// after advanceTime() read the same currentTime; a flush() outside
// advanceTime() also advances a playing video. bro.time pause/timescale do
// not affect a playing video.

const v = document.getElementById('clip');

// ---------------------------------------------------------------------------
// Methods
// ---------------------------------------------------------------------------
//
// v.play() → Promise<void>
//   Starts (or resumes) playback from currentTime and starts the audio
//   track alongside it. Fires 'play' when transitioning from paused.
//   The returned promise is already resolved (no autoplay policy to wait
//   on), `await v.play()` and fire-and-forget both work.
//
//   **Sound and picture start together, after a seek as well as at the
//   top.** Audio comes back from a seek in a few milliseconds - every packet
//   is a keyframe - while the picture has to decode forward from the keyframe
//   before the target, so started at the same moment they are not together at
//   all, and on a file that decodes at about the speed it plays the head start
//   is never given back. So the sound waits for the picture and the clock does
//   not move while it waits. What that costs is the wait itself, deep in a
//   long file with an expensive codec; what it buys is that the two are in
//   step from the first frame. A resource with no video track is not held.
//
// v.pause()
//   Freezes the pipeline clock and pauses audio. Fires 'pause' when
//   transitioning from playing.
//
// v.load()
//   Runs the load algorithm on the src attribute: the current resource is
//   dropped first (readyState 0, duration NaN, videoWidth/Height 0, error
//   null, 'emptied' if anything was loaded), then the src is opened. A src
//   that is missing or not a file bro can decode fires 'error' and sets
//   v.error (code 4, MEDIA_ERR_SRC_NOT_SUPPORTED) instead of
//   'loadedmetadata'. Without src it only resets. Assigning v.src runs the
//   same algorithm, so `v.src = url` alone is enough.
//
// v.canPlayType(mimeType) → "probably" | "maybe" | ""
//   As above, and for what broaudio reads of sound alone (WAV, FLAC, MP3, Ogg).

v.play();     // returns an already-resolved Promise, awaiting is optional
v.pause();

// ---------------------------------------------------------------------------
// Time and seeking
// ---------------------------------------------------------------------------
//
// v.currentTime, playback position in seconds. Assigning it seeks and
//                          returns at once, whatever there is to decode:
//                          v.seeking is true, currentTime reads the target,
//                          and the picture there was stays on screen and is
//                          what drawImage draws. 'seeking' comes with the
//                          next frame; 'timeupdate' and 'seeked' with the one
//                          that has the new picture. Assigned again meanwhile,
//                          the seek under way is let land and then the last
//                          one asked for is made: a playhead dragged along
//                          shows pictures all the way. A playing video goes on
//                          from the target, its sound too, when the picture is
//                          there. Before anything is loaded it is where the
//                          media will begin. Headless, a step of advanceTime
//                          waits for the picture, so it is there by its end.
// v.duration, how long the resource is, in seconds; NaN until one
//                          is loaded. The LONGEST track in it, not the video
//                          track's own length - a soundtrack routinely runs
//                          past the last picture, and a short animation over a
//                          longer piece of music is an ordinary file.
// v.paused, v.ended, booleans. Seeking away from the end re-arms
//                          'ended' so it can fire again. `ended` means the
//                          resource is over, which is not the same as the
//                          pictures having run out: a file whose sound
//                          outlives its picture holds the final frame on
//                          screen and goes on playing to the end of the
//                          sound. A resource with no length to reach -
//                          a single picture, which really is no time at all -
//                          reads duration 0 and ended true at position 0,
//                          which is what the spec says about a resource whose
//                          end is its beginning.
// v.buffered, v.seekable, each a TimeRanges ({length, start(i),
//                          end(i)}) covering one run [0, duration]: local
//                          files decode sequentially with no gaps. Of a
//                          MediaSource, `buffered` is what was appended.
// v.played, same shape, [0, currentTime] once playback has
//                          advanced past 0.

v.currentTime = 2.5;
v.addEventListener('seeked', () => console.log(v.currentTime, '/', v.duration), { once: true });

// v.fastSeek(t), the approximate seek: to the keyframe at or before t, one
//                          picture decoded rather than every one from that
//                          keyframe to t. The same events as the setter;
//                          from 'seeked' on, currentTime reads where it
//                          landed. For a jump nobody is
//                          counting frames on (resuming a long file where it
//                          was left), where an exact seek deep in a long-GOP
//                          file decodes the GOP first.

v.fastSeek(2.55);                       // keyframes every second: lands on 2.0

// Seeking shows the frame the instant falls INSIDE - the last picture at or
// before the target - and currentTime goes on reading the value assigned, until
// playing passes it. The picture's own time is a frame callback's `mediaTime`.
// While it plays, and after a step or a fastSeek, currentTime is the picture's.

// ---------------------------------------------------------------------------
// Frame stepping (bro extension)
// ---------------------------------------------------------------------------
//
// v.stepFrame(n), move n decoded pictures forward (positive) or back
//                          (negative). Returns how many steps happened -
//                          short of what you asked at either end of the file,
//                          0 if it could not move at all. Waits for the
//                          picture, and for a seek under way, and fires
//                          'seeking' → 'seeked' → 'timeupdate' before it
//                          returns.
//                          Does not pause: a transport that wants the picture
//                          to stay put should pause first.
// v.frameRate, container-declared frames per second, 0 when it
//                          declares none. An AVERAGE - a variable-frame-rate
//                          phone capture still reports one - so it is for
//                          timecode display and info panels.
//
// The web platform has no frame step, so players emulate one with
// `currentTime += 1 / fps`. That does not work here and does not really work
// anywhere: the frame rate is an average, and the seconds round trip through
// a double misses the frame boundary by nanoseconds, so a backward step lands
// on the frame it started from and the picture never moves. Only the frames'
// own timestamps know where the next picture is, which is why this is an API
// and not something you can compute.

v.stepFrame(1);                         // next picture
v.stepFrame(-1);                        // back to where you were, exactly

// Stepping forward reaches the real last picture, which is not something you
// can take for granted elsewhere: a codec that reorders holds its whole buffer
// back until it is told the stream ended, and a player that never tells it
// silently loses that many frames off the end of every file. bro drains the
// decoder at end of stream, so the last picture lands one frame interval
// before `duration` - the width of its own presentation interval, and no more.

// ---------------------------------------------------------------------------
// Pictures on a canvas, and one by one
// ---------------------------------------------------------------------------
//
// ctx.drawImage(v, ...) and ctx.createPattern(v, ...) take the picture shown
// now, upright as videoWidth and videoHeight say. The video need not be in the
// page: one made with createElement('video') plays, and is drawn, all the same.
//
// v.requestVideoFrameCallback(fn), calls fn(now, metadata) once, in the first
//                          frame that has a new picture, before that frame's
//                          requestAnimationFrame callbacks. metadata:
//                          { mediaTime, width, height, presentedFrames,
//                          presentationTime, expectedDisplayTime,
//                          processingDuration }: the picture's own time in
//                          seconds, and `now` for the two after
//                          presentedFrames, which counts the pictures shown
//                          since the video was loaded: a number left out is a
//                          picture no callback was called for. The last is
//                          the seconds the picture was in the decoder; a
//                          MediaStream's has none.
//                          Ask again from fn for the next. Paused,
//                          only a seek brings one. Returns a number for
// v.cancelVideoFrameCallback(id).
// v.getVideoPlaybackQuality(), how many pictures were shown and dropped, and
//                          whether another size would play smoothly:
//                          docs/media-capabilities-api.js.

const drawEach = (now, m) => {
    ctx.drawImage(v, 0, 0, 640, 360);
    v.requestVideoFrameCallback(drawEach);
};
v.requestVideoFrameCallback(drawEach);

// ---------------------------------------------------------------------------
// Audio: volume / muted / playbackRate
// ---------------------------------------------------------------------------
//
// v.volume, 0..1 gain on the element's audio track (clamped).
//                  Fires 'volumechange' when the value actually moves.
// v.muted, live mute. Fires 'volumechange' on change. Initialized
//                  from the `muted` content attribute at load time.
// v.defaultMuted, reflects the `muted` attribute itself.
// v.playbackRate, playback speed (> 0; invalid values reset to 1). Drives
//                  both the video clock and the audio playback rate (audio
//                  pitch-shifts, no time-stretch). Fires 'ratechange'.
// v.defaultPlaybackRate, stored/reflected only; not applied automatically.

v.volume = 0.5;
v.muted = true;
v.playbackRate = 2.0;

// ---------------------------------------------------------------------------
// Metadata and state
// ---------------------------------------------------------------------------
//
// v.videoWidth, v.videoHeight, intrinsic size as the picture is SHOWN
//                               (300×150 defaults before metadata, like the
//                               spec's replaced-element fallback). A source
//                               that says it was recorded a quarter turn over
//                               reports these swapped: a 1920×1080 file tagged
//                               90 is 1080×1920 here, and lays out portrait.
// v.videoRotation, 0 | 90 | 180 | 270. How far the picture is turned
//                               CLOCKWISE to be shown. Read-only: it is a
//                               fact about the file, and the element has
//                               already applied it. Rotation is a transform
//                               on the quad the frame is drawn as, never a
//                               pass over the pixels, so it costs nothing per
//                               frame. 0 for anything that does not say -
//                               which is every source until a backend reports
//                               one, so nothing that worked before moves.
//                               (WebM carries it in the Video Projection
//                               element's pose roll; only quarter turns are
//                               honoured, since a size can be swapped or not
//                               and there is no third answer.)
// v.frameRate, nominal fps, or 0 - see Frame stepping above.
// v.currentSrc, resolved URL of the loaded resource ("" before load).
// v.readyState, 0 HAVE_NOTHING (no pipeline), 1 HAVE_METADATA,
//                    4 HAVE_ENOUGH_DATA (frame decoded + tracks ready).
//                    The intermediate 2/3 states are never reported.
// v.networkState, 0 NETWORK_EMPTY (no src), 1 NETWORK_IDLE (loaded),
//                    3 NETWORK_NO_SOURCE (src set but open failed).
//                    2 (NETWORK_LOADING) never occurs, loads are synchronous.
// v.error, null, or { code, message, MEDIA_ERR_* } after a load that
//                    could not open its source (code 4,
//                    MEDIA_ERR_SRC_NOT_SUPPORTED: missing file, or not
//                    something bro decodes). Cleared by the next load. While
//                    set, play() rejects with NotSupportedError.
//
// Attribute-reflected flags:
// v.autoplay, reflects the attribute only; the engine does NOT auto-start
//              playback. Call v.play() explicitly (e.g. on 'canplaythrough').
// v.controls, reflects the attribute, with which the element has a bar at its
//              bottom: play, the time, a slider, the sound, and for a <video>
//              the subtitles (a menu of its 'subtitles' and 'captions' tracks)
//              and full screen. Over a video that plays it goes 3 s after the
//              pointer last moved; subtitles are drawn above it. A press on
//              the picture plays and pauses. Focused, by a press or Tab, the
//              element takes Space, the arrows (5 s, a tenth of the volume)
//              and Escape. A listener of the page that calls
//              preventDefault() keeps the press or key from the controls. An
//              <audio> is the bar alone, 300 by 54 unless CSS says otherwise.
// v.loop, reflects the `loop` attribute; ASSIGN IT FROM SCRIPT
//              (v.loop = true) to actually arm pipeline looping, the setter
//              is what forwards the flag to the pipeline, so a markup-only
//              `loop` attribute does not loop by itself. While looping, the
//              stream rewinds and resumes at the end instead of firing
//              'ended' (spec behavior).
// v.preload, reflected, default "metadata"; informational (local files
//              are opened fully at load).

// ---------------------------------------------------------------------------
// Media events
// ---------------------------------------------------------------------------
//
// Non-bubbling, trusted events on the element (addEventListener or on* via
// attributes is up to the app; there are no onplay-style IDL properties):
//
//   emptied, a load dropped the resource that was loaded before it.
//   error, a load could not open its source; see v.error.
//   loadedmetadata, after a successful load; dimensions/duration readable.
//   durationchange, alongside loadedmetadata (and if duration changes on
//                     reload).
//   loadeddata, canplay, canplaythrough, one after another once the first
//                     picture is decoded.
//   play / pause, state transitions from play()/pause().
//   seeking, seeked, a seek was asked for / its picture is there.
//   timeupdate, while playing, throttled to ~250 ms of media time;
//                     also once after each seek.
//   waiting/playing, decoder stall at the edge of decoded data / recovery.
//   ended, the resource is over: the pictures have run out AND
//                     the clock has reached `duration` (not while v.loop is
//                     set). Both halves are needed - the last picture's
//                     timestamp falls one presentation interval short of
//                     `duration` by construction, so the clock is what says
//                     the file is finished, and it is the clock that keeps
//                     moving under a soundtrack that outlives the picture.
//   volumechange, volume or muted actually changed.
//   ratechange, playbackRate actually changed.
//
// Delivery: events are pumped on the main thread once per frame in windowed
// mode; in headless they flow during flush() / advanceTime() / wallSleep()
// (any script-driven drain), never in the middle of unrelated JS.

v.addEventListener('canplaythrough', () => v.play());
v.addEventListener('ended', () => console.log('done'));

// ---------------------------------------------------------------------------
// Recipe: play a clip and verify frames advance (headless)
// ---------------------------------------------------------------------------

const stage = document.getElementById('root');
stage.innerHTML = '<video id="v" src="clip.webm" style="width:320px"></video>';
flush();
const vid = document.getElementById('v');
assert(vid.readyState >= 1, 'metadata loaded');
vid.muted = true;
vid.play();
wallSleep(300);          // wall clock, video time ignores advanceTime()
flush();                 // pump media events + present the current frame
assert(vid.currentTime > 0, 'playback advanced');
vid.pause();

// ---------------------------------------------------------------------------
// bro.media - the waveform, the filmstrip, and a music file's tags
// ---------------------------------------------------------------------------
//
// A timeline has to show what is INSIDE a file, not just play it. Neither the
// samples nor the frames exist anywhere the DOM can reach - they only appear
// inside a decoder, and only if someone decodes the whole file - so the engine
// hands them over in the shape a timeline draws from.
//
// Both calls go through the same media backend registry <video> plays through,
// so a host that registered its own backend (see docs/embedding.md) gets them
// for every format it can open. `bro.media.available` is false in a build
// without video.
//
// Both are SYNCHRONOUS decodes. bro.media is installed in worker realms for
// exactly this reason: run them in a Worker and post the arrays back, or the UI
// sits frozen for as long as the decode takes.
//
// Both take `from`/`to` in seconds and read only that span, defaulting to the
// whole file. Ask for the part you are SHOWING. A two-hour recording read from
// the start to fill a lane you are looking one minute of is the whole recording
// decoded to draw a hundredth of it - and if the file is over the network, the
// whole recording pulled down the link as well. `to: 0` means the end, so
// `{ from: t }` is a tail. A span that clamps to nothing is null, not the
// whole file.

// bro.media.peaks(path, { buckets = 2048, from = 0, to = 0 })
//   → { sampleRate, channels, duration,
//       from, to,              seconds: the span the buckets COVER, after
//                              clamping - 0 and duration for a whole-file read,
//                              so the drawing arithmetic has no special case.
//       buckets,
//       min, max, rms }        Float32Array each, one entry per bucket,
//                              spread evenly across [from, to), all in [-1, 1].
//                              min/max are the envelope a waveform is drawn
//                              from; rms is loudness, for a filled body.
//   → null if the file has no audio track this build can decode, or the window
//     is empty.
//
//   Formats: anything a media backend opens (built in: WebM, MP4, M4A), plus
//   other audio-only files - WAV, FLAC, MP3, Ogg Vorbis and Ogg Opus - decoded
//   through broaudio's streaming decoders a chunk at a time (never the whole
//   file in memory), seeking to `from`. Same shape and window rules for both;
//   for an audio-only file `sampleRate` is the file's own rate (48000 for
//   Opus) and `duration` comes from the container (MP3 without a Xing header:
//   from a frame-header scan, so it includes the encoder delay).
//
//   Cost: one audio decode of the span. ~350 ms for five minutes of AAC.

const song = bro.media.peaks('music/track.flac', { buckets: 1200 });

const peaks = bro.media.peaks('clip.mp4', { buckets: 3000 });
if (peaks) {
    for (let x = 0; x < width; x++) {
        const b = Math.floor((x / width) * peaks.buckets);
        ctx.fillRect(x, mid - peaks.max[b] * mid, 1, (peaks.max[b] - peaks.min[b]) * mid);
    }
}

// A minute of a long one, at a resolution the whole file could not afford:
// 6000 buckets over 60 s is 10 ms each, and it costs a minute of decoding.
const near = bro.media.peaks('vod.m3u8', { buckets: 6000, from: 3600, to: 3660 });

// bro.media.canDecode(type)
//   → '' | 'maybe' | 'probably', as HTMLMediaElement.canPlayType answers:
//   whether bro's audio decoders (decodeAudioData, createClipFromFile,
//   createStreamFromFile, bro.media.peaks) read a file of `type` on THIS
//   machine. `type` is a MIME type, with or without codecs=
//   ('audio/mp4; codecs="mp4a.40.2"'), or a file extension ('.m4a', 'flac').
//   wav, mp3, flac and Ogg Vorbis are 'probably' everywhere; Opus where the
//   build has libopus; M4A/M4B (AAC: LC, HE, HE v2) everywhere. A bare
//   'audio/mp4' is 'maybe' (MP4 holds more than AAC). Works in workers.
//
//   const exts = ['mp3', 'flac', 'ogg', 'opus', 'wav', 'm4a', 'm4b']
//       .filter((e) => bro.media.canDecode(e) !== '');

// bro.media.tags(path)
//   → { title, artist, album, albumArtist,   strings, '' when absent; several
//                                            artists joined with ", "
//       track, trackTotal, disc, discTotal,  numbers, 0 when absent ("3/12")
//       year, genre,                         year from any date ("2021-05-03");
//                                            ID3v1 genre numbers as names
//       duration,                            seconds, 0 when the file does not say
//       sampleRate, channels,
//       bitrate,                             average bits per second of the audio
//       codec,                               'mp3' 'flac' 'vorbis' 'opus' 'pcm'
//                                            'float' 'aac' 'alac' ...
//       container,                           'mp3' 'flac' 'ogg' 'wav' 'mp4'
//                                            'webm' 'matroska'
//       picture }                            { mime, bytes: Uint8Array } - the
//                                            front cover, else the first
//                                            picture - or null
//   → null when the file cannot be opened or is not one of the formats below.
//
//   A music file's tags and length WITHOUT decoding it, and without reading
//   all of it: the headers, the tag blocks, and for a length the last Ogg page
//   or an MP3 frame header or two (a VBR MP3 with no Xing/VBRI header is the
//   exception: its frame headers are walked, a few bytes each). The format is
//   found from the bytes, not the extension. Native (broaudio's tag reader),
//   synchronous, and callable from a Worker - a library scan should run it
//   there.
//
//   Container   Tags                                       Length
//   MP3         ID3v2.2/2.3/2.4 (unsynchronisation,         Xing/Info or VBRI;
//               extended headers, Latin-1/UTF-16/UTF-8),    else the bit rate
//               ID3v1 filling what v2 left empty            (CBR); else a walk
//   FLAC        VORBIS_COMMENT + PICTURE (an ID3v2 tag in   STREAMINFO
//               front is read past)
//   Ogg         Vorbis / Opus comments, incl. a base64      last granule (Opus
//               METADATA_BLOCK_PICTURE                      pre-skip trimmed)
//   WAV         LIST/INFO, an "id3 " chunk                  data size / byte rate
//   MP4 / M4A   moov/udta/meta/ilst: ©nam ©ART ©alb aART    edit list, else mdhd
//               trkn disk ©day ©gen gnre covr
//   WebM /      Tags/SimpleTag (flat as ffmpeg writes        Segment Info Duration
//   Matroska    them, or levelled track 30 / album 50),      x TimecodeScale
//               an image attachment ("cover.*" first)
//
//   For WebM / Matroska (.webm .weba .mkv .mka) codec, sampleRate and channels
//   are the first audio track's: a video with no audio track has its duration
//   and an empty codec. bitrate is the audio track's BPS statistic where the
//   muxer wrote one (mkvmerge does), else 0. Only the top level up to the first
//   Cluster is read, and the SeekHead is followed to what lies past the
//   Clusters (Tags and Attachments often sit at the end), so a multi-GB video
//   answers in a few reads. A live recording (MediaRecorder: unknown sizes, no
//   Duration) has duration 0, and tags written after its first Cluster are not
//   found.
//
//   It is not a media backend call: a host's registered backends do not add formats here.

// In a library scan's worker:
self.onmessage = (e) => {
    const t = bro.media.tags(e.data.path);
    if (!t) return self.postMessage({ path: e.data.path, unreadable: true });
    const cover = t.picture ? t.picture.bytes : null;      // JPEG/PNG bytes: decode with createImageBitmap(new Blob([cover]))
    self.postMessage({ path: e.data.path, title: t.title || null, artist: t.artist, track: t.track,
                       seconds: t.duration, cover }, cover ? [cover.buffer] : []);
};

// bro.media.thumbnails(path, { count = 24, height = 72, from = 0, to = 0 })
//   → { width, height, count,  width is per thumbnail, from the DISPLAYED aspect
//       rotation,              0/90/180/270: the turn already APPLIED below
//       times,                 seconds, one per thumbnail: when it is FROM
//       data }                 Uint8ClampedArray, RGBA - ONE image, `count`
//                              thumbnails side by side, (width*count) x height.
//                              One image because that is one putImageData and
//                              one texture upload instead of `count` of each.
//   → null if the file has no video track this build can decode.
//
//   `count` may come back short if the file runs out of frames.
//
//   Spread across [from, to) rather than across the file when a window is
//   given. A windowed grab needs the file to declare a duration to clamp
//   against and is null when it does not - the whole-file case still spreads
//   the strip over the longest track it can find.
//
//   Grabs are seeked, then decoded forward toward the requested time within a
//   budget that scales with frame size - a 720p file lands close to the time
//   asked for, a 4K one settles for the keyframe rather than making the caller
//   wait. `times` reports what was actually grabbed, which is why it exists.
//
//   **Thumbnails come out the right way up.** A phone records landscape frames
//   and writes the correction into the container, so `width` follows the
//   displayed aspect - a sideways 1920x1080 clip gives PORTRAIT tiles - and the
//   pixels are turned to match. This is the one place bro rotates pixels rather
//   than the quad it draws them on: <video> has a quad to turn and a strip is a
//   baked image with nothing downstream of it. `rotation` reports what was
//   applied, so a caller can tell a phone clip from an upright one without
//   opening the file again; it is never work left for the caller to do.

const strip = bro.media.thumbnails('clip.mp4', { count: 32, height: 96 });
const img = new ImageData(strip.data, strip.width * strip.count, strip.height);
createImageBitmap(img).then((bmp) => {
    for (let i = 0; i < strip.count; i++)
        ctx.drawImage(bmp, i * strip.width, 0, strip.width, strip.height,
                      i * slotWidth, 0, slotWidth, laneHeight);
});
