#pragma once
// One end of a connection, once both have its keys: messages in, encrypted
// datagrams out, and back again at the other end.
//
// It has no socket, no thread and no clock. The owner says what time it is,
// hands it the datagrams that arrive, and asks for the ones to send; so a test
// can run a connection over a network it makes up (tests/test_net_link.cpp).
//
// Each channel is on its own: a lost packet holds up only the channels that
// had something in it. Reliable messages arrive whole and in order within a
// channel. Unreliable ones arrive whole or not at all, and never twice.
//
// What goes first: retransmissions, then unreliable messages, then reliable
// ones, a turn for each channel. A `nodelay` unreliable message goes ahead of
// everything and does not wait for the pacer, so a voice keeps its latency
// beside a file transfer; it is dropped when the network is full.
//
// The sending rate follows the bandwidth and round trip it measures (as BBR
// does) instead of filling the network's buffers until one overflows.

#include "net/crypto.h"

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <vector>

namespace bro::net {

using Micros = int64_t;  // of a clock that only goes forward

inline constexpr int kNetLaneCount = 8;           // channels
inline constexpr size_t kMaxDatagram = 1200;      // fits every path without fragments
inline constexpr size_t kMaxReliable = 16u << 20;  // bytes in one message
inline constexpr size_t kMaxUnreliable = 1u << 20;
inline constexpr int kReasonTimeout = 4001;        // nothing heard; other reasons are the app's
inline constexpr int kReasonProtocol = 4002;       // the peer broke the protocol
inline constexpr int kReasonFull = 4003;           // the host takes no more

// The first byte of a datagram.
enum class PacketType : uint8_t { Hello = 1, Retry = 2, Accept = 3, Refuse = 4, Data = 5 };

struct SendOptions {
    bool reliable = true;
    int channel = 0;       // below kNetLaneCount
    bool nodelay = false;  // send now, do not wait a moment for more to share the packet
};

struct LinkMessage {
    int channel = 0;
    std::vector<uint8_t> data;
};

struct LinkStats {
    float pingMs = 0;
    float jitterMs = 0;
    float packetLoss = 0;  // 0..1, of what this end sent lately
    float bytesPerSecSent = 0;
    float bytesPerSecRecv = 0;
};

/// Which packet numbers have arrived (or stream bytes been acknowledged), as
/// ranges [from, to).
class RangeSet {
public:
    void add(uint64_t from, uint64_t to);
    bool contains(uint64_t from, uint64_t to) const;
    void dropBelow(uint64_t limit);
    const std::map<uint64_t, uint64_t>& ranges() const { return ranges_; }

private:
    std::map<uint64_t, uint64_t> ranges_;
};

/// The rate and amount a connection may have on the way.
class Congestion {
public:
    explicit Congestion(Micros rtt);

    struct Sent {  // kept with each packet
        uint64_t delivered = 0;
        Micros deliveredAt = 0;
        Micros firstSentAt = 0;
        bool appLimited = false;
        bool quiet = false;  // sent slower than the path can carry
    };
    Sent onSend(size_t bytes, size_t inFlight, Micros now);
    void onAcked(size_t bytes, Micros sentAt, const Sent& sent, Micros now);
    void onLost(size_t bytes, const Sent& sent);
    /// After a batch of the two above. `rtt` is 0 when there was no sample.
    void update(Micros rtt, size_t inFlight, Micros now);
    void onNothingToSend(size_t inFlight) { appLimitedUntil_ = delivered_ + inFlight + 1; }
    /// Nothing gets through any more: start again from little.
    void onSilence();

    size_t window() const { return window_; }
    Micros pacing(size_t bytes) const { return static_cast<Micros>(static_cast<double>(bytes) / rate_); }
    double bandwidth() const { return bandwidth_; }  // bytes per microsecond

private:
    enum class Phase : uint8_t { Startup, Drain, Probe, ProbeRtt };
    size_t target(double gain) const;

