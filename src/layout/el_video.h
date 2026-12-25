#pragma once

#include "dom/replaced_control.h"
#include "layout/box.h"
#include "render/renderer.h"

#include <future>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::dom { class Element; }
namespace bro::video { class VideoPipeline; class MediaSource; class AudioReader; class PageStream; struct MediaBackend; struct Picture; }
namespace broaudio { class BusOutput; class Engine; struct MediaElementOutput; }
namespace bro::util { struct MediaFile; }

namespace bro::layout {

class LiveSound;
class CueOverlay;
class MediaControls;

// Replaced-element controller for <video>. Owns a VideoPipeline and
// renders its current decoded frame into the element's content box on
// each draw. Attribute handling (src, autoplay, loop, muted, controls)
// is triggered by the JS binding via load(), play(), pause(), seek().
class ElVideo : public dom::ReplacedControl {
public:
    explicit ElVideo(render::Renderer* renderer);
    ~ElVideo() override;

    dom::ControlKind kind() const override { return dom::ControlKind::Video; }
    void intrinsicSize(float& w, float& h, float /*maxWidth*/) override {
        getContentSize(w, h);
    }
    void onSrcAttributeChanged(const std::string& val) override { load(val); }

    /// `objectFit` is the CSS object-fit keyword: "fill" (default, stretch),
    /// "contain", "cover", "none" or "scale-down".
    void draw(render::Renderer* renderer,
              dom::Element* elem,
              const htmlayout::layout::LayoutBox& box,
              float offsetX, float offsetY,
              const std::string& objectFit = "fill");

    void setElement(dom::Element* el) { elem_ = el; }
    dom::Element* element() const { return elem_; }



    // Set once by the engine so decoded audio can be routed through the
    // shared broaudio graph. Null in contexts without an audio engine.
    void setAudioEngine(broaudio::Engine* eng) { audioEngine_ = eng; }

    // The element's source: its `src`, else the first <source> child of a
    // type that can be played. "" when it has none.
    static std::string sourceOf(const dom::Element* el);

    // The media element load algorithm: drop the current resource (queueing
    // `emptied` when there was one), then open `path`: a file, or a blob:,
    // data: or http(s) URL. A URL of the network is fetched on a thread, and
    // opened by the pumpEvents that finds it there; the rest is open when this
    // returns. On success `loadedmetadata` follows, and an element with
    // `autoplay` starts; on failure error() becomes MEDIA_ERR_SRC_NOT_SUPPORTED
    // and `error` is queued.
    bool load(const std::string& path);
    /// The source srcObject gave it (a MediaSource, the handle of a worker's, a
    /// Blob), by the blob: URL it goes by here. It wins over `src` and its
    /// <source> children until "" takes it away.
    void setGiven(std::string url);
    const std::string& given() const { return given_; }
    /// `loadstart` of the last load is still to be told.
    bool isBeginning() const { return pendingLoadStart_; }
    /// A source is being fetched, or put together: play() is remembered until it is here.
    bool isFetching() const { return fetch_.valid() || (stream_ && !pipeline_ && !errorCode_); }
    /// Events are due, or a source is: the element is kept until they were told.
    bool hasPendingEvents() const {
        return isFetching() || opening_.valid() || seeking_ || pendingLoadStart_ || pendingLoadedMetadata_ || pendingCanPlayThrough_ || pendingEmptied_ || pendingError_;
    }

    /// Whether the element was in the document when it was last looked at: one
    /// taken out of it stops (Engine::pumpVideoEvents), one never in it plays.
    bool inDocument = false;

    /// The subtitles shown over the picture (cue_paint.h), or null: the
    /// script side makes them (js/cue_display.js), DrawTraversal draws them.
    std::shared_ptr<CueOverlay> cues;
    /// What an element with the `controls` attribute has over its picture, as
    /// js/media_controls.js says it; null without.
    std::shared_ptr<MediaControls> controls;
    /// A text track that is wanted is still loading: `canplaythrough`, and
    /// the start of an element with `autoplay`, wait for it.
    bool tracksLoading = false;

    /// What a Web Audio graph makes of the sound (createMediaElementSource).
    const std::shared_ptr<broaudio::MediaElementOutput>& graphOutput();

    /// An output of the element's own (setSinkId), or null for the page's. In
    /// a Web Audio graph it is heard where the graph is.
    void setOutput(std::shared_ptr<broaudio::BusOutput> output);

    // The reset half of load(): back to HAVE_NOTHING / NETWORK_EMPTY with no
    // resource, no error, the 300x150 fallback size. Queues `emptied` if
    // there was anything to empty.
    void unload();

    // HTMLMediaElement.error: 0 when there is none, else the MediaError code
    // (4 = MEDIA_ERR_SRC_NOT_SUPPORTED, the only one a local file produces).
    int errorCode() const { return errorCode_; }
    const std::string& errorMessage() const { return errorMessage_; }

