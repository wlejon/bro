#include "pdf/read/crypt.h"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <numeric>

namespace bro::pdf::read {

namespace {

constexpr char kPad[33] = "\x28\xBF\x4E\x5E\x4E\x75\x8A\x41\x64\x00\x4E\x56\xFF\xFA\x01\x08"
                          "\x2E\x2E\x00\xB6\xD0\x68\x3E\x80\x2F\x0C\xA9\xFE\x64\x53\x69\x7A";

std::string digest(const EVP_MD* how, const std::string& in) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    if (!EVP_Digest(in.data(), in.size(), out, &n, how, nullptr)) return std::string(16, '\0');
    return std::string(reinterpret_cast<char*>(out), n);
}
std::string md5(const std::string& in) { return digest(EVP_md5(), in); }

void rc4(const std::string& key, uint8_t* data, size_t size) {
    if (key.empty()) return;
    std::array<uint8_t, 256> s;
    std::iota(s.begin(), s.end(), uint8_t{0});
    for (size_t i = 0, j = 0; i < 256; ++i) {
        j = (j + s[i] + static_cast<uint8_t>(key[i % key.size()])) & 255;
        std::swap(s[i], s[j]);
    }
    size_t i = 0, j = 0;
    for (size_t k = 0; k < size; ++k) {
        i = (i + 1) & 255;
        j = (j + s[i]) & 255;
        std::swap(s[i], s[j]);
        data[k] ^= s[(s[i] + s[j]) & 255];
    }
}
std::string rc4(const std::string& key, std::string data) {
    rc4(key, reinterpret_cast<uint8_t*>(data.data()), data.size());
    return data;
}

/// CBC over whole blocks, without padding.
Bytes aes(const std::string& key, const uint8_t* iv, const uint8_t* data, size_t size, bool encrypt) {
    size &= ~size_t{15};
    Bytes out(size + 16);
    const EVP_CIPHER* how = key.size() == 32 ? EVP_aes_256_cbc() : EVP_aes_128_cbc();
    const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> c(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    size_t done = 0;
    if (c && EVP_CipherInit_ex(c.get(), how, nullptr, reinterpret_cast<const unsigned char*>(key.data()), iv, encrypt ? 1 : 0)) {
        EVP_CIPHER_CTX_set_padding(c.get(), 0);
        while (done < size) {
            const int part = static_cast<int>(std::min<size_t>(size - done, size_t{1} << 30));
            int n = 0;
            if (!EVP_CipherUpdate(c.get(), out.data() + done, &n, data + done, part) || n <= 0) break;
            done += static_cast<size_t>(n);
        }
    }
    out.resize(done);
    return out;
}

/// Revision 5's hash, and revision 6's (ISO 32000-2, algorithm 2.B).
std::string hash(int revision, const std::string& password, const std::string& salt, const std::string& user) {
    std::string k = digest(EVP_sha256(), password + salt + user);
    if (revision < 6) return k;
    for (int i = 0;; ++i) {
        const std::string one = password + k + user;
        std::string all;
        all.reserve(one.size() * 64);
        for (int n = 0; n < 64; ++n) all += one;
        const Bytes e = aes(k.substr(0, 16), reinterpret_cast<const uint8_t*>(k.data()) + 16, reinterpret_cast<const uint8_t*>(all.data()),
                            all.size(), true);
        if (e.size() < 16) return k.substr(0, 32);
        int sum = 0;
        for (size_t n = 0; n < 16; ++n) sum += e[n];
        const std::string text(reinterpret_cast<const char*>(e.data()), e.size());
        k = digest(sum % 3 == 0 ? EVP_sha256() : sum % 3 == 1 ? EVP_sha384() : EVP_sha512(), text);
        if (i >= 63 && e.back() <= i + 1 - 32) break;
    }
    return k.substr(0, 32);
}

std::string padded(const std::string& password) { return (password + std::string(kPad, 32)).substr(0, 32); }

} // namespace

Crypt::Method Crypt::methodOf(const std::string& name) const {
    for (const auto& [n, m] : filters_) if (n == name) return m;
    return Method::None;
}

std::unique_ptr<Crypt> Crypt::open(const Dict& d, const std::string& id, const std::string& password, bool& wrong) {
    wrong = false;
    if (!d["Filter"].isName("Standard") && !d["Filter"].isNull()) return nullptr;
    const int v = d["V"].integer(), r = d["R"].integer(2);
    if (v < 1 || v > 5 || v == 3 || r < 2 || r > 6) return nullptr;
    std::unique_ptr<Crypt> c(new Crypt);
    c->permissions_ = static_cast<int>(static_cast<uint32_t>(static_cast<int64_t>(d["P"].number())));
    c->metadata_ = d["EncryptMetadata"].boolean(true);
    int length = v == 1 ? 40 : d["Length"].integer(v == 4 ? 128 : 40);
    if (length < 40) length *= 8;   // told in bytes
    size_t n = static_cast<size_t>(std::clamp(length, 40, v == 5 ? 256 : 128)) / 8;
    if (v >= 4) {
        n = v == 5 ? 32 : 16;
        for (const auto& [name, filter] : d["CF"].dict().entries()) {
            const std::string& how = filter.dict()["CFM"].text();
            c->filters_.emplace_back(name, how == "V2" ? Method::Rc4 : how == "AESV2" ? Method::Aes128 : how == "AESV3" ? Method::Aes256 : Method::None);
        }
        c->streams_ = c->methodOf(d["StmF"].text());
        c->strings_ = c->methodOf(d["StrF"].text());
        c->files_ = d.has("EFF") ? c->methodOf(d["EFF"].text()) : c->streams_;
    }

    const std::string &o = d["O"].text(), &u = d["U"].text();
    if (r >= 5) {
        const std::string &oe = d["OE"].text(), &ue = d["UE"].text();
        if (o.size() < 48 || u.size() < 48 || oe.size() < 32 || ue.size() < 32) return nullptr;
        const std::string pw = password.substr(0, 127), user = u.substr(0, 48);
        std::string key;
        const std::string* sealed = nullptr;
        if (hash(r, pw, u.substr(32, 8), "") == u.substr(0, 32)) {
            key = hash(r, pw, u.substr(40, 8), "");
            sealed = &ue;
        } else if (hash(r, pw, o.substr(32, 8), user) == o.substr(0, 32)) {
            key = hash(r, pw, o.substr(40, 8), user);
            sealed = &oe;
        } else {
            wrong = true;
            return nullptr;
        }
        const uint8_t iv[16] = {};
        const Bytes k = aes(key, iv, reinterpret_cast<const uint8_t*>(sealed->data()), 32, false);
        c->key_.assign(k.begin(), k.end());
        return c;
    }

    if (o.size() < 32 || u.size() < 16) return nullptr;
    const uint32_t p = static_cast<uint32_t>(c->permissions_);
    const auto keyOf = [&](const std::string& pw) {
        std::string in = padded(pw) + o.substr(0, 32);
        for (int i = 0; i < 4; ++i) in.push_back(static_cast<char>(p >> (8 * i)));
        in += id;
        if (r >= 4 && !c->metadata_) in.append(4, '\xFF');
        std::string k = md5(in);
        if (r >= 3) for (int i = 0; i < 50; ++i) k = md5(k.substr(0, n));
        return k.substr(0, n);
    };
    const auto times = [&](const std::string& key, std::string data, bool down) {
        for (int i = 0; i < 20; ++i) {
            std::string k = key;
            for (char& b : k) b = static_cast<char>(b ^ (down ? 19 - i : i));
            data = rc4(k, std::move(data));
        }
        return data;
    };
    const auto opens = [&](const std::string& pw) {
        const std::string k = keyOf(pw);
        const std::string pad(kPad, 32);
        const bool good = r == 2 ? rc4(k, pad) == u.substr(0, 32) : times(k, md5(pad + id), false) == u.substr(0, 16);
        if (good) c->key_ = k;
        return good;
    };
    std::string plain;   // these revisions know one byte to a character
    for (const char32_t ch : fromUtf8(password)) plain.push_back(ch < 256 ? static_cast<char>(ch) : '?');
    if (opens(plain) || opens(password)) return c;
    std::string k = md5(padded(plain));
    if (r >= 3) for (int i = 0; i < 50; ++i) k = md5(k);
    k.resize(n);
    if (opens(r == 2 ? rc4(k, o.substr(0, 32)) : times(k, o.substr(0, 32), true))) return c;
    wrong = true;
    return nullptr;
}

std::string Crypt::keyFor(Ref id, Method m) const {
    std::string key = key_;
    if (m == Method::Aes256) {
        key.resize(32);
        return key;
    }
    for (int i = 0; i < 3; ++i) key.push_back(static_cast<char>(id.num >> (8 * i)));
    for (int i = 0; i < 2; ++i) key.push_back(static_cast<char>(id.gen >> (8 * i)));
    if (m == Method::Aes128) key += "sAlT";
    key = md5(key).substr(0, std::min<size_t>(key_.size() + 5, 16));
    if (m == Method::Aes128) key.resize(16);
    return key;
}

std::string Crypt::seal(std::string_view data, Ref id, What what) const {
    const Method m = what == What::String ? strings_ : what == What::File ? files_ : streams_;
    if (m == Method::None) return std::string(data);
    const std::string key = keyFor(id, m);
    if (m == Method::Rc4) return rc4(key, std::string(data));
    std::string out(16, '\0');
    RAND_bytes(reinterpret_cast<unsigned char*>(out.data()), 16);
    std::string full(data);
    const size_t pad = 16 - full.size() % 16;
    full.append(pad, static_cast<char>(pad));
    const Bytes e = aes(key, reinterpret_cast<const uint8_t*>(out.data()), reinterpret_cast<const uint8_t*>(full.data()), full.size(), true);
    out.append(e.begin(), e.end());
    return out;
}

std::unique_ptr<Crypt> Crypt::make(const std::string& user, const std::string& owner, int permissions, Dict& d) {
    std::string random(32 + 4 * 8 + 4, '\0');   // the key, four salts, and what fills the permissions
    if (RAND_bytes(reinterpret_cast<unsigned char*>(random.data()), static_cast<int>(random.size())) != 1) return nullptr;
    std::unique_ptr<Crypt> c(new Crypt);
    c->key_ = random.substr(0, 32);
    c->strings_ = c->streams_ = c->files_ = Method::Aes256;
    c->permissions_ = permissions;
    const auto salt = [&](size_t i) { return random.substr(32 + 8 * i, 8); };
    const auto text = [](std::string s) { return Object::ofText(Object::Kind::String, std::move(s)); };
    const auto name = [](const char* s) { return Object::ofText(Object::Kind::Name, s); };
    const uint8_t iv[16] = {};
    const auto wrapped = [&](const std::string& key, const std::string& what) {
        const Bytes e = aes(key, iv, reinterpret_cast<const uint8_t*>(what.data()), what.size(), true);
        return std::string(e.begin(), e.end());
    };
    const std::string pu = user.substr(0, 127), po = (owner.empty() ? user : owner).substr(0, 127);
    const std::string u = hash(6, pu, salt(0), "") + salt(0) + salt(1);
    const std::string o = hash(6, po, salt(2), u) + salt(2) + salt(3);
    std::string perms;
    for (int i = 0; i < 8; ++i) perms.push_back(i < 4 ? static_cast<char>(static_cast<uint32_t>(permissions) >> (8 * i)) : '\xFF');
    perms += "Tadb" + random.substr(64, 4);
    Dict filter, filters;
    filter.add("CFM", name("AESV3"));
    filter.add("AuthEvent", name("DocOpen"));
    filter.add("Length", Object::ofInt(32));
    filter.settle();
    filters.add("StdCF", Object::ofDict(std::move(filter)));
    d = {};
    d.add("Filter", name("Standard"));
    d.add("V", Object::ofInt(5));
    d.add("R", Object::ofInt(6));
    d.add("Length", Object::ofInt(256));
    d.add("P", Object::ofInt(permissions));
    d.add("U", text(u));
    d.add("O", text(o));
    d.add("UE", text(wrapped(hash(6, pu, salt(1), ""), c->key_)));
    d.add("OE", text(wrapped(hash(6, po, salt(3), u), c->key_)));
    d.add("Perms", text(wrapped(c->key_, perms)));
    d.add("CF", Object::ofDict(std::move(filters)));
    d.add("StmF", name("StdCF"));
    d.add("StrF", name("StdCF"));
    d.settle();
    return c;
}

Bytes Crypt::decrypt(const uint8_t* data, size_t size, Ref id, Method m) const {
    if (m == Method::None) return Bytes(data, data + size);
    const std::string key = keyFor(id, m);
    if (m == Method::Rc4) {
        Bytes out(data, data + size);
        rc4(key, out.data(), out.size());
        return out;
    }
    if (size < 32) return {};
    Bytes out = aes(key, data, data + 16, size - 16, false);
    if (!out.empty() && out.back() >= 1 && out.back() <= 16) out.resize(out.size() - out.back());
    return out;
}

void Crypt::string(std::string& s, Ref id) const {
    if (strings_ == Method::None) return;
    const Bytes b = decrypt(reinterpret_cast<const uint8_t*>(s.data()), s.size(), id, strings_);
    s.assign(b.begin(), b.end());
}

Bytes Crypt::stream(const uint8_t* data, size_t size, Ref id, const std::string& filter, bool embedded) const {
    return decrypt(data, size, id, !filter.empty() ? methodOf(filter) : embedded ? files_ : streams_);
}

} // namespace bro::pdf::read
