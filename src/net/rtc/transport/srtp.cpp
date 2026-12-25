#include "net/rtc/transport/srtp.h"

#include "net/crypto.h"
#include "net/rtc/transport/rtp.h"

#include <openssl/crypto.h>
#include <openssl/evp.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace bro::net::rtc {

namespace {

constexpr size_t kGcmTag = 16;
constexpr size_t kRtcpHeader = 8;
constexpr size_t kIndexWord = 4;
constexpr uint32_t kEncrypted = 0x80000000u;
constexpr size_t kMostSources = 1024;

// Only when OpenSSL itself is broken. Going on would send in the clear.
void must(bool ok) {
    if (!ok) std::abort();
}

bool isGcm(SrtpProfile p) { return p == SrtpProfile::AeadAes128Gcm || p == SrtpProfile::AeadAes256Gcm; }
size_t tagSize(SrtpProfile p, bool rtcp) {
    if (isGcm(p)) return kGcmTag;
    return p == SrtpProfile::Aes128CmSha1_32 && !rtcp ? 4 : 10;
}

// The key derivation of RFC 3711, 4.3, with a derivation rate of 0.
void derive(SrtpProfile profile, const SrtpKey& master, uint8_t label, std::span<uint8_t> out) {
    uint8_t iv[16] = {};
    std::memcpy(iv, master.salt.data(), std::min<size_t>(master.salt.size(), 14));
    iv[7] ^= label;
    const std::unique_ptr<EVP_CIPHER_CTX, detail::CipherFree> ctx(EVP_CIPHER_CTX_new());
    const EVP_CIPHER* const cipher = profile == SrtpProfile::AeadAes256Gcm ? EVP_aes_256_ctr() : EVP_aes_128_ctr();
    std::fill(out.begin(), out.end(), uint8_t{0});
    int size = 0;
    must(ctx && EVP_EncryptInit_ex(ctx.get(), cipher, nullptr, master.key.data(), iv) == 1 &&
         EVP_EncryptUpdate(ctx.get(), out.data(), &size, out.data(), static_cast<int>(out.size())) == 1);
}

// AES in counter mode, which is its own inverse.
void counterMode(detail::SrtpCipher& c, uint32_t ssrc, uint64_t index, std::span<uint8_t> body) {
    uint8_t iv[16] = {};
    std::memcpy(iv, c.salt.data(), 14);
    for (int i = 0; i < 4; ++i) iv[4 + i] ^= static_cast<uint8_t>(ssrc >> (24 - 8 * i));
    for (int i = 0; i < 6; ++i) iv[8 + i] ^= static_cast<uint8_t>(index >> (40 - 8 * i));
    int size = 0;
    must(EVP_CipherInit_ex(c.ctx.get(), nullptr, nullptr, nullptr, iv, -1) == 1);
    if (!body.empty())
        must(EVP_CipherUpdate(c.ctx.get(), body.data(), &size, body.data(), static_cast<int>(body.size())) == 1);
}

// `index` is the 48 bits of RTP, or the 31 of RTCP. Of RTP, and of RTCP, they
// take the same place in the nonce.
bool startGcm(detail::SrtpCipher& c, uint32_t ssrc, uint64_t index, ByteView header, ByteView more) {
    uint8_t iv[12];
    std::memcpy(iv, c.salt.data(), 12);
    for (int i = 0; i < 4; ++i) iv[2 + i] ^= static_cast<uint8_t>(ssrc >> (24 - 8 * i));
    for (int i = 0; i < 6; ++i) iv[6 + i] ^= static_cast<uint8_t>(index >> (40 - 8 * i));
    int size = 0;
    if (EVP_CipherInit_ex(c.ctx.get(), nullptr, nullptr, nullptr, iv, -1) != 1 ||
        EVP_CipherUpdate(c.ctx.get(), nullptr, &size, header.data(), static_cast<int>(header.size())) != 1)
        return false;
    return more.empty() || EVP_CipherUpdate(c.ctx.get(), nullptr, &size, more.data(), static_cast<int>(more.size())) == 1;
}

void sealGcm(detail::SrtpCipher& c, uint32_t ssrc, uint64_t index, ByteView header, ByteView more,
             std::span<uint8_t> body, uint8_t* tag) {
    int size = 0;
    uint8_t none[16];
    must(startGcm(c, ssrc, index, header, more));
    if (!body.empty())
        must(EVP_CipherUpdate(c.ctx.get(), body.data(), &size, body.data(), static_cast<int>(body.size())) == 1);
    must(EVP_CipherFinal_ex(c.ctx.get(), none, &size) == 1 &&
         EVP_CIPHER_CTX_ctrl(c.ctx.get(), EVP_CTRL_AEAD_GET_TAG, static_cast<int>(kGcmTag), tag) == 1);
}

bool openGcm(detail::SrtpCipher& c, uint32_t ssrc, uint64_t index, ByteView header, ByteView more,
             std::span<uint8_t> body, const uint8_t* tag) {
    int size = 0;
    uint8_t none[16];
    if (!startGcm(c, ssrc, index, header, more)) return false;
    if (!body.empty() &&
        EVP_CipherUpdate(c.ctx.get(), body.data(), &size, body.data(), static_cast<int>(body.size())) != 1)
        return false;
    return EVP_CIPHER_CTX_ctrl(c.ctx.get(), EVP_CTRL_AEAD_SET_TAG, static_cast<int>(kGcmTag),
                               const_cast<uint8_t*>(tag)) == 1 &&
           EVP_CipherFinal_ex(c.ctx.get(), none, &size) == 1;
}

// The whole index of a sequence number, by what came before (RFC 3711, 3.3.1).
std::optional<uint64_t> wholeIndex(const ReplayWindow* seen, uint16_t sequence) {
    if (!seen || !seen->any()) return sequence;
    const auto step = static_cast<int16_t>(static_cast<uint16_t>(sequence - static_cast<uint16_t>(seen->highest())));
    const int64_t index = static_cast<int64_t>(seen->highest()) + step;
    if (index < 0 || index >> 48 != 0) return std::nullopt;
    return static_cast<uint64_t>(index);
}

const ReplayWindow* findSource(const std::map<uint32_t, ReplayWindow>& sources, uint32_t ssrc) {
    const auto it = sources.find(ssrc);
    return it == sources.end() ? nullptr : &it->second;
}

}  // namespace

