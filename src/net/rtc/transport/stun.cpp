#include "net/rtc/transport/stun.h"

#include "net/crypto.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace bro::net::rtc {

namespace {

constexpr uint32_t kCookie = 0x2112A442;
constexpr uint32_t kFingerprintXor = 0x5354554E;
constexpr size_t kHeader = 20;
constexpr size_t kMostAttributes = 48;
constexpr uint8_t kMappedPrefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};

constexpr std::array<uint32_t, 256> kCrcTable = [] {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int bit = 0; bit < 8; ++bit) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
    return table;
}();

uint32_t crc32(ByteView data) {
    uint32_t c = 0xFFFFFFFFu;
    for (const uint8_t b : data) c = kCrcTable[(c ^ b) & 0xFF] ^ (c >> 8);
    return ~c;
}

// What an address is XORed with: the cookie, then the transaction's id.
std::array<uint8_t, 16> addressMask(const StunId& id) {
    std::array<uint8_t, 16> mask{};
    wire::put32(mask.data(), kCookie);
    std::memcpy(mask.data() + 4, id.data(), id.size());
    return mask;
}

}  // namespace

wire::Sha1Tag wire::hmacSha1(ByteView key, ByteView data) {
    Sha1Tag tag{};
    unsigned size = 0;
    if (!HMAC(EVP_sha1(), key.data(), static_cast<int>(key.size()), data.data(), data.size(), tag.data(), &size))
        std::abort();  // OpenSSL is broken; an unkeyed tag must not leave
    return tag;
}

bool isIpv4(const NetAddress& a) { return std::memcmp(a.ip.data(), kMappedPrefix, 12) == 0; }
bool sameHost(const NetAddress& a, const NetAddress& b) { return a.ip == b.ip && a.scope == b.scope; }

StunId randomStunId() {
    StunId id;
    randomBytes(id);
    return id;
}

std::array<uint8_t, 16> longTermKey(std::string_view user, std::string_view realm, std::string_view password) {
    std::string text;
    text.append(user).append(":").append(realm).append(":").append(password);
    std::array<uint8_t, 16> key{};
    unsigned size = 0;
    // Where MD5 is switched off the key stays random, and the server refuses it.
    if (EVP_Digest(text.data(), text.size(), key.data(), &size, EVP_md5(), nullptr) != 1) randomBytes(key);
    return key;
}

// --- Reading ---

bool StunMessage::looksLike(ByteView d) {
    return d.size() >= kHeader && (d[0] & 0xC0) == 0 && wire::get32(d.data() + 4) == kCookie;
}

std::optional<StunMessage> StunMessage::parse(ByteView d) {
    if (!looksLike(d)) return std::nullopt;
    const size_t length = wire::get16(d.data() + 2);
    if (length % 4 != 0 || length + kHeader != d.size()) return std::nullopt;

    StunMessage m;
    m.bytes_.assign(d.begin(), d.end());
    const uint32_t type = wire::get16(d.data());
    m.kind_ = static_cast<StunClass>((type >> 4 & 1) | (type >> 7 & 2));
    m.method_ = static_cast<StunMethod>((type & 0xF) | (type >> 1 & 0x70) | (type >> 2 & 0xF80));
    std::memcpy(m.id_.data(), d.data() + 8, m.id_.size());

    size_t at = kHeader;
    while (at < d.size()) {
        if (d.size() - at < 4) return std::nullopt;
        const uint16_t kind = wire::get16(d.data() + at);
        const uint16_t size = wire::get16(d.data() + at + 2);
        const size_t padded = (size_t{size} + 3) & ~size_t{3};
        if (d.size() - at - 4 < padded) return std::nullopt;
        if (kind == stun::kFingerprint) {
            // Always the last.
            if (size != 4 || at + 8 != d.size()) return std::nullopt;
            if ((crc32(d.first(at)) ^ kFingerprintXor) != wire::get32(d.data() + at + 4)) return std::nullopt;
            m.fingerprint_ = true;
        } else if (m.integrityAt_ == 0) {
            // What comes after the integrity is not covered by it, and ignored.
            if (kind == stun::kMessageIntegrity) {
                if (size != 20) return std::nullopt;
                m.integrityAt_ = at;
            } else {
                if (m.attributes_.size() == kMostAttributes) return std::nullopt;
                m.attributes_.push_back({kind, size, at + 4});
            }
        }
        at += 4 + padded;
    }
    return m;
}

std::optional<ByteView> StunMessage::find(uint16_t type) const {
    for (const Attribute& a : attributes_)
        if (a.type == type) return ByteView(bytes_).subspan(a.offset, a.size);
    return std::nullopt;
}

std::optional<uint32_t> StunMessage::number32(uint16_t type) const {
    const auto v = find(type);
    if (!v || v->size() != 4) return std::nullopt;
    return wire::get32(v->data());
}

std::optional<uint64_t> StunMessage::number64(uint16_t type) const {
    const auto v = find(type);
    if (!v || v->size() != 8) return std::nullopt;
    return wire::get64(v->data());
}

std::string StunMessage::text(uint16_t type) const {
    const auto v = find(type);
    if (!v) return {};
    return std::string(v->begin(), v->end());
}

