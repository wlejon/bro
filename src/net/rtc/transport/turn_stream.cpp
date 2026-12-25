#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif

#include "net/rtc/transport/turn_stream.h"

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509_vfy.h>

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace bro::net::rtc {

namespace {

constexpr size_t kMostWaiting = 256 * 1024;  // bytes that the connection has not taken
constexpr size_t kMostEarly = 32;            // messages before there is one
constexpr size_t kLongest = 65535 + 20;

void must(bool ok) {
    if (!ok) std::abort();  // out of memory, or OpenSSL is broken
}

std::string lastError(const char* otherwise) {
    const unsigned long code = ERR_peek_last_error();
    if (code == 0) return otherwise;
    char text[256];
    ERR_error_string_n(code, text, sizeof text);
    return text;
}

/// The certificates this system trusts.
void trustSystem(SSL_CTX* ctx) {
#ifdef _WIN32
    SSL_CTX_load_verify_store(ctx, "org.openssl.winstore://");
#elif defined(__APPLE__)
    SSL_CTX_load_verify_file(ctx, "/etc/ssl/cert.pem");
#else
    SSL_CTX_set_default_verify_paths(ctx);
    // (Where the OpenSSL that is built in looks need not be where the
    // distribution keeps them.)
    for (const char* file : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/ca-bundle.pem"})
        if (SSL_CTX_load_verify_file(ctx, file) == 1) break;
#endif
    ERR_clear_error();
}

void trust(SSL_CTX* ctx, const std::string& pem) {
    BIO* const bio = BIO_new_mem_buf(pem.data(), static_cast<int>(pem.size()));
    must(bio);
    while (X509* const x509 = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr)) {
        X509_STORE_add_cert(SSL_CTX_get_cert_store(ctx), x509);
        X509_free(x509);
    }
    BIO_free(bio);
    ERR_clear_error();
}

SSL_CTX* makeContext() {
    SSL_CTX* const ctx = SSL_CTX_new(TLS_client_method());
    must(ctx && SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION) == 1);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
    return ctx;
}

/// The system's are read once.
SSL_CTX* systemContext() {
    static SSL_CTX* const ctx = [] {
        SSL_CTX* const c = makeContext();
        trustSystem(c);
        return c;
    }();
    return ctx;
}

}  // namespace

struct TurnStream::Tls {
    SSL* ssl = nullptr;
    BIO* in = nullptr;   // both are the SSL's
    BIO* out = nullptr;

    explicit Tls(const TurnTls& config) {
        ERR_clear_error();
        SSL_CTX* own = nullptr;
        if (!config.roots.empty()) {
            own = makeContext();
            trust(own, config.roots);
        }
        ssl = SSL_new(own ? own : systemContext());
        SSL_CTX_free(own);  // the SSL has its own reference
        in = BIO_new(BIO_s_mem());
        out = BIO_new(BIO_s_mem());
        must(ssl && in && out);
        BIO_set_mem_eof_return(in, -1);
        SSL_set_bio(ssl, in, out);
        SSL_set_connect_state(ssl);
        std::string host = config.host;
        if (host.size() > 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
        if (X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host.c_str()) != 1) {
            ERR_clear_error();
            must(SSL_set1_host(ssl, host.c_str()) == 1);
            SSL_set_tlsext_host_name(ssl, host.c_str());
        }
    }
    ~Tls() { SSL_free(ssl); }
};

TurnStream::TurnStream() : ready_(true) {}

TurnStream::TurnStream(const TurnTls& tls) : tls_(std::make_unique<Tls>(tls)) {
    if (tls.host.empty()) error_ = "a server over TLS needs a name";
    else run();
}

TurnStream::~TurnStream() = default;

void TurnStream::send(ByteView message) {
    if (broken() || message.size() < 4 || out_.size() > kMostWaiting) return;
    ByteBuffer whole(message.begin(), message.end());
    whole.resize((whole.size() + 3) / 4 * 4, 0);  // ChannelData is filled up
    if (!ready_) {
        // A request that is sent again while there is no answer to be had.
        if (early_.size() < kMostEarly && std::find(early_.begin(), early_.end(), whole) == early_.end())
            early_.push_back(std::move(whole));
        return;
    }
    if (!tls_) {
        wire::addBytes(out_, whole);
        return;
    }
    ERR_clear_error();
    if (SSL_write(tls_->ssl, whole.data(), static_cast<int>(whole.size())) <= 0) error_ = lastError("TLS did not take a message");
    run();
}

void TurnStream::receive(ByteView bytes) {
    if (broken()) return;
    if (!tls_) {
        split(bytes);
        return;
    }
    if (!bytes.empty()) BIO_write(tls_->in, bytes.data(), static_cast<int>(bytes.size()));
    run();
}

// Goes on with TLS as far as what came allows.
void TurnStream::run() {
    if (!ready_ && !broken()) {
        ERR_clear_error();
        const int result = SSL_do_handshake(tls_->ssl);
        if (result == 1) {
            ready_ = true;
        } else if (const int why = SSL_get_error(tls_->ssl, result); why != SSL_ERROR_WANT_READ && why != SSL_ERROR_WANT_WRITE) {
            const long verified = SSL_get_verify_result(tls_->ssl);
            error_ = verified != X509_V_OK ? X509_verify_cert_error_string(verified) : lastError("the TLS handshake was broken off");
        }
    }
    if (ready_ && !broken()) {
        for (const ByteBuffer& m : std::exchange(early_, {})) {
            ERR_clear_error();
            SSL_write(tls_->ssl, m.data(), static_cast<int>(m.size()));
        }
        uint8_t plain[4096];
        for (;;) {
            ERR_clear_error();
            const int n = SSL_read(tls_->ssl, plain, sizeof plain);
            if (n > 0) {
                split(ByteView(plain, static_cast<size_t>(n)));
                continue;
            }
            const int why = SSL_get_error(tls_->ssl, n);
            if (why != SSL_ERROR_WANT_READ && why != SSL_ERROR_WANT_WRITE && !broken()) error_ = lastError("the server closed TLS");
            break;
        }
    }
    uint8_t sealed[4096];
    for (int n; (n = BIO_read(tls_->out, sealed, sizeof sealed)) > 0;)
        wire::addBytes(out_, ByteView(sealed, static_cast<size_t>(n)));
}

void TurnStream::split(ByteView plain) {
    wire::addBytes(partial_, plain);
    size_t at = 0;
    while (partial_.size() - at >= 4) {
        const uint8_t* const p = partial_.data() + at;
        const size_t length = wire::get16(p + 2);
        size_t size, filled;
        if ((p[0] & 0xC0) == 0) {
            size = filled = 20 + length;
        } else if ((p[0] & 0xC0) == 0x40) {
            size = 4 + length;
            filled = (size + 3) / 4 * 4;
        } else {
            error_ = "the server sent something that is not TURN";
            break;
        }
        if (filled > kLongest) {
            error_ = "the server sent a message that is too long";
            break;
        }
        if (partial_.size() - at < filled) break;
        messages_.emplace_back(p, p + size);
        at += filled;
    }
    partial_.erase(partial_.begin(), partial_.begin() + static_cast<std::ptrdiff_t>(at));
}

std::vector<ByteBuffer> TurnStream::messages() { return std::exchange(messages_, {}); }

}  // namespace bro::net::rtc
