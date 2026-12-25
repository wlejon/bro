#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "net/rtc/transport/dtls.h"

#include "net/crypto.h"

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace bro::net::rtc {

namespace {

constexpr long kMtu = 1200;
constexpr size_t kMostWaiting = 32;       // datagrams that came and were not read
constexpr unsigned kTimer = 15'500;       // µs; OpenSSL takes the last 15 ms of one as run out
constexpr int kMostSwallowed = 4;
constexpr int kMostResent = 7;
constexpr int kMostUnripe = 20'000;
constexpr Micros kLongestWait = 3'000'000;
constexpr Micros kNever = std::numeric_limits<Micros>::max();

constexpr char kCiphers[] =
    "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:"
    "ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305:"
    "ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384";
constexpr char kSrtpProfiles[] =
    "SRTP_AEAD_AES_128_GCM:SRTP_AEAD_AES_256_GCM:SRTP_AES128_CM_SHA1_80:SRTP_AES128_CM_SHA1_32";

void must(bool ok) {
    if (!ok) std::abort();  // out of memory, or OpenSSL is broken
}

const EVP_MD* hashOf(std::string_view algorithm) {
    if (algorithm == "sha-256") return EVP_sha256();
    if (algorithm == "sha-384") return EVP_sha384();
    if (algorithm == "sha-512") return EVP_sha512();
    return nullptr;
}

ByteBuffer digestOf(const X509* x509, const EVP_MD* hash) {
    ByteBuffer digest(EVP_MAX_MD_SIZE);
    unsigned size = 0;
    if (X509_digest(x509, hash, digest.data(), &size) != 1) size = 0;
    digest.resize(size);
    return digest;
}

/// Empty for none.
ByteBuffer derOf(const X509* x509) {
    ByteBuffer der;
    const int size = x509 ? i2d_X509(x509, nullptr) : 0;
    if (size <= 0) return der;
    der.resize(static_cast<size_t>(size));
    unsigned char* to = der.data();
    if (i2d_X509(x509, &to) != size) der.clear();
    return der;
}

int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The records of a datagram without those that are encrypted and too short to
// be so. DTLS passes over a record that does not decrypt, but OpenSSL breaks
// the connection off when there is no room in one for the nonce and the tag,
// and anybody can send that.
ByteBuffer wholeRecords(ByteView datagram, size_t shortest) {
    constexpr size_t kHeader = 13;
    ByteBuffer kept;
    while (datagram.size() >= kHeader) {
        const size_t length = static_cast<size_t>(datagram[11]) << 8 | datagram[12];
        if (length > datagram.size() - kHeader) break;
        const bool encrypted = datagram[3] != 0 || datagram[4] != 0;  // of a later epoch than the first
        const ByteView record = datagram.first(kHeader + length);
        if (length > 0 && (!encrypted || length >= shortest)) kept.insert(kept.end(), record.begin(), record.end());
        datagram = datagram.subspan(kHeader + length);
    }
    return kept;
}

std::string lastError() {
    const unsigned long code = ERR_peek_last_error();
    if (code == 0) return "the handshake was broken off";
    char text[256];
    ERR_error_string_n(code, text, sizeof text);
    return text;
}

}  // namespace

// --- Certificates ---

std::string CertFingerprint::toString() const {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string text = algorithm;
    char before = ' ';
    for (const uint8_t b : digest) {
        text.push_back(before);
        text.push_back(kHex[b >> 4]);
        text.push_back(kHex[b & 15]);
        before = ':';
    }
    return text;
}

std::optional<CertFingerprint> CertFingerprint::parse(std::string_view text) {
    const size_t space = text.find(' ');
    if (space == std::string_view::npos || text.size() > 512) return std::nullopt;
    CertFingerprint f;
    for (const char c : text.substr(0, space)) f.algorithm.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c);
    const EVP_MD* const hash = hashOf(f.algorithm);
    if (!hash) return std::nullopt;
    text.remove_prefix(space + 1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\r' || text.back() == '\n')) text.remove_suffix(1);
    if (text.size() % 3 != 2) return std::nullopt;
    for (size_t i = 0; i < text.size(); i += 3) {
        const int high = hexDigit(text[i]), low = hexDigit(text[i + 1]);
        if (high < 0 || low < 0 || (i + 2 < text.size() && text[i + 2] != ':')) return std::nullopt;
        f.digest.push_back(static_cast<uint8_t>(high << 4 | low));
    }
    if (f.digest.size() != static_cast<size_t>(EVP_MD_get_size(hash))) return std::nullopt;
    return f;
}

std::shared_ptr<const Certificate> Certificate::make() { return make(0); }

std::shared_ptr<const Certificate> Certificate::make(int rsaBits) {
    std::shared_ptr<Certificate> c(new Certificate());
    if (rsaBits > 0) {
        c->key_ = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<size_t>(rsaBits));
        if (!c->key_) return nullptr;
    } else {
        c->key_ = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", "P-256");
    }
    c->x509_ = X509_new();
    must(c->key_ && c->x509_);
    uint64_t serial = 0;
    randomBytes({reinterpret_cast<uint8_t*>(&serial), sizeof serial});
    // The name says nothing about whose it is.
    X509_NAME* const name = X509_NAME_new();
    const unsigned char common[] = "WebRTC";
    must(name && X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, common, -1, -1, 0) == 1 &&
         X509_set_version(c->x509_, 2) == 1 &&
         ASN1_INTEGER_set_uint64(X509_get_serialNumber(c->x509_), serial >> 1 | 1) == 1 &&
         X509_gmtime_adj(X509_getm_notBefore(c->x509_), -24 * 3600) &&
         X509_gmtime_adj(X509_getm_notAfter(c->x509_), 30 * 24 * 3600) &&
         X509_set_subject_name(c->x509_, name) == 1 && X509_set_issuer_name(c->x509_, name) == 1 &&
         X509_set_pubkey(c->x509_, c->key_) == 1 && X509_sign(c->x509_, c->key_, EVP_sha256()) > 0);
    X509_NAME_free(name);
    c->fingerprint_ = {"sha-256", digestOf(c->x509_, EVP_sha256())};
    return c;
}

