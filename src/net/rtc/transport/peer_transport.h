#pragma once
// Everything between a UDP socket and the bytes of a WebRTC session: ICE finds
// the way, DTLS runs over it, and SRTP takes its keys from DTLS. All of it is
// on the one port (RFC 7983).
//
// Bytes in, bytes out: datagrams on the network's side, and on the session's
// side application data, RTP and RTCP packets. No socket, no thread and no
// clock, so that a test can join two of them over a network it makes up
// (tests/unit/test_rtc_transport.cpp). TransportHost gives one all three.
//
// The callbacks run inside the calls below. They may call it again, but must
// not destroy it.

#include "net/rtc/transport/dtls.h"
#include "net/rtc/transport/ice_agent.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

namespace bro::net::rtc {

enum class TransportState : uint8_t { New, Connecting, Connected, Disconnected, Failed, Closed };

struct TransportConfig {
    IceConfig ice;
    std::shared_ptr<const Certificate> certificate;  // made when there is none
    bool media = true;                               // SRTP too
};

class PeerTransport {
public:
    struct Callbacks {
        // The network's side
        std::function<void(const NetAddress& to, ByteView)> send;
        // The session's side
        std::function<void(TransportState)> state;
        std::function<void(ByteView)> data;  // over DTLS
        std::function<void(ByteView)> rtp;   // a whole packet, decrypted
        std::function<void(ByteView)> rtcp;  // a compound packet, decrypted
        // Signalling
        std::function<void(const Candidate&)> candidate;
        std::function<void(IceGathering)> gathering;
        std::function<void(IceState)> iceState;
        std::function<void(const std::string& name)> resolve;  // see IceAgent
    };

    PeerTransport(TransportConfig config, Callbacks callbacks);

    /// ufrag, password, candidates, restart() and so on.
    IceAgent& ice() { return ice_; }
    const IceAgent& ice() const { return ice_; }
    const CertFingerprint& fingerprint() const { return certificate_->fingerprint(); }

    /// From the peer's description: which end of DTLS we are, and what its
    /// certificate has to be. The handshake starts once ICE has found a way.
    /// False when it was said already, or there are no fingerprints.
    bool setRemote(DtlsRole ours, std::vector<CertFingerprint> fingerprints, Micros now);
    /// Another peer from now on (RFC 8842): its DTLS begins anew when ICE, which
    /// was restarted for it, has found the way to it, and nothing the one before
    /// sends is taken any more. Not from inside a callback.
    bool renew(DtlsRole ours, std::vector<CertFingerprint> fingerprints, Micros now);

    /// False when it is not connected, or the packet is too big or malformed.
    bool sendData(ByteView data);
    bool sendRtp(ByteView packet, Micros now);
    bool sendRtcp(ByteView packet);
    /// Sends an RTP packet of the last second once more, as it was. False when
    /// it is no longer there, or went out a moment ago.
    bool resendRtp(uint32_t ssrc, uint16_t sequence, Micros now);

    /// Of DTLS, RTP and RTCP, without the checks of ICE.
    struct Counts {
        uint64_t packetsSent = 0, packetsReceived = 0, bytesSent = 0, bytesReceived = 0;
    };
    const Counts& counts() const { return counts_; }

    TransportState state() const { return state_; }
    std::optional<DtlsRole> dtlsRole() const { return role_; }  // once setRemote() has said
    std::string dtlsCipher() const { return dtls_.cipher(); }
    ByteBuffer certificate() const { return certificate_->der(); }  // ours, as DER
    const std::string& error() const { return dtls_.error(); }
    std::optional<SrtpProfile> srtpProfile() const { return profile_; }
    /// As DER; empty before DTLS has it.
    ByteBuffer peerCertificate() const { return dtls_.peerCertificate(); }
    void close(Micros now);

    void receive(const NetAddress& from, ByteView datagram, Micros now);
    void tick(Micros now);
    Micros wake() const;

private:
    struct Sent {
        ByteBuffer packet;  // encrypted
        uint16_t sequence = 0;
        Micros at = 0;
        Micros againAt = 0;
        int times = 0;
    };

    bool out(ByteView datagram);
    void arrived(ByteView datagram);
    void iceChanged(IceState state);
    void dtlsChanged(DtlsState state);
    void startDtls();
    void update();

    std::shared_ptr<const Certificate> certificate_;
    Callbacks callbacks_;
    IceAgent ice_;
    DtlsConnection dtls_;
    TransportState state_ = TransportState::New;
    std::optional<DtlsRole> role_;
    std::vector<CertFingerprint> fingerprints_;
    std::vector<ByteBuffer> early_;  // DTLS that came before setRemote()
    std::optional<SrtpProfile> profile_;
    std::optional<SrtpSender> sealer_;
    std::optional<SrtpReceiver> opener_;
    std::map<uint32_t, std::vector<Sent>> sent_;  // by source; a ring each
    Counts counts_;
    Micros now_ = 0;
    bool closing_ = false;
};

}  // namespace bro::net::rtc