size_t srtpKeySize(SrtpProfile p) { return p == SrtpProfile::AeadAes256Gcm ? 32 : 16; }
size_t srtpSaltSize(SrtpProfile p) { return isGcm(p) ? 12 : 14; }

bool ReplayWindow::fresh(uint64_t index) const {
    if (!any_ || index > highest_) return true;
    if (highest_ - index >= kSize) return false;
    return (bits_[index % kSize / 64] >> (index % 64) & 1) == 0;
}

void ReplayWindow::add(uint64_t index) {
    if (!any_) {
        highest_ = index;
        any_ = true;
    } else if (index > highest_) {
        if (index - highest_ >= kSize) bits_.fill(0);
        else
            for (uint64_t i = highest_ + 1; i <= index; ++i) bits_[i % kSize / 64] &= ~(uint64_t{1} << (i % 64));
        highest_ = index;
    }
    bits_[index % kSize / 64] |= uint64_t{1} << (index % 64);
}

void detail::CipherFree::operator()(evp_cipher_ctx_st* ctx) const { EVP_CIPHER_CTX_free(ctx); }

detail::SrtpCipher detail::makeSrtpCipher(SrtpProfile profile, const SrtpKey& master, bool rtcp, bool sealing) {
    must(master.key.size() == srtpKeySize(profile) && master.salt.size() == srtpSaltSize(profile));
    SrtpCipher c;
    const uint8_t first = rtcp ? 3 : 0;
    std::array<uint8_t, 32> key{};
    derive(profile, master, first, std::span(key).first(srtpKeySize(profile)));
    derive(profile, master, static_cast<uint8_t>(first + 1), c.authKey);
    derive(profile, master, static_cast<uint8_t>(first + 2), std::span(c.salt).first(srtpSaltSize(profile)));
    const EVP_CIPHER* const cipher = profile == SrtpProfile::AeadAes256Gcm   ? EVP_aes_256_gcm()
                                     : profile == SrtpProfile::AeadAes128Gcm ? EVP_aes_128_gcm()
                                                                            : EVP_aes_128_ctr();
    c.ctx.reset(EVP_CIPHER_CTX_new());
    must(c.ctx && EVP_CipherInit_ex(c.ctx.get(), cipher, nullptr, key.data(), nullptr, sealing ? 1 : 0) == 1);
    OPENSSL_cleanse(key.data(), key.size());
    return c;
}

// --- Out ---

SrtpSender::SrtpSender(SrtpProfile profile, const SrtpKey& master)
    : profile_(profile), rtp_(detail::makeSrtpCipher(profile, master, false, true)),
      rtcp_(detail::makeSrtpCipher(profile, master, true, true)) {}

bool SrtpSender::protectRtp(ByteBuffer& p) {
    const size_t header = rtpHeaderSize(p);
    if (header == 0) return false;
    const uint32_t ssrc = wire::get32(p.data() + 8);
    if (sources_.size() >= kMostSources && !sources_.contains(ssrc)) return false;
    ReplayWindow& sent = sources_[ssrc];
    const auto index = wholeIndex(&sent, wire::get16(p.data() + 2));
    if (!index || !sent.fresh(*index)) return false;
    sent.add(*index);

    const size_t size = p.size(), tag = tagSize(profile_, false);
    if (isGcm(profile_)) {
        p.resize(size + tag);
        sealGcm(rtp_, ssrc, *index, ByteView(p).first(header), {}, std::span(p).subspan(header, size - header),
                p.data() + size);
        return true;
    }
    counterMode(rtp_, ssrc, *index, std::span(p).subspan(header));
    p.resize(size + 4);
    wire::put32(p.data() + size, static_cast<uint32_t>(*index >> 16));
    const auto hash = wire::hmacSha1(rtp_.authKey, p);
    p.resize(size + tag);
    std::memcpy(p.data() + size, hash.data(), tag);
    return true;
}