Certificate::~Certificate() {
    X509_free(x509_);
    EVP_PKEY_free(key_);
}

ByteBuffer Certificate::der() const { return derOf(x509_); }

// --- What OpenSSL calls ---

struct DtlsConnection::Hooks {
    static DtlsConnection& of(BIO* bio) { return *static_cast<DtlsConnection*>(BIO_get_data(bio)); }

    // Each write is one datagram: OpenSSL gathers those of a flight itself.
    static int write(BIO* bio, const char* data, int size) {
        BIO_clear_retry_flags(bio);
        if (size <= 0) return 0;
        DtlsConnection& c = of(bio);
        const auto* const bytes = reinterpret_cast<const uint8_t*>(data);
        if (!c.swallow_) c.out_.emplace_back(bytes, bytes + size);
        return size;
    }
    static int read(BIO* bio, char* data, int size) {
        BIO_clear_retry_flags(bio);
        DtlsConnection& c = of(bio);
        if (size <= 0) return 0;
        if (c.in_.empty()) {
            BIO_set_retry_read(bio);
            return -1;
        }
        const ByteBuffer d = std::move(c.in_.front());
        c.in_.pop_front();
        const size_t n = std::min(d.size(), static_cast<size_t>(size));
        std::memcpy(data, d.data(), n);
        return static_cast<int>(n);
    }
    static long control(BIO*, int what, long, void*) { return what == BIO_CTRL_FLUSH ? 1 : 0; }

    static const BIO_METHOD* method() {
        static BIO_METHOD* const made = [] {
            BIO_METHOD* const m = BIO_meth_new(BIO_get_new_index() | BIO_TYPE_SOURCE_SINK, "bro rtc datagrams");
            must(m && BIO_meth_set_write(m, write) == 1 && BIO_meth_set_read(m, read) == 1 &&
                 BIO_meth_set_ctrl(m, control) == 1);
            return m;
        }();
        return made;
    }

