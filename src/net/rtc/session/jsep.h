#pragma once
// The offer/answer state of one peer connection (JSEP, RFC 9429): what an
// offer or an answer says, what applying one changes, and which transports,
// media and data come out of it.
//
// It only decides. The caller reads transports(), media() and sctp() after a
// description was applied and makes the world agree with them: a transport with
// a new id is to be made, one that is gone to be closed, one whose local ICE
// parameters changed to gather again.
//
// Perfect negotiation needs three things of it, which it has: setLocal without
// a type, a remote offer that rolls a local one back by itself, and
// negotiationNeeded().

#include "net/rtc/session/sdp.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bro::net::rtc {

enum class SdpType { Offer, PrAnswer, Answer, Rollback };
enum class SignalingState { Stable, HaveLocalOffer, HaveRemoteOffer, HaveLocalPrAnswer, HaveRemotePrAnswer, Closed };
enum class BundlePolicy { Balanced, MaxCompat, MaxBundle };

/// `kind` is the exception a browser would throw.
struct JsepError {
    enum class Kind { None, InvalidState, InvalidModification, InvalidAccess, SdpSyntax, Operation };
    Kind kind = Kind::None;
    std::string message;
    int line = 0;  // of the description, for SdpSyntax
    explicit operator bool() const { return kind != Kind::None; }
};

struct JsepConfig {
    BundlePolicy bundlePolicy = BundlePolicy::Balanced;
    /// What can be sent and received, best first. An rtx entry names in "apt"
    /// the payload type its codec has in the same list.
    std::vector<RtpCodec> audioCodecs;
    std::vector<RtpCodec> videoCodecs;
    std::vector<HeaderExtension> audioExtensions;  // the ids are chosen here
    std::vector<HeaderExtension> videoExtensions;
    std::vector<Fingerprint> fingerprints;  // of our certificate
    uint16_t sctpPort = 5000;
    uint64_t maxMessageSize = 256 * 1024;
    std::function<uint32_t()> random;  // the operating system's when empty
};

/// A header extension as one transceiver offers it; without a direction it does not.
struct ExtensionUse {
    std::string uri;
    std::optional<Direction> direction;
};

struct Transceiver {
    std::vector<ExtensionUse> extensions;  // all of the configuration's
    uint32_t id = 0;
    MediaKind kind = MediaKind::Audio;
    Direction direction = Direction::SendRecv;
    std::optional<Direction> currentDirection;
    std::string mid;  // empty until a description has it
    bool stopping = false;
    bool stopped = false;

    // the sender
    std::string senderTrack;  // empty when it has none
    std::vector<std::string> senderStreams;
    std::string senderId;  // the track name the other end is told
    uint32_t ssrc = 0;
    uint32_t rtxSsrc = 0;
    uint32_t fecSsrc = 0;
    /// For simulcast: those that were asked for, here or in an offer of the
    /// other end; once it was agreed on, those that were agreed on.
    std::vector<std::string> sendRids;

    // the receiver
    bool receiving = false;
    std::string receiverTrack;
    std::vector<std::string> receiverStreams;

    std::vector<RtpCodec> codecPreferences;  // empty for all
    bool byAddTrack = false;
    bool byRemote = false;
    bool everSent = false;
    std::string proposedMid;  // in an offer that was made and not yet applied
};

struct TrackChange {
    uint32_t transceiver = 0;
    bool added = false;
    std::string track;
    std::vector<std::string> streams;
};

struct JsepResult {
    JsepError error;  // when there is one, nothing was changed
    std::vector<TrackChange> tracks;
    std::vector<uint32_t> removedTransceivers;
    bool rolledBack = false;  // a local offer gave way to a remote one
};

/// One ICE and DTLS transport as it should be now.
struct TransportPlan {
    uint32_t id = 0;
    std::vector<std::string> mids;  // what runs over it; the first names its candidates
    IceParameters local;
    bool controlling = false;
    // known once there is an answer
    bool hasRemote = false;
    IceParameters remote;
    std::vector<Fingerprint> remoteFingerprints;
    DtlsSetup role = DtlsSetup::None;  // Active for the DTLS client
    std::vector<IceCandidate> remoteCandidates;
    bool remoteEndOfCandidates = false;
};