    Phase phase_ = Phase::Startup;
    double bandwidth_ = 0;
    std::deque<std::pair<uint64_t, double>> samples_;  // (round, rate), best first
    Micros minRtt_ = 0, minRttAt_ = 0;
    bool minRttMeasured_ = false;
    double rate_ = 0;
    size_t window_ = 0;

    uint64_t delivered_ = 0;
    Micros deliveredAt_ = 0, firstSentAt_ = 0;
    uint64_t appLimitedUntil_ = 0;
    uint64_t round_ = 0, roundEnd_ = 0;
    uint64_t roundLost_ = 0, roundDelivered_ = 0;
    size_t acked_ = 0;           // in this batch
    double sample_ = 0;          // best of this batch
    bool sampleLimited_ = true;
    bool newRound_ = false;
    double fullBandwidth_ = 0;
    int fullRounds_ = 0;
    int cycle_ = 0;
    double quietLoss_ = 0;
    int slower_ = 0;  // round trips in a row that show a queue
    Micros cycleAt_ = 0;
    Micros probeRttUntil_ = 0;
};

class Link {
public:
    /// `peerId` goes on every datagram, for the peer to know its connection by.
    Link(const SessionKeys& keys, bool server, uint32_t peerId, Micros rtt, Micros now);

    // --- The app's side ---

    /// False when it is closed, or the message too big or one too many.
    bool send(std::span<const uint8_t> data, const SendOptions& options, Micros now);
    /// The next message that arrived. Until they are taken, the peer's
    /// reliable ones are held back.
    std::optional<LinkMessage> receive();
    bool waiting() const { return !inbox_.empty(); }  // something to receive
    /// Says goodbye, once the reliable messages sent before have arrived (or
    /// half a second has gone by). Nothing more is received.
    void close(int reason, Micros now);

    enum class State : uint8_t { Open, Closing, Closed };
    State state() const { return state_; }
    /// Closed by the peer or by an error, not by close().
    bool lost() const { return state_ == State::Closed && !closedHere_; }
    int reason() const { return reason_; }
    /// Closed, and no longer needed to tell the peer so.
    bool finished(Micros now) const { return state_ == State::Closed && now >= forgetAt_; }

    // --- The network's side ---

    /// Decrypts `datagram` in place. False when it is not from the peer.
    bool arrived(std::span<uint8_t> datagram, Micros now);
    /// The next datagram to send (`out` holds kMaxDatagram); 0 when there is
    /// none for now.
    size_t next(uint8_t* out, Micros now);
    /// When next() may have something, if nothing arrives or is sent before.
    Micros wake() const { return wake_; }
    bool heard() const { return heard_; }  // from the peer, at least once

    LinkStats stats(Micros now) const;

private:
    struct Piece {  // of a channel's reliable stream
        uint64_t offset;
        uint32_t size;
        uint8_t channel;
    };
    struct Packet {
        enum class State : uint8_t { InFlight, Acked, Lost } state = State::InFlight;
        bool eliciting = false;  // wants an acknowledgement
        bool grant = false;
        uint8_t pieceCount = 0;
        uint16_t size = 0;
        Micros at = 0;
        Congestion::Sent congestion;
        Piece pieces[6];
    };
    struct OutStream {
        std::vector<uint8_t> bytes;  // from `base`, with `head` already done with
        size_t head = 0;
        uint64_t base = 0;  // everything below has been acknowledged
        uint64_t sent = 0;  // everything below has been sent once
        RangeSet acked;
        uint64_t end() const { return base + (bytes.size() - head); }
    };
    struct InStream {
        uint64_t next = 0;     // everything below has been taken in
        uint64_t highest = 0;  // the end of what has been seen
        std::map<uint64_t, std::vector<uint8_t>> early;
        size_t earlyBytes = 0;
        std::vector<uint8_t> length;  // of the message being read, as it comes
        bool inMessage = false;
        size_t messageSize = 0;
        std::vector<uint8_t> message;
    };
    struct Unreliable {
        uint64_t id;
        uint8_t channel;
        std::vector<uint8_t> data;
        size_t sent = 0;
        Micros at;
    };
    struct Partial {
        std::vector<uint8_t> data;
        size_t have = 0;
        Micros at;
    };