    // `last` is 0 for a new flight, and for a retransmission the time that ran out.
    static unsigned timer(SSL* ssl, unsigned last) {
        DtlsConnection& c = *static_cast<DtlsConnection*>(SSL_get_app_data(ssl));
        if (last == 0) {
            c.newFlight_ = true;
        } else if (!c.resending_) {
            c.swallow_ = true;
            ++c.swallowed_;
        }
        return kTimer;
    }

    static int verify(X509_STORE_CTX* store, void* arg) {
        DtlsConnection& c = *static_cast<DtlsConnection*>(arg);
        const X509* const x509 = X509_STORE_CTX_get0_cert(store);
        c.matched_ = x509 && std::any_of(c.peer_.begin(), c.peer_.end(), [&](const CertFingerprint& f) {
            const EVP_MD* const hash = hashOf(f.algorithm);
            return hash && !f.digest.empty() && sameBytes(digestOf(x509, hash), f.digest);
        });
        X509_STORE_CTX_set_error(store, c.matched_ ? X509_V_OK : X509_V_ERR_CERT_REJECTED);
        return c.matched_ ? 1 : 0;
    }
};

// --- The connection ---

DtlsConnection::DtlsConnection(std::shared_ptr<const Certificate> certificate, bool media, Callbacks callbacks)
    : certificate_(std::move(certificate)), media_(media), callbacks_(std::move(callbacks)) {}

DtlsConnection::~DtlsConnection() {
    SSL_free(ssl_);
    SSL_CTX_free(ctx_);
}

