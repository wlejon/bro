#include "net/crypto.h"

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/kdf.h>
#include <openssl/params.h>
#include <openssl/rand.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <utility>

namespace bro::net {

namespace {

using Key = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
using KeyCtx = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;

// Only when OpenSSL itself is broken or out of memory. Going on would mean
// sending in the clear or with a key that is not random.
void must(bool ok) {
    if (!ok) std::abort();
}

void expand(std::span<const uint8_t> secret, std::span<const uint8_t> salt, const char* label, std::span<uint8_t> out) {
    static EVP_KDF* kdf = EVP_KDF_fetch(nullptr, "HKDF", nullptr);
    must(kdf);
    std::unique_ptr<EVP_KDF_CTX, decltype(&EVP_KDF_CTX_free)> ctx(EVP_KDF_CTX_new(kdf), EVP_KDF_CTX_free);
    must(ctx != nullptr);
    char digest[] = "SHA256";
    const OSSL_PARAM params[] = {
        OSSL_PARAM_construct_utf8_string(OSSL_KDF_PARAM_DIGEST, digest, 0),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_KEY, const_cast<uint8_t*>(secret.data()), secret.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_SALT, const_cast<uint8_t*>(salt.data()), salt.size()),
        OSSL_PARAM_construct_octet_string(OSSL_KDF_PARAM_INFO, const_cast<char*>(label), std::strlen(label)),
        OSSL_PARAM_construct_end(),
    };
    must(EVP_KDF_derive(ctx.get(), out.data(), out.size(), params) == 1);
}

}  // namespace

void randomBytes(std::span<uint8_t> out) { must(RAND_bytes(out.data(), static_cast<int>(out.size())) == 1); }

uint32_t randomId() {
    uint32_t id = 0;
    while (id == 0) randomBytes({reinterpret_cast<uint8_t*>(&id), sizeof id});
    return id;
}

Bytes32 hmacSha256(const Bytes32& key, std::span<const uint8_t> data) {
    Bytes32 out;
    unsigned size = 0;
    must(HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()), data.data(), data.size(), out.data(), &size));
    return out;
}

bool sameBytes(std::span<const uint8_t> a, std::span<const uint8_t> b) {
    return a.size() == b.size() && CRYPTO_memcmp(a.data(), b.data(), a.size()) == 0;
}

KeyPair KeyPair::make() {
    KeyPair pair;
    const Key key(EVP_PKEY_Q_keygen(nullptr, nullptr, "X25519"), EVP_PKEY_free);
    must(key != nullptr);
    size_t size = pair.secret.size();
    must(EVP_PKEY_get_raw_private_key(key.get(), pair.secret.data(), &size) == 1);
    size = pair.open.size();
    must(EVP_PKEY_get_raw_public_key(key.get(), pair.open.data(), &size) == 1);
    return pair;
}

bool makeSessionKeys(const KeyPair& ours, const Bytes32& theirs, std::span<const uint8_t> transcript,
                     SessionKeys& out) {
    const Key own(EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, ours.secret.data(), ours.secret.size()),
                  EVP_PKEY_free);
    const Key peer(EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, theirs.data(), theirs.size()), EVP_PKEY_free);
    if (!own || !peer) return false;
    const KeyCtx ctx(EVP_PKEY_CTX_new(own.get(), nullptr), EVP_PKEY_CTX_free);
    Bytes32 shared;
    size_t size = shared.size();
    // The derivation refuses a key that would give an all-zero secret.
    if (!ctx || EVP_PKEY_derive_init(ctx.get()) != 1 || EVP_PKEY_derive_set_peer(ctx.get(), peer.get()) != 1 ||
        EVP_PKEY_derive(ctx.get(), shared.data(), &size) != 1)
        return false;

    Bytes32 salt;
    unsigned digest = 0;
    must(EVP_Digest(transcript.data(), transcript.size(), salt.data(), &digest, EVP_sha256(), nullptr) == 1);
    expand(shared, salt, "bro net 1 to server key", out.toServer.key);
    expand(shared, salt, "bro net 1 to server iv", out.toServer.iv);
    expand(shared, salt, "bro net 1 to client key", out.toClient.key);
    expand(shared, salt, "bro net 1 to client iv", out.toClient.iv);
    expand(shared, salt, "bro net 1 confirm", out.confirm);
    OPENSSL_cleanse(shared.data(), shared.size());
    return true;
}

PacketCipher::PacketCipher(const SessionKeys::Direction& keys, bool sealing)
    : ctx_(EVP_CIPHER_CTX_new()), iv_(keys.iv) {
    static_assert(sizeof keys.iv == 12);  // GCM's own nonce size
    must(ctx_ && EVP_CipherInit_ex(ctx_, EVP_aes_256_gcm(), nullptr, keys.key.data(), nullptr, sealing ? 1 : 0) == 1);
}

PacketCipher::~PacketCipher() { EVP_CIPHER_CTX_free(ctx_); }
PacketCipher::PacketCipher(PacketCipher&& o) noexcept : ctx_(std::exchange(o.ctx_, nullptr)), iv_(o.iv_) {}

std::array<uint8_t, 12> PacketCipher::nonce(uint64_t number) const {
    std::array<uint8_t, 12> n = iv_;
    for (int i = 0; i < 8; ++i) n[11 - i] ^= static_cast<uint8_t>(number >> (8 * i));
    return n;
}

void PacketCipher::seal(uint64_t number, std::span<const uint8_t> header, std::span<uint8_t> body, uint8_t* tag) {
    const auto n = nonce(number);
    int size = 0;
    must(EVP_CipherInit_ex(ctx_, nullptr, nullptr, nullptr, n.data(), -1) == 1 &&
         EVP_CipherUpdate(ctx_, nullptr, &size, header.data(), static_cast<int>(header.size())) == 1 &&
         EVP_CipherUpdate(ctx_, body.data(), &size, body.data(), static_cast<int>(body.size())) == 1 &&
         EVP_CipherFinal_ex(ctx_, body.data() + size, &size) == 1 &&
         EVP_CIPHER_CTX_ctrl(ctx_, EVP_CTRL_AEAD_GET_TAG, kTag, tag) == 1);
}

bool PacketCipher::open(uint64_t number, std::span<const uint8_t> header, std::span<uint8_t> body, const uint8_t* tag) {
    const auto n = nonce(number);
    int size = 0;
    return EVP_CipherInit_ex(ctx_, nullptr, nullptr, nullptr, n.data(), -1) == 1 &&
           EVP_CipherUpdate(ctx_, nullptr, &size, header.data(), static_cast<int>(header.size())) == 1 &&
           EVP_CipherUpdate(ctx_, body.data(), &size, body.data(), static_cast<int>(body.size())) == 1 &&
           EVP_CIPHER_CTX_ctrl(ctx_, EVP_CTRL_AEAD_SET_TAG, kTag, const_cast<uint8_t*>(tag)) == 1 &&
           EVP_CipherFinal_ex(ctx_, body.data() + size, &size) == 1;
}

}  // namespace bro::net
