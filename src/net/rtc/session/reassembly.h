#pragma once
// Puts the fragments of incoming messages together and gives the messages out
// in the order their streams promise.
//
// Fragments are kept in runs without a hole; a run that has a first and a last
// fragment is a message. What holds a fragment back is counted with an overhead
// for each, so that a peer sending single bytes cannot take more memory than
// one sending full packets.

#include "net/rtc/session/wire.h"

#include <cstdint>
#include <deque>
#include <map>
#include <span>
#include <unordered_map>
#include <vector>

namespace bro::net::rtc::sctp {

struct Message {
    uint16_t stream = 0;
    uint32_t ppid = 0;
    Buffer data;
};

struct Fragment {
    uint16_t stream = 0;
    bool unordered = false;
    bool first = false;
    bool last = false;
    uint32_t mid = 0;    // the stream sequence number without interleaving
    uint64_t index = 0;  // the FSN with interleaving, the unwrapped TSN without
    uint32_t ppid = 0;
    ByteSpan payload;
};

class Reassembly {
public:
    static constexpr size_t kOverhead = 64;

    enum class Result {
        Ok,
        Invalid,   // the same fragment twice, under different numbers
        TooLarge,  // longer than a message may be
    };

    Reassembly(bool interleaved, size_t maxMessage) : interleaved_(interleaved), maxMessage_(maxMessage) {}

    Result add(const Fragment& fragment);

    /// The sender gave up on the messages of a stream up to `mid`.
    void skip(uint16_t stream, uint32_t mid, bool unordered);
    /// Without interleaving, unordered messages are given up by TSN.
    void skipUnorderedTo(uint64_t tsn);
    /// Streams begin again at message 0; none given means all of them.
    void reset(std::span<const uint16_t> streams);

    size_t buffered() const { return buffered_; }
    std::vector<Message> take();

private:
    struct Piece {
        Buffer data;
        uint32_t ppid = 0;
        bool first = false;
        bool last = false;
    };
    struct Run {
        std::deque<Piece> pieces;
        size_t bytes = 0;
        size_t cost() const { return bytes + pieces.size() * kOverhead; }
    };
    struct Runs {
        std::map<uint64_t, Run> all;  // by the index of the first piece
        size_t cost() const;
    };
    struct Waiting {
        Runs runs;
        bool complete = false;
        Message message;
        size_t cost() const { return complete ? message.data.size() + kOverhead : runs.cost(); }
    };
    struct Stream {
        uint64_t next = 0;  // the ordered message to give out next
        std::map<uint64_t, Waiting> ordered;
        Runs unordered;                     // without interleaving
        std::map<uint32_t, Runs> unorderedByMid;  // with it
    };

    Result join(Runs& runs, const Fragment& fragment, bool& complete, Message& message);
    void giveOut(Stream& stream);
    void drop(Stream& stream);

    bool interleaved_;
    size_t maxMessage_;
    size_t buffered_ = 0;
    std::unordered_map<uint16_t, Stream> streams_;
    std::vector<Message> ready_;
};

}  // namespace bro::net::rtc::sctp
