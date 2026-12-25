#pragma once

#include "video/media_source.h"
#include "video/page_stream_parser.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace bro::video {

struct MediaBackend;

/// A stretch of a stream that is there, `end` excluded.
struct StreamRange {
    TimeNs start = 0, end = 0;
};

/// Which of a stream's tracks an element is to play, by their ids.
struct StreamChoice {
    std::vector<uint32_t> sounds;   // heard together; empty for silence
    uint32_t picture = 0;           // 0 for none
};

/// How a page's buffer takes what is appended (W3C Media Source Extensions).
struct AppendRules {
    bool sequence = false;      // one after another, whatever times it says
    TimeNs offset = 0;          // timestampOffset
    TimeNs from = 0;            // the append window
    TimeNs until = INT64_MAX;
    TimeNs place = -1;          // where a sequence's next group goes; negative: not said
};

/// What a page puts together from pieces for a media element: the frames of
/// its buffers, by the time they are shown (docs/media-source-api.js). The
/// page's thread changes it, and players read it on theirs, each through a
/// source of its own (openPageStream).
class PageStream {
public:
    /// `url`: what the page names it by.
    static std::shared_ptr<PageStream> create(std::string url);
    /// By a URL, until that is revoked and while no element has the stream, or by its key.
    static std::shared_ptr<PageStream> find(const std::string& name);
    static void revoke(const std::string& url);
    /// Another URL for it.
    static void name(const std::shared_ptr<PageStream>& stream, const std::string& url);

    ~PageStream();

    /// What the "mse" media backend opens.
    const std::string& key() const { return key_; }

    // ── The page's side ──────────────────────────────────────────────────
    /// 0 for a type that is not read.
    int addBuffer(const std::string& type);
    void removeBuffer(int id);
    bool changeType(int id, const std::string& type);
    /// Keeps a copy of the bytes for append(), false when there is no room for them.
    bool offer(int id, const uint8_t* data, size_t size);
    /// Reads what was offered. False, with a reason, when it is damaged.
    bool append(int id, std::string& why);
    /// Whether what was appended ends within a segment.
    bool midway(int id) const;
    /// Forgets a segment that is half there, and what was offered.
    void resetParser(int id);
    void remove(int id, TimeNs from, TimeNs until);
    AppendRules rules(int id) const;
    void setRules(int id, const AppendRules& rules);
    /// Whether that buffer has had its tracks.
    bool described(int id) const;
    std::vector<StreamRange> buffered(int id) const;

    /// In seconds: NaN before the first tracks, infinite for one with no end.
    double duration() const;
    void setDuration(double seconds);
    /// The end of the last frame of any buffer.
    TimeNs highestEnd() const;
    /// When the last of them begins.
    TimeNs latestStart() const;
    void end();
    void reopen();
    /// A MediaError code (2 network, 3 decode) the element is to fail with.
    void failWith(int code);
    /// Where a stream with no end may be sought to beside what is there; an empty one for none.
    void setLiveRange(StreamRange range);
    StreamRange liveRange() const;
    /// How often an element took it, and looked at it since.
    int attachments() const;
    int looks() const;
    /// The element was told of the failure.
    bool failureTold() const;
    /// Seconds there are from where the element is on; infinite when no more is to come.
    double ahead() const;
    /// Of one buffer. A track's id is its own in the whole stream.
    std::vector<TrackInfo> tracks(int id) const;
    /// Which tracks the element is to play.
    void choose(StreamChoice choice);

    // ── The element's side ───────────────────────────────────────────────
    /// It begins empty for each element that takes it.
    void attach(bool on);
    bool attached() const;
    /// Every buffer has had its tracks.
    bool described() const;
    std::vector<TrackInfo> tracks() const;
    /// As choose() had it; nothing until then.
    std::optional<StreamChoice> chosen() const;
    /// `at`, or what begins shortly after it, is there in every buffer, and
    /// `ahead` beyond it; or no more is to come.
    bool holds(TimeNs at, TimeNs ahead) const;
    std::vector<StreamRange> buffered() const;
    bool ended() const;
    /// The element asks once a frame, before anything else.
    int failure() const;
    /// How often it was ended and went on after all.
    int reopened() const;
    /// Where the element is: what is long past it may be dropped.
    void playedTo(TimeNs at);

private:
    friend class PageSource;

    struct Frame {
        MediaPacket packet;
        uint64_t before = 0;   // the frame decoded just before it; 0 for a key
        uint64_t group = 0;    // the key frame it is made from
    };
    using Key = std::pair<TimeNs, uint64_t>;   // when it is decoded, and its number
    using Frames = std::map<Key, Frame>;
    struct Track {
        std::shared_ptr<const TrackInfo> info;
        uint32_t from = 0;             // its number in the container
        Frames frames;
        std::vector<StreamRange> ranges;
        bool rangesKnown = false;
        TimeNs longest = 0;            // of its frames
        TimeNs reordered = 0;          // the most any is shown away from when it is decoded
        // Of the group being appended.
        bool running = false, needsKey = true;
        TimeNs lastDecoded = 0, lastLasted = 0, highest = 0;
        uint64_t lastFrame = 0, group = 0;
    };
    struct Buffer {
        std::unique_ptr<SegmentParser> parser;
        AppendRules rules;
        std::vector<Track> tracks;
        std::vector<uint8_t> offered;
        TimeNs groupEnd = 0;
        size_t bytes = 0;
        bool described = false;
    };
    class Taker;

    PageStream();

    Buffer* bufferOf(int id);
    const Buffer* bufferOf(int id) const;
    bool takeTracks(Buffer& b, const std::vector<TrackInfo>& infos, TimeNs length, std::string& why);
    void takePacket(Buffer& b, MediaPacket&& packet);
    /// Everything shown from `from` on and before `until`, and what is made from it.
    void drop(Buffer& b, Track& t, TimeNs from, TimeNs until, uint64_t but);
    Frames::iterator erase(Buffer& b, Track& t, Frames::iterator it);
    void makeRoom(Buffer& b, size_t coming);
    const std::vector<StreamRange>& rangesOf(Track& t) const;
    std::vector<StreamRange> rangesOf(const Buffer& b) const;
    std::vector<StreamRange> allRanges() const;
    TimeNs highestLocked() const;

    mutable std::mutex mutex_;
    std::string key_;
    mutable std::map<int, Buffer> buffers_;   // (ranges are worked out when asked for)
    int nextBuffer_ = 1;
    uint32_t nextTrack_ = 1;
    uint64_t nextFrame_ = 1;
    double duration_;
    TimeNs played_ = 0;
    StreamRange live_;
    std::optional<StreamChoice> chosen_;
    int failure_ = 0, reopened_ = 0, attachments_ = 0;
    mutable int looks_ = 0;
    mutable bool failureTold_ = false;
    bool ended_ = false, attached_ = false;
};

/// The media backend that plays them.
MediaBackend pageStreamBackend();

} // namespace bro::video
