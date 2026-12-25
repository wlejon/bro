#pragma once
// One SCTP association (RFC 9260) as WebRTC runs it inside DTLS (RFC 8831):
// one path, messages on up to 65535 streams each way, partial reliability
// (RFC 3758), stream reset (RFC 6525) and, when the other end has it too,
// message interleaving (RFC 8260).
//
// It has no clock, socket or thread. Time comes in with every call, in
// milliseconds from any start. After a call, takePackets() has the packets to
// send, each for one DTLS record, and takeEvents() what happened. tick() is
// called no later than nextTimeout().

#include "net/rtc/session/reassembly.h"
#include "net/rtc/session/sctp_congestion.h"
#include "net/rtc/session/sctp_packet.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bro::net::rtc {

inline constexpr double kNever = std::numeric_limits<double>::infinity();

/// Random numbers nobody can guess, from the operating system.
uint32_t systemRandom();

struct SctpConfig {
    uint16_t localPort = 5000;
    uint16_t remotePort = 5000;
    size_t mtu = 1180;                       // the largest packet, SCTP header included
    uint16_t streams = 65535;                // asked for in each direction
    size_t receiveWindow = 8 * 1024 * 1024;  // held for messages not yet whole
    size_t maxReceiveMessage = 256 * 1024;   // a longer one ends the association
    size_t maxQueued = 16 * 1024 * 1024;     // sent by the application, not yet by us
    bool interleaving = true;
    double rtoInitial = 500;
    double rtoMin = 400;
    double rtoMax = 5000;
    double ackDelay = 100;
    double heartbeatEvery = 30000;
    int maxFailures = 10;  // timeouts in a row before the other end is given up
    std::function<uint32_t()> random = systemRandom;
};

enum class SctpState {
    Closed,
    CookieWait,
    CookieEchoed,
    Established,
    ShutdownPending,
    ShutdownSent,
    ShutdownReceived,
    ShutdownAckSent,
};

struct SctpEvent {
    enum class Type {
        Established,
        Closed,         // `error` is empty after a shutdown in good order
        Message,        // `stream`, `ppid`, `data`
        IncomingReset,  // the other end reset `streams`, or all when there are none
        OutgoingReset,  // our `streams` are reset and may be used again
    };
    Type type = Type::Closed;
    uint16_t stream = 0;
    uint32_t ppid = 0;
    Buffer data;
    std::vector<uint16_t> streams;
    std::string error;
};

struct SctpSendOptions {
    bool unordered = false;
    std::optional<uint16_t> maxRetransmits;
    std::optional<double> lifetimeMs;
    bool counted = true;  // in queued() of the stream
};

enum class SctpSendResult { Ok, NotOpen, BadStream, Empty, QueueFull };

class SctpAssociation {
public:
    explicit SctpAssociation(SctpConfig config = {});

    /// Starts the association. Both ends may do so at once.
    void connect(double now);
    /// Takes one packet from the other end, which may be anything at all.
    void receive(ByteSpan packet, double now);
    void tick(double now);
    double nextTimeout() const;

    /// Queues one message; an empty one cannot be sent.
    SctpSendResult send(uint16_t stream, uint32_t ppid, Buffer data, const SctpSendOptions& options, double now);
    /// Once what is queued on the stream has gone out, ends it on our side.
    void resetStream(uint16_t stream, double now);
    /// The share a stream gets when several have something to send.
    void setWeight(uint16_t stream, uint16_t weight);

    /// Sends everything queued, then closes; or closes now, telling the other end.
    void shutdown(double now);
    void abort(std::string_view reason, double now);

    std::vector<Buffer> takePackets() { return std::exchange(packets_, {}); }
    std::vector<SctpEvent> takeEvents() { return std::exchange(events_, {}); }
    /// The streams whose queued() went down since the last call.
    std::vector<uint16_t> takeDrained();

