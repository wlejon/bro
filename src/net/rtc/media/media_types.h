#pragma once
// What passes between the network's half of a call (CallMedia) and those who
// encode, decode and play: frames, packets, advice, and rows of getStats().

#include "net/link.h"
#include "net/rtc/session/sdp.h"
#include "net/rtc/transport/rtp.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace bro::net::rtc {

/// One entry of getStats().
struct StatRow {
    using Value = std::variant<double, bool, std::string, std::monostate>;  // the last is null
    std::string type, id;
    std::vector<std::pair<std::string, Value>> values;
    void add(std::string name, double v) { values.emplace_back(std::move(name), v); }
    void addText(std::string name, std::string v) { values.emplace_back(std::move(name), std::move(v)); }
    void addFlag(std::string name, bool v) { values.emplace_back(std::move(name), v); }
    void addNull(std::string name) { values.emplace_back(std::move(name), std::monostate{}); }
};

/// What takes the packets of one receiver, on the network's thread. They come
/// as the codec's own, whatever they were wrapped in, and each one once.
class MediaSink {
public:
    /// `timestamp` would be played at `at` if it waited for the network alone.
    struct Timing {
        uint32_t timestamp = 0;
        Micros at = 0;
    };

    virtual ~MediaSink() = default;
    virtual void packet(const RtpCodec& codec, const RtpPacket& packet, Micros now) = 0;
    virtual void tick(Micros now) = 0;
    virtual Micros wake() const = 0;
    /// Whether to ask the sender for a whole picture now.
    virtual bool wantsKeyFrame(Micros) { return false; }
    virtual void stats(StatRow&) const {}
    /// The 'media-playout' row, whose id is the caller's; none while nothing plays it.
    virtual std::optional<StatRow> playout() const { return std::nullopt; }
    /// Sound and pictures of one source are played together by these two.
    virtual std::optional<Timing> timing() const { return std::nullopt; }
    virtual void waitLonger(Micros) {}
};

/// Where a frame stands among the layers of its stream.
struct FrameLayers {
    uint8_t temporal = 0, temporalCount = 1;
    uint8_t spatial = 0, spatialCount = 1;
    bool sync = false;          // needs nothing of its own temporal layer
    bool onLower = false;       // needs the same picture's layer below
    bool last = true;           // no layer of the same picture follows
    std::array<uint16_t, 5> widths{}, heights{};  // of the spatial layers, with a key frame
};

struct EncodedFrame {
    std::string codec;  // "opus", "VP8", "VP9", "H264", and what came as "AV1"
    ByteBuffer bytes;
    int64_t timestampUs = 0;
    bool key = false;
    uint8_t encoding = 0;  // which of the simulcast encodings
    FrameLayers layers;
    bool through = false;  // it has been through a FrameTap
    // The picture's numbers (PictureNumbers), which CallMedia gives it.
    uint16_t picture = 0;
    uint8_t base = 0;
};

class FrameTap;  // frame_tap.h

inline constexpr size_t kMostEncodings = 4;

/// One of RTCRtpSendParameters.encodings.
struct EncodingSettings {
    std::string rid;
    bool active = true;
    int mostKbps = 0;  // 0: by its size
    double scaleDown = 1;
    double mostFps = 0;  // 0: all
    double priority = 1;
    int temporalLayers = 1, spatialLayers = 1;
};

/// Between one sender's encoder and the network. For any thread.
class SendAdvice {
public:
    std::atomic<bool> ready{false};        // connected, and the other end wants it
    std::atomic<uint32_t> keyFrames{0};    // a bit for each encoding; taken with exchange()
    std::array<std::atomic<int>, kMostEncodings> kbps{};  // of each encoding; 0: none of it now
    std::atomic<bool> behind{false};       // more waits to go out than should: no new picture yet
    std::atomic<int> lossPercent{0};       // what the other end misses
    std::atomic<bool> dtx{false};          // it takes silence as nothing
    // From the encoder, for the statistics and for sharing out.
    std::array<std::atomic<int>, kMostEncodings> widths{}, heights{};
    std::atomic<uint64_t> encodeUs{0};
    std::atomic<int> limitedBy{0};  // 0 nothing, 1 the bandwidth, 2 the processor

    void setEncodings(std::vector<EncodingSettings> e) {
        if (e.size() > kMostEncodings) e.resize(kMostEncodings);
        const std::lock_guard<std::mutex> lock(mutex_);
        encodings_ = std::move(e);
    }
    /// At least one.
    std::vector<EncodingSettings> encodings() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return encodings_.empty() ? std::vector<EncodingSettings>(1) : encodings_;
    }
    /// What the frames go through before they are sent, null for nothing.
    void setTap(std::shared_ptr<FrameTap> tap) {
        const std::lock_guard<std::mutex> lock(mutex_);
        tap_.swap(tap);
    }
    std::shared_ptr<FrameTap> tap() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return tap_;
    }

private:
    mutable std::mutex mutex_;  // of settings alone, which change by hand
    std::vector<EncodingSettings> encodings_;
    std::shared_ptr<FrameTap> tap_;
};

/// The ids the header extensions were given; 0 for none.
struct ExtensionIds {
    uint8_t mid = 0, rid = 0, repairedRid = 0, transportSequence = 0, dependency = 0;
};
/// Ids by the URIs of a description.
ExtensionIds extensionIdsOf(const std::vector<HeaderExtension>& extensions);

inline constexpr char kMidUri[] = "urn:ietf:params:rtp-hdrext:sdes:mid";
inline constexpr char kRidUri[] = "urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id";
inline constexpr char kRepairedRidUri[] = "urn:ietf:params:rtp-hdrext:sdes:repaired-rtp-stream-id";
inline constexpr char kDependencyUri[] =
    "https://aomediacodec.github.io/av1-rtp-spec/#dependency-descriptor-rtp-header-extension";
inline constexpr char kTransportSequenceUri[] ="http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01";

/// One transceiver as the link should have it now.
struct LinkMedia {
    uint32_t transceiver = 0;
    std::string mid;
    MediaKind kind = MediaKind::Audio;
    Direction direction = Direction::Inactive;
    std::vector<RtpCodec> sendCodecs, receiveCodecs;
    ExtensionIds extensions;
    uint32_t ssrc = 0, rtxSsrc = 0, fecSsrc = 0;
    std::vector<std::string> sendRids;  // more than one for simulcast
    std::vector<SsrcInfo> remoteSsrcs;
    std::vector<SsrcGroup> remoteSsrcGroups;
    std::string cname;
    std::shared_ptr<MediaSink> sink;
    std::shared_ptr<SendAdvice> advice;
};

/// Codecs that only accompany another one.
bool isHelperCodec(const RtpCodec& codec);
/// The first that is none of those, or null.
const RtpCodec* mainCodec(const std::vector<RtpCodec>& codecs);
/// The one that repeats payload type `of`, or null.
const RtpCodec* repeatingCodec(const std::vector<RtpCodec>& codecs, uint8_t of);
const RtpCodec* codecNamed(const std::vector<RtpCodec>& codecs, std::string_view name);
const RtpCodec* codecOfType(const std::vector<RtpCodec>& codecs, uint8_t payloadType);

}  // namespace bro::net::rtc