    void play();
    void pause();
    bool isPlaying() const;

    // ── Seeking (el_video_seek.cpp) ────────────────────────────────────────
    //
    /// A page's own seek. Waits for nothing: the picture shown stays until the
    /// one at `seconds` is there, and `seeking`, then `timeupdate` and `seeked`
    /// come from pumpEvents. `near` lands on the keyframe at or before it, one
    /// picture decoded instead of a GOP (fastSeek). With nothing loaded yet it
    /// is where the media will begin.
    void seek(double seconds, bool near = false);
    /// From seek() until `seeked` is told.
    bool isSeeking() const { return seeking_ || pastEnd(); }
    /// The picture sought is still to come: the element wants looking at.
    bool isLanding() const { return seekAt_.at >= 0.0; }

    /// Move `frames` pictures forward (positive) or back (negative), landing
    /// on real decoded frames rather than on a computed time. Returns how many
    /// steps actually happened — short of what was asked at either end of the
    /// file. Leaves play state alone; a caller wanting the picture to stay put
    /// should pause first.
    int stepFrame(int frames);

    /// Where it is: while it plays, the time of the picture shown; after a
    /// seek, where it was sent.
    double currentTime() const;
    /// The time of the picture shown, by the file.
    double pictureTime() const;
    double duration() const;

    /// Container-declared frames per second, 0 when unknown. For timecode,
    /// not for stepping — see stepFrame().
    double frameRate() const;
    bool isReady() const;   // have a decoded frame and tracks
    bool isEnded() const;   // pipeline has drained and decoded last frame
    /// The resource has sound to play.
    bool hasSound() const;
    /// There is a resource: an open source, or a live one.
    bool hasPipeline() const { return pipeline_ || live_ || streamTold_; }
    /// It is a stream a page puts together (MediaSource), whether or not anything is known of it.
    bool hasStream() const { return stream_ != nullptr; }

    // ── Its tracks (el_video_tracks.cpp) ───────────────────────────────────
    struct Track {
        uint32_t id = 0;
        bool picture = false;
        bool first = false;     // the one of its kind that plays unless told otherwise
        std::string language;   // as the file writes it
    };
    /// Those of an open file, or of the buffers of a page's own stream.
    std::vector<Track> tracks() const;
    /// Play these, by their ids, until another resource is loaded: every one of
    /// `sounds` together, and the picture, 0 for none.
    void chooseTracks(std::vector<uint32_t> sounds, uint32_t picture);

    // ── A MediaStream (srcObject; el_video_live.cpp) ───────────────────────
    //
    // The script side gives what its tracks give: pictures, a sound for each
    // audio track, and the time played. It wins over `src` until it ends.
    struct Live {
        bool known = false;     // it has had a track
        bool video = false;     // it has pictures
        bool playing = false;
        bool over = false;      // no track is left
        double time = 0.0;      // seconds played
        std::shared_ptr<const bro::video::Picture> picture;
        std::vector<std::shared_ptr<LiveSound>> sounds;
        std::vector<uint8_t> rgba;   // of `picture`, once asked for
        uint64_t shown = 0;          // pictures so far
    };
    Live* live() { return live_.get(); }
    void beginLive();
    void endLive();
    /// Another picture; the element becomes its size.
    void showLive(std::shared_ptr<const bro::video::Picture> picture);
    /// None of its pictures is to be shown, until another is.
    void hideLive();
    /// The live picture to draw, the same image while it is shown. Null for none.
    gfx::ImageRef liveImage();
    /// The picture shown, as an image over the decoder's own planes: one, for
    /// the element's box and every canvas it is drawn on. As decoded: a turned
    /// one (videoRotation) is still to be turned. Null for none.
    gfx::ImageRef picture();

    // Resolved URL of the currently-loaded resource. Empty when no resource
    // has been selected. Matches HTMLMediaElement.currentSrc.
    const std::string& currentSrc() const { return currentSrc_; }

    // Media element state (not backed by pipeline — tracked here so IDL
    // getters/setters are coherent and media events can fire when they change).
    double volume() const { return volume_; }
    void setVolume(double v);
    bool muted() const { return muted_; }
    void setMuted(bool m);
    double playbackRate() const { return playbackRate_; }
    void setPlaybackRate(double r);
    double defaultPlaybackRate() const { return defaultPlaybackRate_; }
    void setDefaultPlaybackRate(double r) { defaultPlaybackRate_ = r; }
    bool loopEnabled() const { return loop_; }
    void setLoopEnabled(bool l) { loop_ = l; }

    void getContentSize(float& w, float& h);

