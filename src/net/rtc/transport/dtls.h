#pragma once
// DTLS 1.2 with a peer that is known by the fingerprint of its certificate
// (RFC 8122, RFC 8827), and the SRTP keys that come of it (RFC 5764).
//
// Datagrams in and out; the time is passed in, that of retransmissions too.

#include "net/link.h"
#include "net/rtc/transport/srtp.h"

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct bio_method_st;
struct bio_st;
struct evp_pkey_st;
struct ssl_ctx_st;
struct ssl_st;
struct x509_st;
struct x509_store_ctx_st;

namespace bro::net::rtc {

struct CertFingerprint {
    std::string algorithm;  // "sha-256", in lower case
    ByteBuffer digest;

    /// "sha-256 AB:CD:...", as in SDP.
    std::string toString() const;
    /// Nullopt when it is malformed or of a hash too weak to go by.
    static std::optional<CertFingerprint> parse(std::string_view text);
    bool operator==(const CertFingerprint&) const = default;
};

/// A key made here and a certificate it signed for itself, good for 30 days.
class Certificate {
public:
    /// ECDSA with P-256.
    static std::shared_ptr<const Certificate> make();
    /// RSA with a key of so many bits; 0 for ECDSA. Null when there is no such key.
    static std::shared_ptr<const Certificate> make(int rsaBits);
    ~Certificate();
    Certificate(const Certificate&) = delete;
    Certificate& operator=(const Certificate&) = delete;

    const CertFingerprint& fingerprint() const { return fingerprint_; }  // SHA-256
    x509_st* x509() const { return x509_; }
    evp_pkey_st* key() const { return key_; }
    ByteBuffer der() const;

private:
    Certificate() = default;
    x509_st* x509_ = nullptr;
    evp_pkey_st* key_ = nullptr;
    CertFingerprint fingerprint_;
};

enum class DtlsRole : uint8_t { Client, Server };
enum class DtlsState : uint8_t { New, Connecting, Connected, Closed, Failed };

/// The most bytes in one DtlsConnection::send(). Up to 1150 fit any path, over
/// IPv6 and through a relay too; 1200 fit nearly all.
inline constexpr size_t kMaxDtlsData = 1200;

class DtlsConnection {
public:
    struct Callbacks {
        std::function<void(ByteView)> send;  // a datagram, to the peer
        std::function<void(ByteView)> data;  // what the peer sent, decrypted
        std::function<void(DtlsState)> state;
    };

    /// `media` asks for SRTP too.
    DtlsConnection(std::shared_ptr<const Certificate> certificate, bool media, Callbacks callbacks);
    ~DtlsConnection();
    DtlsConnection(const DtlsConnection&) = delete;
    DtlsConnection& operator=(const DtlsConnection&) = delete;

    /// The peer's certificate has to have one of `peer`. `patience` is how
    /// long an answer may take before the first retransmission.
    bool start(DtlsRole role, std::vector<CertFingerprint> peer, Micros patience, Micros now);
    void receive(ByteView datagram, Micros now);
    bool send(ByteView data);
    void tick(Micros now);
    Micros wake() const;
    void close();
    /// As if it had just been made, for another peer. This one is not told,
    /// nor is the owner. Not from inside a callback.
    void reset();

    DtlsState state() const { return state_; }
    const std::string& error() const { return error_; }  // why it Failed
    /// The peer's certificate as DER; empty before there is one.
    ByteBuffer peerCertificate() const;
    /// Its name in the standard ("TLS_ECDHE_..."), empty before it Connected.
    std::string cipher() const;
    /// Of the SRTP that was agreed on; nullopt when there is none.
    std::optional<SrtpProfile> srtpProfile() const;
    /// Our key for sending, and the peer's.
    std::optional<std::pair<SrtpKey, SrtpKey>> srtpKeys() const;

private:
    struct Hooks;  // what OpenSSL calls

    void run(Micros now);
    void handshake(Micros now);
    void read();
    void flush();
    void fail(std::string why);
    void setState(DtlsState state);

    std::shared_ptr<const Certificate> certificate_;
    bool media_;
    Callbacks callbacks_;
    std::vector<CertFingerprint> peer_;
    DtlsRole role_ = DtlsRole::Client;
    DtlsState state_ = DtlsState::New;
    std::string error_;

    ssl_ctx_st* ctx_ = nullptr;
    ssl_st* ssl_ = nullptr;
    std::deque<ByteBuffer> in_, out_;
    bool matched_ = false;  // the certificate and a fingerprint

    // OpenSSL keeps the time of a flight by the real clock. Its timer is set
    // so short that it has run out whenever tick() finds a retransmission due
    // by the time passed in; one that OpenSSL starts by itself, on finding the
    // timer run out during a read, is swallowed. It gives up at the 13th of
    // either kind, so the reads that may start one are counted too.
    Micros patience_ = 0;  // before the first retransmission
    Micros wait_ = 0;      // before the next
    Micros resendAt_ = 0;  // 0 when nothing waits for an answer
    int resent_ = 0;
    int swallowed_ = 0;
    int unripe_ = 0;
    bool resending_ = false;
    bool swallow_ = false;
    bool newFlight_ = false;
};

}  // namespace bro::net::rtc