    class Writer;
    class Reader;

    void fail(int reason, Micros now);
    void tick(Micros now);
    void detectLoss(Micros now);
    void lose(uint64_t number);
    void acknowledge(Packet& packet);
    bool readAck(Reader& in, Micros now);
    bool readStream(int channel, Reader& in);
    bool takeIn(int channel, std::span<const uint8_t> bytes);
    bool readPart(int channel, Reader& in, Micros now);
    void deliver(int channel, std::vector<uint8_t> data, bool reliable);
    void considerGrant();
    void writeAck(Writer& out, Micros now);
    void writePieces(Writer& out, Packet& packet);
    void writeUnreliable(Writer& out, std::deque<Unreliable>& queue, Packet& packet);
    void writeStreams(Writer& out, Packet& packet);
    size_t seal(uint8_t* out, size_t size, const Packet& packet, Micros now);
    void becomeClosed(int reason, bool here, int goodbyes, Micros now);
    bool hasData() const;
    bool holdForMore(Micros now) const;
    void setWake(Micros now);
    Micros lossDelay() const;
    Micros probeDelay() const;

    PacketCipher seal_, open_;
    uint32_t peerId_;
    State state_ = State::Open;
    bool closedHere_ = false;
    bool heard_ = false;
    int reason_ = 0;
    Micros forgetAt_ = 0;
    Micros closeBy_ = 0;
    Micros goodbyeAt_ = 0;
    int goodbyes_ = 0;
    Micros wake_ = 0;

    // Sending
    uint64_t nextNumber_ = 0;
    std::deque<Packet> packets_;  // packets_[i] has number firstPacket_ + i
    uint64_t firstPacket_ = 0;
    size_t inFlight_ = 0;
    uint64_t largestAcked_ = 0;
    bool anyAcked_ = false;
    std::deque<Piece> again_;  // to retransmit
    OutStream out_[kNetLaneCount];
    int turn_ = 0;
    uint64_t streamSent_ = 0;   // over all channels
    uint64_t streamLimit_;      // what the peer has room for
    size_t streamWaiting_ = 0;  // written, not yet sent
    size_t streamHeld_ = 0;     // written, not yet acknowledged
    std::deque<Unreliable> urgent_, unreliable_;
    size_t unreliableBytes_ = 0;
    uint64_t nextMessage_ = 0;
    Micros flushAt_ = 0;  // a part-filled packet waits no longer than this
    Congestion congestion_;
    Micros paceAt_ = 0;
    Micros lastEliciting_ = 0;
    Micros lossAt_ = 0;
    int probes_ = 0;      // may be sent whatever the window says
    int silences_ = 0;    // probe timeouts in a row
    bool reordering_ = false;

    // Receiving
    RangeSet seen_;
    uint64_t seenBelow_ = 0;  // everything below counts as seen
    Micros largestAt_ = 0;
    int unacked_ = 0;
    bool ackNow_ = false;
    Micros ackAt_ = 0;
    Micros lastHeard_ = 0;
    InStream in_[kNetLaneCount];
    uint64_t streamSeen_ = 0;
    uint64_t streamTaken_ = 0;
    uint64_t grant_;
    bool grantNow_ = false;
    size_t inboxReliable_ = 0;
    struct Arrived {
        LinkMessage message;
        bool reliable;
    };
    std::deque<Arrived> inbox_;
    size_t inboxUnreliable_ = 0;
    std::map<uint64_t, Partial> partial_;

    // Measuring
    Micros rtt_, rttVar_, latestRtt_, minRtt_;
    bool rttMeasured_ = false;
    float lossRate_ = 0;
    struct Rate {
        double value = 0;
        uint64_t bytes = 0;
        Micros since = 0;
        void add(size_t n, Micros now);
        double at(Micros now) const;
    } sentRate_, receivedRate_;
};

}  // namespace bro::net