    // The size the picture is *presented* at, which is the decoded frame size
    // swapped when the source says it was recorded a quarter turn over. That
    // is the number a page lays out against, so it is the number reported.
    //
    // Zero once a source with no video track has been loaded — "there is no
    // picture" is what a script reads these for. The element's *box* keeps the
    // 300x150 replaced-element fallback (see getContentSize), because a box of
    // zero would collapse a playing element out of the page.
    int videoWidth() const { return hasPipeline() && hasPicture_ ? intrinsicWidth_ : 0; }
    int videoHeight() const { return hasPipeline() && hasPicture_ ? intrinsicHeight_ : 0; }

    /// How far the picture is turned clockwise to be shown, in degrees:
    /// 0, 90, 180 or 270. Read-only — it comes from the container.
    int videoRotation() const { return rotation_; }

    bro::video::VideoPipeline* pipeline() const { return pipeline_.get(); }

    /// The resource's pictures so far: those shown, and those there was no time for.
    std::pair<uint64_t, uint64_t> pictureCounts() const;
    /// Seconds the picture shown was in the decoder; negative when that is not known.
    double pictureTook() const;

    /// Current decoded frame RGBA pixels and dimensions (or nullptr if unavailable).
    const uint8_t* currentFrameRgba(int* outW, int* outH);

    // Dispatch any pending HTMLMediaElement events on the element's
    // listeners. MUST be called on the main thread (Engine::pumpVideoEvents).
    //
    // `advanceClock` false leaves a sound-only element's position where it is
    // (a picture's is only ever moved by draw() or advancePipeline()): the
    // headless step's own pumps after the one that moved media to the step's
    // instant, so every read inside the step sees that instant.
    void pumpEvents(bool advanceClock = true);

    // Pull the pipeline up to its clock without drawing anything.
    //
    // Normally draw() does this, because the frame it decodes is the frame it
    // is about to present. Headless has no raster thread and only renders when
    // a script asks for a screenshot, so without this a playing <video> sits
    // at 0:00 through any amount of flush() — the clock runs but nothing ever
    // consumes it. Safe there precisely because nothing else is touching the
    // pipeline concurrently; the windowed engine must NOT call it. A seek under
    // way is waited for, so that a step of the virtual clock has its picture.
    void advancePipeline();

    // The first picture, once the worker has made it: it can take longer than
    // the open waits. True when it was taken now.
    bool takeFirstPicture();

    /// `buffered` and `seekable`, in seconds.
    std::vector<std::pair<double, double>> bufferedRanges() const;
    std::vector<std::pair<double, double>> seekableRanges() const;

private:
    // ── A page's own stream (MediaSource; el_video_stream.cpp) ─────────────
    std::shared_ptr<bro::video::PageStream> stream_;
    bool streamTold_ = false;     // its tracks are known, and loadedmetadata was fired
    bool held_ = false;           // it plays, but what comes next is not there yet
    double startAt_ = 0.0;        // where it is to start, once there is something
    int streamReopened_ = 0;
    bool beginStream(const std::string& url);
    void endStream();
    double streamDuration() const;
    bool pumpStream();
    /// The page has made its stream end before the position: the next pumpStream seeks to that end.
    bool pastEnd() const;
    std::string given_;

    std::string openPath_;                              // what the pipeline was opened from
    std::optional<std::vector<uint32_t>> wantSounds_;   // as chosen; else the first there is
    std::optional<uint32_t> wantPicture_;
    std::vector<uint32_t> soundTracks_;                 // those audioReader_ was opened for
    uint32_t pictureTrack_ = 0;                         // the one the pipeline was
    // Tracks chosen later are opened on a thread; what played goes on until they are there.
    struct Opening;
    std::shared_ptr<Opening> opened_;
    std::future<void> opening_;
    void openWanted();
    void landTracks();
    void abandonOpening();
    void showPicture();
    bool pictureOff() const { return wantPicture_ && *wantPicture_ == 0; }

    struct Seek {
        double at = -1.0;   // seconds; negative for none
        bool near = false;
    };
    Seek seekAt_;                // posted, and still to land
    Seek next_;                  // asked for since, posted when that one has
    // Where the last seek was sent, which its picture may have begun a little
    // before: the position until playing has passed it. Negative for none.
    double rest_ = -1.0;
    bool seeking_ = false;       // a page's seek, until `seeked` is told
    bool seekUntold_ = false;    // `seeking` is still to be told of it
    void seekTo(double seconds, bool near = false);
    void postSeek(Seek to);
    /// Has it landed, starts the sound there, or the next. True for a next.
    bool land();

    std::unique_ptr<Live> live_;
    void drawLive(render::Renderer* renderer, float x, float y, float w, float h, const std::string& objectFit);
    void pumpLive();

    render::Renderer* renderer_;
    dom::Element* elem_ = nullptr;
    // Out-of-line ~ElVideo() in el_video.cpp keeps VideoPipeline and
    // AudioReader incomplete in this header without raw new/delete.
    std::unique_ptr<bro::video::VideoPipeline> pipeline_;

