#pragma once
// Between the network and a video decoder: packets in, in any order and with
// some missing; whole pictures out, each at its time and none before those it
// needs.
//
// How long a picture waits follows the network, as sound does: as long as 97
// of 100 need to be whole, repeats and repairs included. A picture nothing
// else needs is let go when it is late. One that others need is waited for,
// and after a while a key frame is asked for.

#include "net/rtc/media/dependency_descriptor.h"
#include "net/rtc/media/video_descriptor.h"
#include "net/rtc/transport/rtp.h"

#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace bro::net::rtc {

struct WholePicture {
    ByteBuffer bytes;  // of all its layers
    uint32_t timestamp = 0;
    bool key = false;
    std::optional<int64_t> number;  // its own, if it says
    uint8_t temporal = 0;
    bool layered = false;           // which one it needs is not simply the one before
};

struct FrameBufferStats {
    uint64_t received = 0;   // whole pictures
    uint64_t given = 0;
    uint64_t dropped = 0;    // never given
    uint64_t keys = 0;
    double waited = 0;       // seconds, of all that were given
    Micros target = 0;       // the wait it wants now
    uint64_t freezes = 0;
    double frozen = 0;       // seconds
};

class FrameBuffer {
public:
    explicit FrameBuffer(VideoPayload kind) : kind_(kind) {}

    void insert(const RtpPacket& packet, Micros now);
    /// The next picture whose time has come; ask until there is none.
    std::optional<WholePicture> next(Micros now);
    /// Whether the peer is to be asked for a key frame now. True every so
    /// often until one is there.
    bool wantsKeyFrame(Micros now);
    /// The decoder lost its way: nothing until a key frame.
    void lost();
    Micros wake() const;  // the largest number for never

    /// Pictures are given this much later than the network asks for.
    void waitLonger(Micros extra) { extra_ = extra; }
    /// When the newest picture would be given without that. Nullopt before there is one.
    std::optional<Micros> dueOf(uint32_t timestamp) const;
    std::optional<uint32_t> newest() const;
    const FrameBufferStats& stats() const { return stats_; }

private:
    struct Part {
        bool start = false, perhaps = false, marker = false;   // `perhaps`: VideoDescriptor's
        ByteBuffer payload;
    };
    struct Picture {
        std::map<int64_t, Part> parts;      // by sequence number
        std::optional<int64_t> number;      // the picture's own
        std::optional<int64_t> base;        // of temporal layer 0
        uint8_t temporal = 0;
        bool layered = false, sync = false, key = false;
        std::vector<uint8_t> back;
        std::vector<int64_t> frames, needs;  // by the dependency descriptor: its layers, and the frames they need
        bool whole = false;
        Micros firstAt = 0, wholeAt = 0;
        size_t bytes = 0;
    };
    struct Given {  // of the last pictures the decoder had
        int64_t timestamp;
        std::optional<int64_t> number, base;
        uint8_t temporal;
        int64_t lastSequence;
        std::vector<int64_t> frames{};
    };
    using Pictures = std::map<int64_t, Picture>;  // by timestamp

    bool isWhole(const Picture& p) const;
    bool endsBefore(int64_t sequence) const;
    void look(int64_t timestamp, Picture& p, Micros now);
    void describe(const RtpPacket& packet, VideoDescriptor& d, Picture& p);
    bool ready(const Picture& p) const;
    void measure(int64_t timestamp, Micros now);
    Micros due(int64_t timestamp) const;
    WholePicture take(Pictures::iterator it, Micros now);
    void drop(Pictures::iterator end);

    VideoPayload kind_;
    wire::Unwrapper<uint16_t> sequences_;
    wire::Unwrapper<uint32_t> timestamps_;
    std::optional<int64_t> numberSeen_, baseSeen_, frameSeen_;
    DependencyReader dependencies_;
    Pictures pictures_;
    std::set<int64_t> empty_;  // sequence numbers without a picture in them
    std::vector<Given> given_;
    bool needKey_ = true, heard_ = false;
    bool stuck_ = false;  // for so long that a key frame is asked for; what is missing may still come first
    Micros askAt_ = 0, stuckSince_ = 0;
    Micros extra_ = 0;

    // The network
    static constexpr size_t kBins = 120;
    std::array<float, kBins> lateness_{};
    Micros least_ = 0, leastWas_ = 0, windowStart_ = 0;
    bool measured_ = false;
    Micros target_ = 10'000;

    Micros givenAt_ = 0;
    double usual_ = 0;  // µs from one picture to the next
    FrameBufferStats stats_;
};

}  // namespace bro::net::rtc