bool SrtpSender::protectRtcp(ByteBuffer& p) {
    if (p.size() < kRtcpHeader || p[0] >> 6 != 2) return false;
    const uint32_t ssrc = wire::get32(p.data() + 4);
    if (rtcpIndex_.size() >= kMostSources && !rtcpIndex_.contains(ssrc)) return false;
    uint32_t& next = rtcpIndex_[ssrc];
    if (next + 1 >= kEncrypted) return false;  // the key is used up
    const uint32_t index = ++next, word = index | kEncrypted;

    const size_t size = p.size(), tag = tagSize(profile_, true);
    p.resize(size + tag + kIndexWord);
    const std::span<uint8_t> body = std::span(p).subspan(kRtcpHeader, size - kRtcpHeader);
    if (isGcm(profile_)) {
        uint8_t* const at = p.data() + size + tag;
        wire::put32(at, word);
        sealGcm(rtcp_, ssrc, index, ByteView(p).first(kRtcpHeader), ByteView(at, kIndexWord), body, p.data() + size);
        return true;
    }
    counterMode(rtcp_, ssrc, index, body);
    wire::put32(p.data() + size, word);
    const auto hash = wire::hmacSha1(rtcp_.authKey, ByteView(p).first(size + kIndexWord));
    std::memcpy(p.data() + size + kIndexWord, hash.data(), tag);
    return true;
}

// --- In ---

SrtpReceiver::SrtpReceiver(SrtpProfile profile, const SrtpKey& master)
    : profile_(profile), rtp_(detail::makeSrtpCipher(profile, master, false, false)),
      rtcp_(detail::makeSrtpCipher(profile, master, true, false)) {}

bool SrtpReceiver::unprotectRtp(ByteBuffer& p) {
    const size_t header = rtpHeaderSize(p), tag = tagSize(profile_, false);
    if (header == 0 || p.size() < header + tag) return false;
    const uint32_t ssrc = wire::get32(p.data() + 8);
    const ReplayWindow* const seen = findSource(sources_, ssrc);
    if (!seen && sources_.size() >= kMostSources) return false;
    const auto index = wholeIndex(seen, wire::get16(p.data() + 2));
    if (!index || (seen && !seen->fresh(*index))) return false;

    const size_t size = p.size() - tag;
    const std::span<uint8_t> body = std::span(p).subspan(header, size - header);
    if (isGcm(profile_)) {
        if (!openGcm(rtp_, ssrc, *index, ByteView(p).first(header), {}, body, p.data() + size)) return false;
    } else {
        std::array<uint8_t, 10> theirs{};
        std::memcpy(theirs.data(), p.data() + size, tag);
        wire::put32(p.data() + size, static_cast<uint32_t>(*index >> 16));  // the tag has 4 bytes at least
        const auto ours = wire::hmacSha1(rtp_.authKey, ByteView(p).first(size + 4));
        if (!sameBytes(ByteView(theirs).first(tag), ByteView(ours).first(tag))) return false;
        counterMode(rtp_, ssrc, *index, body);
    }
    sources_[ssrc].add(*index);
    p.resize(size);
    return true;
}

bool SrtpReceiver::unprotectRtcp(ByteBuffer& p) {
    const size_t tag = tagSize(profile_, true);
    if (p.size() < kRtcpHeader + kIndexWord + tag || p[0] >> 6 != 2) return false;
    const uint32_t ssrc = wire::get32(p.data() + 4);
    const size_t size = p.size() - tag - kIndexWord;
    const size_t wordAt = isGcm(profile_) ? size + tag : size;
    const uint32_t word = wire::get32(p.data() + wordAt);
    const uint32_t index = word & ~kEncrypted;
    const ReplayWindow* const seen = findSource(rtcpSources_, ssrc);
    if (!(word & kEncrypted) || (seen && !seen->fresh(index)) || (!seen && rtcpSources_.size() >= kMostSources))
        return false;

    const std::span<uint8_t> body = std::span(p).subspan(kRtcpHeader, size - kRtcpHeader);
    if (isGcm(profile_)) {
        if (!openGcm(rtcp_, ssrc, index, ByteView(p).first(kRtcpHeader), ByteView(p).subspan(wordAt, kIndexWord), body,
                     p.data() + size))
            return false;
    } else {
        const auto ours = wire::hmacSha1(rtcp_.authKey, ByteView(p).first(size + kIndexWord));
        if (!sameBytes(ByteView(p).subspan(size + kIndexWord, tag), ByteView(ours).first(tag))) return false;
        counterMode(rtcp_, ssrc, index, body);
    }
    rtcpSources_[ssrc].add(index);
    p.resize(size);
    return true;
}

}  // namespace bro::net::rtc
