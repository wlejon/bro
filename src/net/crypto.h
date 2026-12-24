#pragma once
// The cryptography of a network connection, all of it OpenSSL's: X25519 for
// the shared secret, HKDF-SHA256 for the keys, AES-256-GCM for every packet.
//
// The keys are made fresh for each connection and belong to nobody: whoever
// listens in reads nothing, and nobody can alter a packet or add one, but
// nothing here says who is at the other end.

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

struct evp_cipher_ctx_st;

namespace bro::net {

using Bytes32 = std::array<uint8_t, 32>;

struct KeyPair {
    Bytes32 secret{};
    Bytes32 open{};
    static KeyPair make();
};

/// The keys of one connection, one for each direction.
struct SessionKeys {
    struct Direction {
        Bytes32 key{};
        std::array<uint8_t, 12> iv{};
    };
    Direction toServer, toClient;
    std::array<uint8_t, 16> confirm{};  // the server's proof that it has them
};

/// False when `theirs` is not a usable public key. `transcript` is what both
/// ends said to agree on the keys.
bool makeSessionKeys(const KeyPair& ours, const Bytes32& theirs, std::span<const uint8_t> transcript,
                     SessionKeys& out);

void randomBytes(std::span<uint8_t> out);
uint32_t randomId();  // never 0
Bytes32 hmacSha256(const Bytes32& key, std::span<const uint8_t> data);
bool sameBytes(std::span<const uint8_t> a, std::span<const uint8_t> b);  // in constant time

/// Seals or opens the packets of one direction.
class PacketCipher {
public:
    static constexpr size_t kTag = 16;

    PacketCipher(const SessionKeys::Direction& keys, bool sealing);
    ~PacketCipher();
    PacketCipher(PacketCipher&&) noexcept;
    PacketCipher(const PacketCipher&) = delete;
    PacketCipher& operator=(const PacketCipher&) = delete;

    /// Encrypts `body` in place and writes the tag. A number is used once.
    void seal(uint64_t number, std::span<const uint8_t> header, std::span<uint8_t> body, uint8_t* tag);
    /// Decrypts in place; false (and `body` is rubbish) when it is not genuine.
    bool open(uint64_t number, std::span<const uint8_t> header, std::span<uint8_t> body, const uint8_t* tag);

private:
    std::array<uint8_t, 12> nonce(uint64_t number) const;
    evp_cipher_ctx_st* ctx_ = nullptr;
    std::array<uint8_t, 12> iv_;
};

}  // namespace bro::net