    SctpState state() const { return state_; }
    bool established() const { return state_ == SctpState::Established; }
    /// Bytes given to send() that have not been put into a packet once.
    size_t queued(uint16_t stream) const;
    size_t queuedTotal() const { return queuedTotal_; }
    uint16_t outgoingStreams() const { return outLimit_; }
    bool interleaved() const { return interleaved_; }
    double roundTrip() const { return srtt_; }
    size_t congestionWindow() const { return congestion_.window(); }
    size_t inFlight() const { return flight_; }

private:
    struct Policy {
        std::optional<uint16_t> maxRetransmits;
        double expires = kNever;
    };
    struct OutMessage {
        std::shared_ptr<const Buffer> data;
        uint64_t id = 0;
        size_t sent = 0;
        uint32_t ppid = 0;
        uint32_t mid = 0;
        uint32_t fsn = 0;
        bool unordered = false;
        bool counted = true;
        Policy policy;
    };
    enum class Reset { None, Wanted, Requested };
    struct OutStream {
        std::deque<OutMessage> queue;
        size_t queued = 0;
        uint32_t nextOrdered = 0;
        uint32_t nextUnordered = 0;
        double pass = 0;  // the stream with the least goes next
        double weight = 256;
        Reset reset = Reset::None;
    };
    enum class ChunkState : uint8_t { InFlight, Lost, Acked, Abandoned };
    struct OutChunk {
        std::shared_ptr<const Buffer> data;
        size_t offset = 0;
        size_t size = 0;
        size_t wire = 0;  // with its header and padding
        uint64_t message = 0;
        uint64_t tsn = 0;
        uint64_t floor = 0;  // only what was first sent after this one tells of its loss
        double sentAt = 0;
        SctpCongestion::Sent path;
        uint32_t ppid = 0;
        uint32_t mid = 0;
        uint32_t fsn = 0;
        uint16_t stream = 0;
        uint8_t flags = 0;
        ChunkState state = ChunkState::InFlight;
        uint32_t sends = 1;
        uint32_t missing = 0;
        Policy policy;
    };
    struct PeerInit {
        sctp::Init init;
        Buffer cookie;
    };
    struct ResetRequest {
        uint32_t number = 0;
        uint64_t lastTsn = 0;
        std::vector<uint16_t> streams;
    };
    enum class AckState { None, Delayed, Now };
    enum class Append { Nothing, NoRoom, Done };

    // sctp_association.cpp: starting, ending, timers
    sctp::Init ourInit() const;
    void sendInit(double now);
    void sendCookieEcho(double now);
    void onInit(const sctp::Chunk& chunk);
    void onInitAck(const sctp::Chunk& chunk, double now);
    void onCookieEcho(const sctp::Chunk& chunk, double now);
    void adoptPeer(const sctp::Init& init);
    void establish(double now);
    bool handleChunk(const sctp::Chunk& chunk, double now);
    void onUnknownChunk(const sctp::Chunk& chunk);
    void onHeartbeatAck(ByteSpan body, double now);
    void sendHeartbeat(double now);
    void onShutdown(ByteSpan body, double now);
    void advanceShutdown(double now);
    void sendShutdownChunk(uint8_t type, double now);
    void queueControl(ByteWriter& w);
    void sendAlone(ByteWriter& chunk, uint32_t tag);
    void sendAbort(uint16_t cause, std::string_view text);
    void fail(uint16_t cause, const std::string& text);
    void finish(const std::string& error);
    bool failedOnceMore(const char* what);
    double rto() const;
    void measured(double ms);

    // sctp_transmit.cpp: data going out
    bool mayTransmit() const;
    void flush(double now);
    OutStream* nextStream(double now);
    void messageDone(uint16_t id, OutStream& stream);
    void drained(uint16_t id, OutStream& stream, size_t bytes, bool counted);
    bool windowOpen(size_t wire) const;
    Append appendLost(ByteWriter& w, size_t& from, bool& pastWindow, double now);
    Append appendNew(ByteWriter& w, double now);
    void writeChunk(ByteWriter& w, const OutChunk& chunk) const;
    bool lose(size_t index, double now);
    void abandon(uint64_t message, size_t near);
    void updateForward(double now);
    void appendForward(ByteWriter& w, double now);
    void acked(OutChunk& chunk, double now);
    void onSack(const sctp::Sack& sack, bool withGaps, double now);
    void onRetransmitTimeout(double now);