struct MediaPlan {
    uint32_t transceiver = 0;
    uint32_t transport = 0;
    std::string mid;
    MediaKind kind = MediaKind::Audio;
    Direction direction = Direction::Inactive;
    std::vector<RtpCodec> sendCodecs;     // with the payload types the other end wants
    std::vector<RtpCodec> receiveCodecs;  // with those it was told to use
    std::vector<HeaderExtension> extensions;
    bool reducedRtcp = false;
    std::string cname;
    uint32_t ssrc = 0;
    uint32_t rtxSsrc = 0;
    uint32_t fecSsrc = 0;
    std::vector<std::string> sendRids;
    std::vector<SsrcInfo> remoteSsrcs;
    std::vector<SsrcGroup> remoteSsrcGroups;
};

struct SctpPlan {
    uint32_t transport = 0;
    std::string mid;
    uint16_t remotePort = 5000;
    uint64_t remoteMaxMessageSize = 65536;  // 0 for no limit
};

struct DescriptionText {
    SdpType type = SdpType::Offer;
    std::string sdp;
};

class JsepSession {
public:
    explicit JsepSession(JsepConfig config);

    // ---- what is wanted
    uint32_t addTransceiver(MediaKind kind, Direction direction, std::string track, std::vector<std::string> streams,
                            std::vector<std::string> sendRids = {});
    /// Uses a transceiver that has never sent, or makes one. The id.
    uint32_t addTrack(MediaKind kind, std::string track, std::vector<std::string> streams);
    void removeTrack(uint32_t transceiver);
    void replaceTrack(uint32_t transceiver, std::string track);
    void setSenderStreams(uint32_t transceiver, std::vector<std::string> streams);
    void setDirection(uint32_t transceiver, Direction direction);
    /// False when a preference is not among the codecs of the configuration.
    bool setCodecPreferences(uint32_t transceiver, std::vector<RtpCodec> codecs);
    /// One direction for each of its `extensions`.
    void setExtensions(uint32_t transceiver, const std::vector<std::optional<Direction>>& directions);
    void stop(uint32_t transceiver);
    /// There is a data channel, so descriptions have a section for them.
    void enableData() { dataWanted_ = true; }
    void restartIce() { restartWanted_ = true; }
    void close();

    // ---- descriptions
    JsepError createOffer(bool iceRestart, std::string& sdp);
    JsepError createAnswer(std::string& sdp);
    /// Without a type it is the one the state calls for. An empty `sdp` stands
    /// for a newly created one; any other has to be the last one created.
    JsepResult setLocal(std::optional<SdpType> type, std::string_view sdp);
    JsepResult setRemote(SdpType type, std::string_view sdp);

    /// A candidate of the other end; an empty one says there are no more. The
    /// transport is given when there is one for it already.
    JsepError addRemoteCandidate(std::string_view candidate, std::optional<std::string_view> mid,
                                 std::optional<uint32_t> section, std::string_view ufrag,
                                 std::optional<uint32_t>& transport);
    /// What ICE found here, to be in the local description from now on.
    void addLocalCandidate(uint32_t transport, const IceCandidate& candidate);
    void endLocalCandidates(uint32_t transport);

    // ---- what it comes to
    SignalingState state() const { return state_; }
    bool negotiationNeeded() const;
    const std::vector<Transceiver>& transceivers() const { return transceivers_; }
    const Transceiver* transceiver(uint32_t id) const;
    /// The name all our streams have in RTCP.
    const std::string& cname() const { return cname_; }
    std::vector<TransportPlan> transports() const;
    std::vector<MediaPlan> media() const;
    std::optional<SctpPlan> sctp() const;
    /// Where data channels are to run, known as soon as a description of ours
    /// has them; what only the other end can say is as the standard assumes it.
    std::optional<SctpPlan> dataSection() const;

    std::optional<DescriptionText> currentLocal() const { return textOf(currentLocal_); }
    std::optional<DescriptionText> currentRemote() const { return textOf(currentRemote_); }
    std::optional<DescriptionText> pendingLocal() const { return textOf(pendingLocal_); }
    std::optional<DescriptionText> pendingRemote() const { return textOf(pendingRemote_); }
    /// The index of a section, for RTCIceCandidate.sdpMLineIndex; -1 for none.
    int sectionIndex(std::string_view mid) const;

private:
    struct Applied {
        SdpType type = SdpType::Offer;
        SessionDescription sdp;
        std::string text;  // of a remote one as it came; a local one is written anew
    };
    using Description = std::optional<Applied>;

