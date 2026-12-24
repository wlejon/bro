#pragma once

// One player's side of a game that several computers play together, each running
// all of it: `Match` decides which frames to run with whose inputs, when to go
// back and run some again, and what to tell the others. It has no clock, socket
// or thread: time and packets come in as arguments, packets go out in a list.
//
// One player is the host. Everybody sends the host their inputs; the host settles
// what every player's input was in every frame and tells everybody, the player
// themselves included. Until an input is settled a guess stands in for it, and
// when the settled one differs the game goes back to that frame and runs again.
//
// Nothing is sent just once: a packet holds everything the other side has not
// said it has. A player who is not heard from holds the others up in nothing:
// after `settle` frames the host settles on the guess they already played with.
// Whoever is too far behind, joins late, or finds their game is not the host's
// is sent the host's last settled state, and goes on from there in the same way
// as everybody else.

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bro::net {

/// The game a Match runs. "Live" is the state it is in now.
class MatchGame {
public:
    virtual ~MatchGame() = default;
    /// Runs one frame on the live state. False when it failed.
    virtual bool tick(std::span<const int32_t> inputs, uint32_t frame) = 0;
    /// Keeps the live state as `frame`'s, in place of any kept before, and gives its hash.
    virtual std::string keep(uint32_t frame) = 0;
    /// Makes a kept state live again.
    virtual void restore(uint32_t frame) = 0;
    /// The kept states before `frame` are not gone back to any more.
    virtual void forgetBefore(uint32_t frame) = 0;
    /// A kept state as bytes for another computer, and such bytes made live.
    /// `unpack` gives false, and changes nothing, when they make no sense.
    virtual std::vector<uint8_t> pack(uint32_t frame) = 0;
    virtual bool unpack(std::span<const uint8_t> bytes, uint32_t frame) = 0;
};

inline constexpr uint32_t kMatchPlayers = 16;

struct MatchConfig {
    uint32_t players = 2;
    uint32_t me = 0;
    bool host = false;
    uint32_t window = 128;    // a game never runs further than this past what is settled
    uint32_t settle = 64;     // the host waits this many frames for an input
    uint32_t hold = 30;       // a guess repeats the last input for so long, then is 0
    uint32_t history = 3600;  // settled frames the host can still tell somebody about
    uint32_t delayMin = 0;    // frames between an input and its effect
    uint32_t delayMax = 6;
    uint32_t delayEvery = 30; // the delay changes by one frame at most this often
    uint32_t catchUp = 8;     // the most frames one step runs
    uint32_t hashEvery = 15;  // settled states compared with the host's
    double frameMs = 1000.0 / 60.0;
};

struct MatchPacket {
    uint32_t peer = 0;
    bool reliable = false;
    std::vector<uint8_t> bytes;
};

struct MatchEvent {
    enum Kind : uint8_t {
        Diverged,  // the state of `frame` was not the host's; both sides are told
        Restored,  // this side now has the host's state of `frame`
    };
    Kind kind = Diverged;
    uint32_t peer = 0;
    uint32_t frame = 0;
};

struct MatchStats {
    uint32_t frame = 0;      // the last frame run
    uint32_t settled = 0;    // every input up to here is settled and has been run
    uint32_t delay = 0;
    double rttMs = 0;
    bool waiting = false;    // the last step ran nothing: this side is cut off or ahead
    bool restoring = false;  // the host's state has been asked for
    uint32_t rollbacks = 0;
    uint64_t framesRerun = 0;
    uint32_t diverged = 0;
    uint32_t restored = 0;
    uint64_t refused = 0;    // packets that made no sense
};

class Match {
public:
    /// `game` is in its first state, which is frame 0, and outlives the Match.
    Match(const MatchConfig& config, MatchGame& game);

    /// A connection to another player's computer: every other player's for the
    /// host, the host's for everybody else.
    void addPeer(uint32_t peer);
    void removePeer(uint32_t peer);

    /// Call once per frame of the game with what this player is pressing. Gives
    /// the number of frames run: mostly 1, more when catching up, 0 when ahead
    /// of the host or cut off from it. False in `failed()` ends no match: a
    /// frame that failed is tried again at the next step.
    uint32_t step(int32_t input, uint64_t nowMs);
    /// Between steps: takes in what arrived and repeats what may have been lost.
    void poll(uint64_t nowMs);
    /// Returns false for bytes that are not a whole, undamaged packet of a match.
    bool receive(uint32_t peer, std::span<const uint8_t> bytes, uint64_t nowMs);

    std::vector<MatchPacket> takePackets() { return std::exchange(out_, {}); }
    std::vector<MatchEvent> takeEvents() { return std::exchange(events_, {}); }

    MatchStats stats() const;
    bool failed() const noexcept { return failed_; }
    const MatchConfig& config() const noexcept { return cfg_; }

    /// Up to which frame a player's inputs are settled, as far as this side knows.
    uint32_t settledFor(uint32_t player) const { return final_[player]; }
    /// The input `frame` was, or would be, run with. False once it is forgotten.
    bool inputAt(uint32_t frame, uint32_t player, int32_t& out) const;
    /// The hash of a settled state, for frames that are a multiple of hashEvery; '' if not kept.
    std::string settledHash(uint32_t frame) const;

private:
    using Inputs = std::array<int32_t, kMatchPlayers>;
    struct Row {
        Inputs value{};  // settled, or this player's own
        Inputs used{};   // what the frame was last run with
    };
    struct Link {
        uint32_t order = 0;     // of two that say they are one player, the newer is
        bool heard = false;
        uint32_t player = 0;
        uint64_t heardMs = 0, sentMs = 0;
        uint32_t theirClock = 0;
        double rttMs = 0;
        bool hasRtt = false;
        std::array<uint32_t, kMatchPlayers> has{};  // settled inputs they have
        uint64_t stateAtMs = 0;                     // no other state is sent before
        uint32_t stateWaitMs = 0;
        uint32_t toldDiverged = 0;
        uint32_t restored = 0;  // `has` is what they have since they were restored so often
    };

    Row& row(uint32_t frame);
    const Row* findRow(uint32_t frame) const;
    int32_t guess(uint32_t player, uint32_t frame) const;
    int32_t valueFor(uint32_t frame, uint32_t player) const;
    uint32_t allSettled() const;
    bool run(uint32_t frame);
    bool repair();
    void checkHash();
    void settleSilent(uint32_t next);
    uint32_t framesToRun(int32_t input);
    void schedule(int32_t input, uint32_t frames);
    bool mayDrop(int32_t input);
    void adaptDelay();
    double rtt() const;
    void send(uint32_t peer, Link& link);
    void sendAll();
    void sendState(uint32_t peer, Link& link);
    void takeState(uint32_t peer, std::span<const uint8_t> body);
    bool takeFrames(uint32_t peer, Link& link, std::span<const uint8_t> body);

    MatchConfig cfg_;
    MatchGame* game_;
    uint64_t nowMs_ = 0;
    bool failed_ = false;
    bool waiting_ = false;

    uint32_t now_ = 0;    // the live state's frame
    uint32_t clean_ = 0;  // the last frame that is settled and run as settled; its state is kept
    std::deque<Row> rows_;
    uint32_t rowBase_ = 1;
    std::array<uint32_t, kMatchPlayers> final_{};
    // The last input that came from the player and was not settled for them.
    std::array<uint32_t, kMatchPlayers> real_{};
    Inputs realValue_{};

    uint32_t mineTop_ = 0;  // this player's inputs are entered up to here
    uint32_t delay_ = 0;
    uint32_t delayAt_ = 0;
    uint32_t postponed_ = 0;

    std::map<uint32_t, std::string> hashes_;
    uint32_t hostHashFrame_ = 0;
    std::string hostHash_;

    std::map<uint32_t, Link> links_;
    uint32_t nextOrder_ = 1;

    // What a player who is not the host knows of the host.
    bool heardHost_ = false;
    uint32_t hostNow_ = 0;
    double clockLead_ = 0;  // the host's frame less this side's time in frames
    bool need_ = false;     // the host's state is needed
    uint32_t divergedAt_ = 0;
    uint32_t farBehind_ = 0;

    uint32_t rollbacks_ = 0;
    uint64_t rerun_ = 0;
    uint32_t diverged_ = 0;
    uint32_t restored_ = 0;
    uint64_t refused_ = 0;
    std::vector<MatchPacket> out_;
    std::vector<MatchEvent> events_;
};

}  // namespace bro::net