    // The planes draw() last handed the renderer, and the id they went under:
    // a picture keeps its id for as long as it is the one shown.
    std::shared_ptr<const void> drawnFrame_;
    gfx::ImageRef drawnPicture_;
    // What picture() made, and of which planes.
    std::shared_ptr<const std::vector<uint8_t>> planes_;
    gfx::ImageRef planesPicture_;
    void invalidateCachedFrame();

    int intrinsicWidth_ = 300;
    int intrinsicHeight_ = 150;
    int rotation_ = 0;
    // Whether the loaded source has a video track. True with nothing loaded
    // (videoWidth/Height read 0 then anyway, since there is no pipeline).
    bool hasPicture_ = true;

    // Event-lifecycle bookkeeping.
    bool pendingLoadStart_ = false;
    bool pendingLoadedMetadata_ = false;
    bool pendingPlaying_ = false;
    bool playWhenHere_ = false;   // play() was called while the source was being fetched
    bool openFile(const std::string& path);
    bool failLoad(const std::string& why);
    void abandonFetch();   // it ends on its own thread: waiting for the network would stop the page
    std::shared_ptr<util::MediaFile> file_;
    std::future<std::shared_ptr<util::MediaFile>> fetch_;
    std::shared_ptr<broaudio::MediaElementOutput> graph_;
    float graphGain_ = 1.0f, graphPan_ = 0.0f;   // as last applied
    int graphBus_ = 0;
    std::shared_ptr<broaudio::BusOutput> output_;
    bool pendingCanPlayThrough_ = false;
    bool pendingEmptied_ = false;
    bool pendingError_ = false;
    int errorCode_ = 0;
    std::string errorMessage_;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    bool endedFired_ = false;
    bool waiting_ = false;
    double lastTimeUpdateSec_ = -1.0;
    std::string currentSrc_;

    // The sound, from a second demuxer: VideoPipeline's source is filtered down
    // to the video track, and interleaving two consumers on one demuxer would
    // need a packet queue between them. The reader decodes a little ahead into a
    // live broaudio stream, topped up from pumpEvents() as it drains, so a long
    // film costs what a short one does. Null and -1 when there is no sound.
    broaudio::Engine* audioEngine_ = nullptr;
    std::unique_ptr<bro::video::AudioReader> audioReader_;
    int audioStreamId_ = -1;
    // Position a seek-while-paused owes the audio ring, applied on the next
    // play(). Negative when there is nothing outstanding.
    double audioSeekPending_ = -1.0;
    // Where the sound is waiting for the picture to reach, in seconds, or
    // negative when it is not waiting. See `armAudio`.
    double audioGateAt_ = -1.0;

    // A source opened by whichever media backend takes the path; null when
    // none does. What `load` opens on a thread while the pipeline opens.
    struct OpenedSource {
        std::unique_ptr<bro::video::MediaSource> source;
        std::shared_ptr<const bro::video::MediaBackend> backend;
    };
    static OpenedSource openSource(const std::string& resolvedPath);
    /// The tracks of these ids as one sound, each from a source of its own, the
    /// first from `first` if that is one. With no ids it is the first track that
    /// can be decoded, whose id is put there. Null when none can. For any thread.
    static std::unique_ptr<bro::video::AudioReader> openSounds(const std::string& resolvedPath, std::vector<uint32_t>& ids,
                                                               OpenedSource first, uint32_t rate);
    void openStreamingAudio(const std::string& resolvedPath, OpenedSource opened);
    bool createAudioRing();
    void closeStreamingAudio();
    void pumpStreamingAudio();
    void restartStreamingAudio(double fromSeconds);

    /// Start the sound at `fromSeconds`, or hold it until the picture is there.
    void armAudio(double fromSeconds);
    /// Let it go if the picture has arrived. Called once a frame, and from the
    /// two places that could make it true at once.
    void openAudioGate();
    /// Nothing is waiting any more — the element is paused, muted, closed or
    /// seeking again.
    void dropAudioGate() { audioGateAt_ = -1.0; }

    /// Shared tail of a seek and stepFrame(): put the sound back where the
    /// picture now is, or note that it owes us a move once playback resumes.
    void reanchorAudio(double seconds, bool deferAudio);

    void stopAudioPlayback();
    void applyAudioVolume();
    void updateClockSelection();

    // HTMLMediaElement IDL state. volume/muted gate audio playback; others
    // are currently informational (playbackRate plumbing into the pipeline
    // clock is deferred until it's exercised by an app).
    double volume_ = 1.0;
    bool muted_ = false;
    double playbackRate_ = 1.0;
    double defaultPlaybackRate_ = 1.0;
    bool loop_ = false;
    double lastDurationSec_ = -1.0;
};

} // namespace bro::layout