    // sctp_receive.cpp: data coming in, and stream reset both ways
    void onData(const sctp::Chunk& chunk, double now);
    void onForward(const sctp::Chunk& chunk, double now);
    void noteTsn(uint64_t tsn);
    bool haveTsn(uint64_t tsn) const;
    void collectMessages();
    void wantAck(bool atOnce, double now);
    void appendSack(ByteWriter& w);
    void onReconfig(ByteSpan body, double now);
    uint32_t onResetOutgoing(uint64_t lastTsn, const std::vector<uint16_t>& streams);
    void onReconfigResponse(uint32_t number, uint32_t result, double now);
    void prepareReset(double now);
    void sendResetRequest(double now);
    void finishReset(bool numbersToo);

    SctpConfig config_;
    SctpState state_ = SctpState::Closed;
    bool over_ = false;  // closed for good

    uint32_t myTag_ = 0;
    uint32_t myFirstTsn_ = 0;
    uint32_t peerTag_ = 0;
    bool peerForwardTsn_ = false;
    bool peerReconfig_ = false;
    bool interleaved_ = false;
    uint16_t outLimit_ = 0;
    std::deque<PeerInit> peerInits_;  // the cookies we gave out
    Buffer cookie_;                   // the one we were given

    std::vector<Buffer> packets_;
    std::vector<SctpEvent> events_;
    std::deque<Buffer> control_;

    // timers
    double handshakeTimer_ = kNever;
    double shutdownTimer_ = kNever;
    double dataTimer_ = kNever;
    double ackTimer_ = kNever;
    double resetTimer_ = kNever;
    double heartbeatTimer_ = kNever;
    int handshakeTries_ = 0;
    int shutdownTries_ = 0;
    int resetTries_ = 0;
    int failures_ = 0;
    int backoff_ = 0;
    double srtt_ = 0;
    double rttvar_ = 0;
    uint32_t heartbeatNumber_ = 0;
    double heartbeatSentAt_ = 0;
    bool heartbeatWaiting_ = false;

    // going out
    std::unordered_map<uint16_t, OutStream> out_;
    std::set<std::pair<double, uint16_t>> ready_;
    std::set<uint16_t> drained_;
    std::optional<uint16_t> midMessage_;  // without interleaving a message goes in one go
    double virtualTime_ = 0;
    uint64_t nextMessage_ = 1;
    size_t queuedTotal_ = 0;
    std::deque<OutChunk> outstanding_;  // ackedTsn_ + 1 and on, without a hole
    uint64_t ackedTsn_ = 0;
    size_t lost_ = 0;
    size_t flight_ = 0;
    SctpCongestion congestion_{config_.mtu};
    size_t peerWindow_ = 0;
    bool recovering_ = false;
    uint64_t recoverTo_ = 0;
    bool fastPacket_ = false;
    double lastDataAt_ = 0;
    uint64_t forwardTo_ = 0;
    uint64_t forwardSent_ = 0;
    double forwardSentAt_ = 0;
    bool forwardDue_ = false;
    // what one SACK newly told of
    size_t newlyAcked_ = 0;
    uint64_t newestAcked_ = 0;
    double rttSample_ = -1;
    SctpCongestion::Sent newestPath_;  // of the chunk rttSample_ is of

    // coming in
    std::optional<sctp::Reassembly> reassembly_;
    uint64_t receivedTo_ = 0;                // all TSNs up to here
    std::map<uint64_t, uint64_t> received_;  // and those beyond, first to last
    std::vector<uint32_t> duplicates_;
    AckState ack_ = AckState::None;
    bool dataInPacket_ = false;

    // stream reset
    std::set<uint16_t> resetWanted_;
    std::optional<ResetRequest> resetRequest_;
    bool resetRenumber_ = false;  // ask again under a new number
    uint32_t nextRequest_ = 0;
    uint32_t peerNextRequest_ = 0;
    uint32_t peerLastResult_ = 0;
};

}  // namespace bro::net::rtc