std::optional<NetAddress> StunMessage::readAddress(uint16_t type, bool xored) const {
    const auto v = find(type);
    if (!v || v->size() < 4) return std::nullopt;
    const uint8_t family = (*v)[1];
    const size_t size = family == 1 ? 4 : family == 2 ? 16 : 0;
    if (size == 0 || v->size() != 4 + size) return std::nullopt;
    const auto mask = addressMask(id_);
    NetAddress a;
    a.port = wire::get16(v->data() + 2);
    if (xored) a.port = static_cast<uint16_t>(a.port ^ (kCookie >> 16));
    if (size == 4) std::memcpy(a.ip.data(), kMappedPrefix, 12);
    uint8_t* const to = a.ip.data() + (16 - size);
    for (size_t i = 0; i < size; ++i) to[i] = static_cast<uint8_t>((*v)[4 + i] ^ (xored ? mask[i] : 0));
    return a;
}

std::optional<NetAddress> StunMessage::address(uint16_t type) const { return readAddress(type, false); }
std::optional<NetAddress> StunMessage::xorAddress(uint16_t type) const { return readAddress(type, true); }

std::optional<NetAddress> StunMessage::mapped() const {
    if (const auto a = xorAddress(stun::kXorMappedAddress)) return a;
    return address(stun::kMappedAddress);
}

int StunMessage::errorCode() const {
    const auto v = find(stun::kErrorCode);
    if (!v || v->size() < 4) return 0;
    return ((*v)[2] & 7) * 100 + (*v)[3];
}

bool StunMessage::verify(ByteView key) const {
    if (integrityAt_ == 0 || key.empty()) return false;
    // The tag was made when the integrity was the last attribute there was.
    ByteBuffer covered(bytes_.begin(), bytes_.begin() + static_cast<std::ptrdiff_t>(integrityAt_));
    wire::put16(covered.data() + 2, static_cast<uint32_t>(integrityAt_ + 24 - kHeader));
    const auto tag = wire::hmacSha1(key, covered);
    return sameBytes(tag, ByteView(bytes_).subspan(integrityAt_ + 4, tag.size()));
}

std::vector<uint16_t> StunMessage::unknownRequired() const {
    static constexpr uint16_t kKnown[] = {
        stun::kMappedAddress,    stun::kUsername,          stun::kErrorCode,          stun::kUnknownAttributes,
        stun::kChannelNumber,    stun::kLifetime,          stun::kXorPeerAddress,     stun::kData,
        stun::kRealm,            stun::kNonce,             stun::kXorRelayedAddress,  stun::kRequestedTransport,
        stun::kXorMappedAddress, stun::kPriority,          stun::kUseCandidate,
    };
    std::vector<uint16_t> unknown;
    for (const Attribute& a : attributes_)
        if (a.type < 0x8000 && std::find(std::begin(kKnown), std::end(kKnown), a.type) == std::end(kKnown))
            unknown.push_back(a.type);
    return unknown;
}

// --- Writing ---

StunWriter::StunWriter(StunClass kind, StunMethod method, const StunId& id) : id_(id) {
    const uint32_t m = static_cast<uint32_t>(method), c = static_cast<uint32_t>(kind);
    bytes_.reserve(160);
    wire::add16(bytes_, (m & 0xF) | (m & 0x70) << 1 | (m & 0xF80) << 2 | (c & 1) << 4 | (c & 2) << 7);
    wire::add16(bytes_, 0);
    wire::add32(bytes_, kCookie);
    wire::addBytes(bytes_, id);
}

StunWriter& StunWriter::add(uint16_t type, ByteView value) {
    wire::add16(bytes_, type);
    wire::add16(bytes_, static_cast<uint32_t>(value.size()));
    wire::addBytes(bytes_, value);
    while (bytes_.size() % 4 != 0) bytes_.push_back(0);
    return *this;
}

StunWriter& StunWriter::add32(uint16_t type, uint32_t value) {
    uint8_t v[4];
    wire::put32(v, value);
    return add(type, ByteView(v));
}

StunWriter& StunWriter::add64(uint16_t type, uint64_t value) {
    uint8_t v[8];
    wire::put64(v, value);
    return add(type, ByteView(v));
}

StunWriter& StunWriter::addXorAddress(uint16_t type, const NetAddress& address) {
    const auto mask = addressMask(id_);
    const bool v4 = isIpv4(address);
    const size_t size = v4 ? 4 : 16;
    uint8_t v[20] = {0, static_cast<uint8_t>(v4 ? 1 : 2)};
    wire::put16(v + 2, address.port ^ (kCookie >> 16));
    for (size_t i = 0; i < size; ++i) v[4 + i] = static_cast<uint8_t>(address.ip[16 - size + i] ^ mask[i]);
    return add(type, ByteView(v, 4 + size));
}

StunWriter& StunWriter::addError(int code, std::string_view reason) {
    ByteBuffer v = {0, 0, static_cast<uint8_t>(code / 100), static_cast<uint8_t>(code % 100)};
    wire::addBytes(v, wire::view(reason));
    return add(stun::kErrorCode, ByteView(v));
}

void StunWriter::setLength(size_t withExtra) {
    wire::put16(bytes_.data() + 2, static_cast<uint32_t>(bytes_.size() - kHeader + withExtra));
}

ByteBuffer StunWriter::finish(ByteView key, bool fingerprint) {
    if (!key.empty()) {
        setLength(24);
        const auto tag = wire::hmacSha1(key, bytes_);
        add(stun::kMessageIntegrity, ByteView(tag));
    }
    if (fingerprint) {
        setLength(8);
        add32(stun::kFingerprint, crc32(bytes_) ^ kFingerprintXor);
    }
    setLength(0);
    return std::move(bytes_);
}

}  // namespace bro::net::rtc
