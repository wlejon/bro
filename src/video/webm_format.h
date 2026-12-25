#pragma once

// Matroska and WebM as bytes: the elements, and what those that describe a
// file and its blocks say. Reading a file is webm_demuxer.h, writing one
// webm_writer.h.

#include "video/media_source.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace bro::video {

namespace mkv {

constexpr uint32_t kHeader = 0x1A45DFA3, kDocType = 0x4282;
constexpr uint32_t kVoid = 0xEC, kCrc = 0xBF;
constexpr uint32_t kSegment = 0x18538067;
constexpr uint32_t kSeekHead = 0x114D9B74, kSeek = 0x4DBB, kSeekId = 0x53AB, kSeekPosition = 0x53AC;
constexpr uint32_t kInfo = 0x1549A966, kTimeScale = 0x2AD7B1, kDuration = 0x4489, kTitle = 0x7BA9, kMuxer = 0x4D80, kWriter = 0x5741;
constexpr uint32_t kTracks = 0x1654AE6B, kTrack = 0xAE, kTrackNumber = 0xD7, kTrackUid = 0x73C5, kTrackType = 0x83;
constexpr uint32_t kLacing = 0x9C, kDefaultDuration = 0x23E383, kCodecId = 0x86, kCodecPrivate = 0x63A2;
constexpr uint32_t kCodecDelay = 0x56AA, kSeekPreRoll = 0x56BB, kLanguage = 0x22B59C, kLanguageTag = 0x22B59D;
constexpr uint32_t kEncodings = 0x6D80, kEncoding = 0x6240, kEncodingScope = 0x5032, kEncodingType = 0x5033;
constexpr uint32_t kCompression = 0x5034, kCompressionKind = 0x4254, kCompressionBytes = 0x4255;
constexpr uint32_t kVideo = 0xE0, kWidth = 0xB0, kHeight = 0xBA, kAlphaMode = 0x53C0;
constexpr uint32_t kColour = 0x55B0, kMatrix = 0x55B1, kBits = 0x55B2, kSubsamplingX = 0x55B3, kSubsamplingY = 0x55B4;
constexpr uint32_t kRange = 0x55B9, kTransfer = 0x55BA, kPrimaries = 0x55BB, kMaxCll = 0x55BC, kMaxFall = 0x55BD;
constexpr uint32_t kMastering = 0x55D0, kRedX = 0x55D1, kLuminanceMax = 0x55D9, kLuminanceMin = 0x55DA;
constexpr uint32_t kProjection = 0x7670, kProjectionType = 0x7671, kPoseYaw = 0x7673, kPosePitch = 0x7674, kPoseRoll = 0x7675;
constexpr uint32_t kAudio = 0xE1, kRate = 0xB5, kOutputRate = 0x78B5, kChannels = 0x9F, kBitDepth = 0x6264;
constexpr uint32_t kCluster = 0x1F43B675, kClusterTime = 0xE7, kSimpleBlock = 0xA3, kGroup = 0xA0, kBlock = 0xA1;
constexpr uint32_t kBlockDuration = 0x9B, kReference = 0xFB, kDiscard = 0x75A2;
constexpr uint32_t kAdditions = 0x75A1, kMore = 0xA6, kAddId = 0xEE, kAdditional = 0xA5;
constexpr uint32_t kCues = 0x1C53BB6B, kCuePoint = 0xBB, kCueTime = 0xB3, kCuePositions = 0xB7, kCueTrack = 0xF7, kCueCluster = 0xF1;
constexpr uint32_t kChapters = 0x1043A770, kEdition = 0x45B9, kAtom = 0xB6, kChapterStart = 0x91, kChapterEnd = 0x92;
constexpr uint32_t kChapterDisplay = 0x80, kChapterText = 0x85;
constexpr uint32_t kTags = 0x1254C367, kTag = 0x7373, kTargets = 0x63C0, kTagTrack = 0x63C5;
constexpr uint32_t kSimpleTag = 0x67C8, kTagName = 0x45A3, kTagString = 0x4487;

/// Whether that element is a child of the segment, which ends a cluster of no known size.
bool besideClusters(uint32_t id);

/// An element's id and size.
struct Head {
    uint32_t id = 0;
    uint32_t length = 0;     // of id and size, in bytes
    uint64_t size = 0;       // of what follows
    bool unknown = false;    // a size that is not known: a stream's
};
enum class HeadRead { Ok, Short, Bad };   // Short: the bytes end within it
constexpr size_t kMostHead = 12;
HeadRead readHead(const uint8_t* p, size_t n, Head& out);

/// The bytes of an element. Past their end everything reads as nothing.
class Element {
public:
    Element() = default;
    Element(const uint8_t* p, size_t n) : p_(p), end_(p + n) {}
    explicit Element(const std::vector<uint8_t>& v) : Element(v.data(), v.size()) {}

    size_t left() const { return static_cast<size_t>(end_ - p_); }
    const uint8_t* data() const { return p_; }
    std::vector<uint8_t> bytes() const { return {p_, end_}; }

    /// The next child. A size past the end is cut to it.
    bool next(uint32_t& id, Element& body);
    void skip(size_t n) { p_ += n < left() ? n : left(); }

    uint64_t number() const;     // an unsigned integer
    int64_t signedNumber() const;
    double real() const;
    std::string text() const;

private:
    const uint8_t* p_ = nullptr;
    const uint8_t* end_ = nullptr;
};

} // namespace mkv

struct WebmTrack {
    TrackInfo info;
    TimeNs frameDuration = 0;        // 0: not said
    TimeNs preRoll = 0;              // sound to be decoded before a seek's target
    TimeNs delay = 0;   // what the codec puts before the sound: taken off every block's time
    std::vector<uint8_t> stripped;   // the start of every frame, left out of it
};

/// What a file says before its blocks.
struct WebmHeader {
    uint64_t scale = 1'000'000;      // ns in a tick
    TimeNs duration = 0;             // 0: not said
    std::vector<WebmTrack> tracks;
    MediaRemarks remarks;
    std::string trouble;             // what of it is not played, and why

    const WebmTrack* track(uint64_t number) const;
    /// Ticks as ns; false for a time that is none.
    bool time(int64_t ticks, TimeNs& out) const;
};

void readWebmInfo(mkv::Element info, WebmHeader& into);
void readWebmTracks(mkv::Element tracks, WebmHeader& into);
void readWebmChapters(mkv::Element chapters, WebmHeader& into);
void readWebmTags(mkv::Element tags, WebmHeader& into);

/// The packets of a SimpleBlock (`group` false) or a BlockGroup in a cluster
/// that begins at `clusterTicks`, put after what `out` has. False when it is damaged.
bool readWebmBlock(mkv::Element body, bool group, int64_t clusterTicks, const WebmHeader& header, std::deque<MediaPacket>& out);

/// How long an Opus packet sounds.
TimeNs opusDuration(const uint8_t* data, size_t size);

} // namespace bro::video
