#pragma once
// Packets that make up for lost ones without anybody asking: FlexFEC for
// pictures (draft-ietf-payload-flexible-fec-scheme-03, the form browsers
// speak), and sound that carries the sound before it (RED, RFC 2198).

#include "net/link.h"
#include "net/rtc/transport/rtp.h"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <vector>

namespace bro::net::rtc {

/// How many repair packets go with how many of a picture.
struct FecPlan {
    double share = 0;   // repair packets for each packet; 0 for none
    int pictures = 1;   // protected together, where one alone has few packets
};
/// `lost` of 1. Where asking again is quick there is less need of it, and
/// `burst` packets that are lost in a row need as many that make up for them.
FecPlan planFec(double lost, double burst, Micros rtt);

/// Takes the packets of one source as they go out, gives the payloads of the
/// repair packets.
class FecMaker {
public:
    static constexpr size_t kMostTogether = 48;

    void add(ByteBuffer packet);
    /// The last packet of a picture went by: what there is to send now.
    std::vector<ByteBuffer> pictureEnds(const FecPlan& plan);

private:
    void make();

    std::vector<ByteBuffer> packets_, ready_;
    FecPlan plan_;
    int pictures_ = 0;
};

/// The packet with extension `id` made nothing of: the number for the whole
/// transport is another one when the packet is sent again, and repair packets
/// are made and used without it.
ByteBuffer withoutNumber(ByteView packet, uint8_t id);

/// One repair payload over `packets`, which follow `base` at the places of the
/// bits set in `mask` (bit 0 is `base` itself).
ByteBuffer makeRepair(const std::vector<const ByteBuffer*>& packets, uint32_t ssrc, uint16_t base, uint64_t mask);

/// The receiving end, of one source.
class FecUser {
public:
    /// `ssrc` is the source that is protected.
    explicit FecUser(uint32_t ssrc) : ssrc_(ssrc) {}

    /// A packet of that source, however it came.
    void packet(ByteView packet, uint16_t sequence);
    void repair(ByteView payload);
    /// Those that were lost and are whole again.
    std::vector<ByteBuffer> recovered();

    uint64_t repairs() const { return repairs_; }
    uint64_t unused() const { return unused_; }  // repair packets nothing had need of

private:
    struct Repair {
        std::vector<int64_t> of;
        ByteBuffer payload;   // from the header on
        size_t body = 0;      // where the XOR begins
        int64_t last = 0;
    };
    uint32_t ssrc_;
    wire::Unwrapper<uint16_t> sequences_;
    std::map<int64_t, ByteBuffer> packets_;
    std::deque<Repair> waiting_;
    uint64_t repairs_ = 0, unused_ = 0;
};

// --- Sound ---

struct RedBlock {
    uint8_t payloadType = 0;
    uint32_t before = 0;  // how much earlier its timestamp is
    ByteView data;
};
/// `blocks` from the oldest to the one of the packet itself. A block that is
/// too long or too old for the format is left out.
ByteBuffer writeRed(const std::vector<RedBlock>& blocks);
std::optional<std::vector<RedBlock>> readRed(ByteView payload);

}  // namespace bro::net::rtc
