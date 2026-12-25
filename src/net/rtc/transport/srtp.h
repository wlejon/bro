#pragma once
// Encrypted RTP and RTCP (RFC 3711, and RFC 7714 for GCM). The keys come from
// the DTLS handshake (RFC 5764); all ciphers and hashes are OpenSSL's.

#include "net/rtc/transport/wire.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>

struct evp_cipher_ctx_st;

namespace bro::net::rtc {

/// By their numbers in DTLS.
enum class SrtpProfile : uint16_t {
    Aes128CmSha1_80 = 0x0001,
    Aes128CmSha1_32 = 0x0002,
    AeadAes128Gcm = 0x0007,
    AeadAes256Gcm = 0x0008,
};
size_t srtpKeySize(SrtpProfile profile);
size_t srtpSaltSize(SrtpProfile profile);

/// The master key of one direction.
struct SrtpKey {
    ByteBuffer key, salt;
};

/// Which packets of a source have been seen: the last 1024.
class ReplayWindow {
public:
    bool fresh(uint64_t index) const;
    void add(uint64_t index);
    bool any() const { return any_; }
    uint64_t highest() const { return highest_; }

private:
    static constexpr uint64_t kSize = 1024;
    std::array<uint64_t, kSize / 64> bits_{};
    uint64_t highest_ = 0;
    bool any_ = false;
};

namespace detail {
struct CipherFree {
    void operator()(evp_cipher_ctx_st* ctx) const;
};
/// The session keys of RTP or of RTCP.
struct SrtpCipher {
    std::unique_ptr<evp_cipher_ctx_st, CipherFree> ctx;
    std::array<uint8_t, 14> salt{};
    std::array<uint8_t, 20> authKey{};
};
SrtpCipher makeSrtpCipher(SrtpProfile profile, const SrtpKey& master, bool rtcp, bool sealing);
}  // namespace detail

/// Encrypts what goes out.
class SrtpSender {
public:
    SrtpSender(SrtpProfile profile, const SrtpKey& master);
    /// Turns the packet into its encrypted form. False when it is malformed,
    /// or its number was used before: a packet is sent again as it was
    /// encrypted the first time.
    bool protectRtp(ByteBuffer& packet);
    bool protectRtcp(ByteBuffer& packet);

private:
    SrtpProfile profile_;
    detail::SrtpCipher rtp_, rtcp_;
    std::map<uint32_t, ReplayWindow> sources_;
    std::map<uint32_t, uint32_t> rtcpIndex_;
};

/// Checks and decrypts what comes in.
class SrtpReceiver {
public:
    SrtpReceiver(SrtpProfile profile, const SrtpKey& master);
    /// Turns the packet back. False, with `packet` spoiled, when it is not
    /// genuine or has come before.
    bool unprotectRtp(ByteBuffer& packet);
    bool unprotectRtcp(ByteBuffer& packet);

private:
    SrtpProfile profile_;
    detail::SrtpCipher rtp_, rtcp_;
    std::map<uint32_t, ReplayWindow> sources_, rtcpSources_;
};

}  // namespace bro::net::rtc