    struct Transport {
        uint32_t id = 0;
        IceParameters local;
        IceParameters remote;
        std::vector<Fingerprint> fingerprints;
        DtlsSetup role = DtlsSetup::None;
        bool controlling = false;
        bool hasRemote = false;
    };
    /// What rolling back brings back.
    struct Saved {
        std::vector<Transceiver> transceivers;
        std::vector<Transport> transports;
        std::map<std::string, uint32_t> transportOf;
    };
    class Numbers;  // payload types and extension ids of one offer

    // jsep_create.cpp
    void buildOffer(bool restart, SessionDescription& out);
    void buildAnswer(SessionDescription& out);
    MediaSection offerMedia(const Transceiver& t, const std::string& mid, Numbers& numbers);
    MediaSection offerData(const std::string& mid) const;
    void addSender(const Transceiver& t, const std::vector<std::string>& rids, MediaSection& section) const;
    void answerMedia(const Transceiver& t, const MediaSection& theirs, MediaSection& ours) const;
    std::vector<RtpCodec> commonCodecs(const Transceiver& t, const std::vector<RtpCodec>& theirs) const;
    std::vector<RtpCodec> allowedCodecs(const Transceiver& t) const;
    std::string newMid() const;
    bool midTaken(std::string_view mid) const;
    std::string proposeMid(Transceiver& t);
    IceParameters newIce() const;
    std::string randomText(size_t length) const;

    // jsep_apply.cpp
    JsepError checkRemote(SdpType type, SessionDescription& sdp) const;
    void save();
    void rollback(JsepResult& result);
    void applyLocalOffer(SessionDescription sdp);
    void applyLocalAnswer(SdpType type, SessionDescription sdp, JsepResult& result);
    void applyRemoteOffer(SessionDescription sdp, std::string text, JsepResult& result);
    void applyRemoteAnswer(SdpType type, SessionDescription sdp, std::string text, JsepResult& result);
    void settleTransports(const SessionDescription& answer, const SessionDescription& remote, bool answerIsOurs);
    void settleTransceivers(const SessionDescription& offer, const SessionDescription& answer, bool answerIsOurs,
                            JsepResult& result);
    void becomeStable(JsepResult& result);
    void setReceiving(Transceiver& t, const MediaSection* theirs, JsepResult& result);

    std::optional<DescriptionText> textOf(const Description& d) const;
    const Description& agreedLocal() const;   // with the answer, or provisional answer
    const Description& agreedRemote() const;
    Transceiver* byId(uint32_t id);
    Transceiver* byMid(std::string_view mid);
    const Transceiver* byMid(std::string_view mid) const;
    Transport* transport(uint32_t id);
    const Transport* transport(uint32_t id) const;
    uint32_t newTransport(const IceParameters& local, bool controlling);
    void carryCandidates(SessionDescription& fresh) const;
    std::optional<uint32_t> agreedBundle() const;
    uint32_t random() const { return config_.random(); }

    JsepConfig config_;
    SignalingState state_ = SignalingState::Stable;
    std::vector<Transceiver> transceivers_;
    std::vector<Transport> transports_;
    std::map<std::string, uint32_t> transportOf_;  // by mid
    Description currentLocal_, currentRemote_, pendingLocal_, pendingRemote_;
    std::optional<Saved> saved_;
    std::optional<SessionDescription> lastOffer_, lastAnswer_;
    std::string lastOfferText_, lastAnswerText_;
    bool dataWanted_ = false;
    bool restartWanted_ = false;
    uint64_t sessionId_ = 0;
    uint64_t version_ = 1;
    uint32_t nextTransceiver_ = 1;
    uint32_t nextTransport_ = 1;
    std::string cname_;
};

/// Those of `ours` that a section of the other end takes, in the order of
/// `ours`. Of alternatives it is the first that we have.
std::vector<std::string> agreedRids(const std::vector<std::string>& ours, const MediaSection& theirs);

/// Whether two descriptions can mean the same certificate: they share a digest.
bool sameCertificate(const std::vector<Fingerprint>& a, const std::vector<Fingerprint>& b);

/// The section that speaks for the bundle `section` is in, or itself.
const MediaSection& transportSection(const SessionDescription& sdp, const MediaSection& section);
/// The section with the ICE parameters, fingerprint and setup for `mid`: itself
/// when it has any, or else the one that speaks for its bundle.
const MediaSection& remoteWay(const SessionDescription& sdp, std::string_view mid);

}  // namespace bro::net::rtc