bool DtlsConnection::start(DtlsRole role, std::vector<CertFingerprint> peer, Micros patience, Micros now) {
    if (state_ != DtlsState::New || peer.empty() || !certificate_) return false;
    peer_ = std::move(peer);
    role_ = role;
    patience_ = std::clamp<Micros>(patience, 50'000, 1'000'000);

    ctx_ = SSL_CTX_new(DTLS_method());
    must(ctx_ && SSL_CTX_set_min_proto_version(ctx_, DTLS1_2_VERSION) == 1 &&
         SSL_CTX_set_max_proto_version(ctx_, DTLS1_2_VERSION) == 1 && SSL_CTX_set_cipher_list(ctx_, kCiphers) == 1 &&
         SSL_CTX_set1_groups_list(ctx_, "X25519:P-256:P-384") == 1 &&
         SSL_CTX_use_certificate(ctx_, certificate_->x509()) == 1 &&
         SSL_CTX_use_PrivateKey(ctx_, certificate_->key()) == 1);
    // This one says 0 for yes.
    if (media_) must(SSL_CTX_set_tlsext_use_srtp(ctx_, kSrtpProfiles) == 0);
    SSL_CTX_set_options(ctx_, SSL_OP_NO_QUERY_MTU | SSL_OP_NO_TICKET | SSL_OP_NO_RENEGOTIATION | SSL_OP_NO_COMPRESSION);
    SSL_CTX_set_session_cache_mode(ctx_, SSL_SESS_CACHE_OFF);
    SSL_CTX_set_read_ahead(ctx_, 1);
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
    SSL_CTX_set_cert_verify_callback(ctx_, &Hooks::verify, this);

    ssl_ = SSL_new(ctx_);
    BIO* const bio = BIO_new(Hooks::method());
    must(ssl_ && bio);
    BIO_set_data(bio, this);
    BIO_set_init(bio, 1);
    SSL_set_bio(ssl_, bio, bio);  // which takes the one reference for both
    SSL_set_app_data(ssl_, this);
    SSL_set_mtu(ssl_, kMtu);
    DTLS_set_timer_cb(ssl_, &Hooks::timer);
    if (role == DtlsRole::Client) SSL_set_connect_state(ssl_);
    else SSL_set_accept_state(ssl_);
    setState(DtlsState::Connecting);
    run(now);
    return true;
}

void DtlsConnection::receive(ByteView datagram, Micros now) {
    if (state_ == DtlsState::Closed || state_ == DtlsState::Failed || datagram.empty()) return;
    // More than this at once is a flood; DTLS sends again what it needs.
    if (in_.size() >= kMostWaiting) return;
    const SSL_CIPHER* const cipher = ssl_ ? SSL_get_current_cipher(ssl_) : nullptr;
    const bool chacha = cipher && SSL_CIPHER_get_cipher_nid(cipher) == NID_chacha20_poly1305;
    ByteBuffer records = wholeRecords(datagram, chacha ? 17 : 25);  // the tag, GCM's nonce, and something
    if (records.empty()) return;
    in_.push_back(std::move(records));
    if (state_ == DtlsState::New) return;
    if (state_ == DtlsState::Connecting && swallowed_ >= kMostSwallowed && resendAt_ != 0 && now < resendAt_)
        return;  // it is read with the next retransmission
    run(now);
}

void DtlsConnection::run(Micros now) {
    if (state_ == DtlsState::Connecting) handshake(now);
    if (state_ == DtlsState::Connected) read();
}

void DtlsConnection::handshake(Micros now) {
    ERR_clear_error();
    const int result = SSL_do_handshake(ssl_);
    const int why = result == 1 ? SSL_ERROR_NONE : SSL_get_error(ssl_, result);
    swallow_ = false;
    if (newFlight_) {
        newFlight_ = false;
        swallowed_ = resent_ = unripe_ = 0;
        wait_ = patience_;
        resendAt_ = now + wait_;
    }
    if (result == 1) {
        resendAt_ = 0;
        flush();
        if (state_ != DtlsState::Connecting) return;
        if (!matched_) return fail("the peer's certificate was not checked");
        setState(DtlsState::Connected);
        return;
    }
    if (why != SSL_ERROR_WANT_READ && why != SSL_ERROR_WANT_WRITE) {
        const std::string text = lastError();
        flush();  // the alert
        fail(text);
        return;
    }
    flush();
}

void DtlsConnection::read() {
    std::vector<ByteBuffer> got;
    bool closed = false;
    std::string broken;
    ByteBuffer into(SSL3_RT_MAX_PLAIN_LENGTH);
    for (;;) {
        ERR_clear_error();
        const int n = SSL_read(ssl_, into.data(), static_cast<int>(into.size()));
        if (n > 0) {
            got.emplace_back(into.begin(), into.begin() + n);
            continue;
        }
        const int why = SSL_get_error(ssl_, n);
        if (why == SSL_ERROR_WANT_READ || why == SSL_ERROR_WANT_WRITE) break;
        if (why == SSL_ERROR_ZERO_RETURN) closed = true;
        else broken = lastError();
        break;
    }
    swallow_ = newFlight_ = false;
    flush();
    for (const ByteBuffer& d : got) {
        if (state_ != DtlsState::Connected) return;
        if (callbacks_.data) callbacks_.data(d);
    }
    if (closed) close();
    else if (!broken.empty()) fail(broken);
}

bool DtlsConnection::send(ByteView data) {
    if (state_ != DtlsState::Connected || data.empty() || data.size() > kMaxDtlsData) return false;
    ERR_clear_error();
    const int n = SSL_write(ssl_, data.data(), static_cast<int>(data.size()));
    flush();
    return n == static_cast<int>(data.size());
}

void DtlsConnection::tick(Micros now) {
    if (state_ != DtlsState::Connecting || resendAt_ == 0 || now < resendAt_) return;
    if (resent_ >= kMostResent) return fail("the peer did not answer");
    ERR_clear_error();
    resending_ = true;
    const long result = DTLSv1_handle_timeout(ssl_);
    resending_ = false;
    if (result < 0) return fail(lastError());
    if (result == 0) {
        // The real clock is behind the one passed in, or there is nothing to
        // send again.
        resendAt_ = ++unripe_ < kMostUnripe ? now + 1'000 : 0;
    } else {
        ++resent_;
        wait_ = std::min(wait_ * 2, kLongestWait);
        resendAt_ = now + wait_;
    }
    flush();
    if (!in_.empty()) run(now);
}

Micros DtlsConnection::wake() const {
    return state_ == DtlsState::Connecting && resendAt_ != 0 ? resendAt_ : kNever;
}

void DtlsConnection::close() {
    if (state_ == DtlsState::Closed || state_ == DtlsState::Failed) return;
    if (state_ == DtlsState::Connected) {
        ERR_clear_error();
        (void)SSL_shutdown(ssl_);
        flush();
    }
    setState(DtlsState::Closed);
}

void DtlsConnection::reset() {
    SSL_free(ssl_);
    SSL_CTX_free(ctx_);
    ssl_ = nullptr;
    ctx_ = nullptr;
    state_ = DtlsState::New;
    error_.clear();
    peer_.clear();
    in_.clear();
    out_.clear();
    patience_ = wait_ = resendAt_ = 0;
    resent_ = swallowed_ = unripe_ = 0;
    matched_ = resending_ = swallow_ = newFlight_ = false;
}

void DtlsConnection::flush() {
    while (!out_.empty()) {
        const ByteBuffer d = std::move(out_.front());
        out_.pop_front();
        if (callbacks_.send) callbacks_.send(d);
    }
}

void DtlsConnection::fail(std::string why) {
    error_ = std::move(why);
    setState(DtlsState::Failed);
}

void DtlsConnection::setState(DtlsState state) {
    if (state_ == state) return;
    state_ = state;
    if (callbacks_.state) callbacks_.state(state);
}

ByteBuffer DtlsConnection::peerCertificate() const { return derOf(ssl_ ? SSL_get0_peer_certificate(ssl_) : nullptr); }

std::string DtlsConnection::cipher() const {
    const SSL_CIPHER* const chosen = state_ == DtlsState::Connected ? SSL_get_current_cipher(ssl_) : nullptr;
    const char* const name = chosen ? SSL_CIPHER_standard_name(chosen) : nullptr;
    return name ? name : "";
}

std::optional<SrtpProfile> DtlsConnection::srtpProfile() const {
    if (state_ != DtlsState::Connected) return std::nullopt;
    const SRTP_PROTECTION_PROFILE* const chosen = SSL_get_selected_srtp_profile(ssl_);
    if (!chosen) return std::nullopt;
    const auto profile = static_cast<SrtpProfile>(chosen->id);
    switch (profile) {
        case SrtpProfile::Aes128CmSha1_80:
        case SrtpProfile::Aes128CmSha1_32:
        case SrtpProfile::AeadAes128Gcm:
        case SrtpProfile::AeadAes256Gcm: return profile;
    }
    return std::nullopt;
}

std::optional<std::pair<SrtpKey, SrtpKey>> DtlsConnection::srtpKeys() const {
    const auto profile = srtpProfile();
    if (!profile) return std::nullopt;
    const size_t key = srtpKeySize(*profile), salt = srtpSaltSize(*profile);
    ByteBuffer all(2 * (key + salt));
    static constexpr char kLabel[] = "EXTRACTOR-dtls_srtp";
    if (SSL_export_keying_material(ssl_, all.data(), all.size(), kLabel, sizeof kLabel - 1, nullptr, 0, 0) != 1)
        return std::nullopt;
    // Both keys, the client's first, and then both salts.
    const auto part = [&](size_t at, size_t size) {
        const auto from = all.begin() + static_cast<std::ptrdiff_t>(at);
        return ByteBuffer(from, from + static_cast<std::ptrdiff_t>(size));
    };
    SrtpKey client{part(0, key), part(2 * key, salt)};
    SrtpKey server{part(key, key), part(2 * key + salt, salt)};
    OPENSSL_cleanse(all.data(), all.size());
    if (role_ == DtlsRole::Client) return std::pair{std::move(client), std::move(server)};
    return std::pair{std::move(server), std::move(client)};
}

}  // namespace bro::net::rtc
