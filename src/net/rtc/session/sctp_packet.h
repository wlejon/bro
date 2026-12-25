#pragma once
// SCTP packets as bytes: the common header with its CRC32c, the chunks and
// parameters within, and the few chunk bodies that have a shape of their own.
// Everything read is checked against the bytes that are there; spans point
// into the packet.

#include "net/rtc/session/wire.h"

#include <cstdint>
#include <vector>

namespace bro::net::rtc::sctp {

enum ChunkType : uint8_t {
    kData = 0,
    kInit = 1,
    kInitAck = 2,
    kSack = 3,
    kHeartbeat = 4,
    kHeartbeatAck = 5,
    kAbort = 6,
    kShutdown = 7,
    kShutdownAck = 8,
    kError = 9,
    kCookieEcho = 10,
    kCookieAck = 11,
    kShutdownComplete = 14,
    kIData = 64,
    kReconfig = 130,
    kForwardTsn = 192,
    kIForwardTsn = 194,
};

enum ParamType : uint16_t {
    kParamHeartbeatInfo = 1,
    kParamIpv4 = 5,
    kParamIpv6 = 6,
    kParamStateCookie = 7,
    kParamUnrecognized = 8,
    kParamCookiePreservative = 9,
    kParamAddressTypes = 12,
    kParamResetOutgoing = 13,
    kParamResetIncoming = 14,
    kParamResetTsn = 15,
    kParamReconfigResponse = 16,
    kParamAddOutgoing = 17,
    kParamAddIncoming = 18,
    kParamSupportedExtensions = 0x8008,
    kParamForwardTsn = 0xC000,
};

enum CauseCode : uint16_t {
    kCauseOutOfResource = 4,
    kCauseUnrecognizedChunk = 6,
    kCauseUserAbort = 12,
    kCauseProtocolViolation = 13,
};

inline constexpr uint8_t kFlagLast = 1;       // E
inline constexpr uint8_t kFlagFirst = 2;      // B
inline constexpr uint8_t kFlagUnordered = 4;  // U
inline constexpr uint8_t kFlagAckNow = 8;     // I
inline constexpr uint8_t kFlagTagReflected = 1;  // T, on ABORT and SHUTDOWN COMPLETE

inline constexpr size_t kHeaderSize = 12;
inline constexpr size_t kDataHeader = 16;
inline constexpr size_t kIDataHeader = 20;

struct Header {
    uint16_t sourcePort = 0;
    uint16_t destinationPort = 0;
    uint32_t tag = 0;
};

uint32_t crc32c(ByteSpan bytes);

/// False when the packet is too short or its checksum is wrong.
bool readHeader(ByteSpan packet, Header& out);
/// Leaves room for the checksum, which finishPacket puts in.
void writeHeader(ByteWriter& w, const Header& h);
Buffer finishPacket(ByteWriter& w);

struct Chunk {
    uint8_t type = 0;
    uint8_t flags = 0;
    ByteSpan body;
    ByteSpan whole;
};

/// Goes through the chunks of a packet and stops at the end, or at the first
/// one whose length makes no sense.
class ChunkReader {
public:
    explicit ChunkReader(ByteSpan chunks) : rest_(chunks) {}
    bool next(Chunk& out);
    bool atEnd() const { return rest_.empty(); }

private:
    ByteSpan rest_;
};

struct Param {
    uint16_t type = 0;
    ByteSpan value;
    ByteSpan whole;
};

class ParamReader {
public:
    explicit ParamReader(ByteSpan params) : rest_(params) {}
    bool next(Param& out);
    bool bad() const { return bad_; }

private:
    ByteSpan rest_;
    bool bad_ = false;
};

/// A chunk or parameter is begun, filled in, and ended, which writes its length.
size_t beginChunk(ByteWriter& w, uint8_t type, uint8_t flags = 0);
size_t beginParam(ByteWriter& w, uint16_t type);
void endBlock(ByteWriter& w, size_t start);  // chunks: length, then padding
void endParam(ByteWriter& w, size_t start);  // the padding is left to whatever follows

/// INIT and INIT ACK.
struct Init {
    uint32_t tag = 0;
    uint32_t window = 0;
    uint16_t outStreams = 0;
    uint16_t inStreams = 0;
    uint32_t firstTsn = 0;
    bool forwardTsn = false;
    bool reconfig = false;
    bool interleaving = false;
    Buffer cookie;
    Buffer unrecognized;  // parameters the sender wants to be told of, each padded
};
bool parseInit(ByteSpan body, Init& out);
void writeInit(ByteWriter& w, uint8_t type, const Init& init);

/// DATA and I-DATA. `mid` is the stream sequence number in the first.
struct Data {
    uint32_t tsn = 0;
    uint16_t stream = 0;
    uint32_t mid = 0;
    uint32_t fsn = 0;
    uint32_t ppid = 0;
    uint8_t flags = 0;
    ByteSpan payload;
};
bool parseData(const Chunk& chunk, Data& out);
void writeData(ByteWriter& w, bool interleaved, const Data& data);

struct Sack {
    struct Gap {
        uint16_t first = 0;
        uint16_t last = 0;
    };
    uint32_t cumulative = 0;
    uint32_t window = 0;
    std::vector<Gap> gaps;
    std::vector<uint32_t> duplicates;
};
bool parseSack(ByteSpan body, Sack& out);
void writeSack(ByteWriter& w, const Sack& sack);

/// FORWARD TSN and I-FORWARD-TSN.
struct Forward {
    struct Skipped {
        uint16_t stream = 0;
        bool unordered = false;
        uint32_t mid = 0;
    };
    uint32_t cumulative = 0;
    std::vector<Skipped> skipped;
};
bool parseForward(const Chunk& chunk, Forward& out);
void writeForward(ByteWriter& w, bool interleaved, const Forward& forward);

/// The number nearest to `reference` that is `value` in its low 32 bits.
inline uint64_t unwrap(uint32_t value, uint64_t reference) {
    const auto step = static_cast<int32_t>(value - static_cast<uint32_t>(reference));
    return reference + static_cast<uint64_t>(static_cast<int64_t>(step));
}

}  // namespace bro::net::rtc::sctp
