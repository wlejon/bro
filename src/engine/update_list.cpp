#include "engine/update_list.h"

#include "api/crypto_asym.h"
#include "engine/app_manifest.h"
#include "engine/update_layout.h"
#include "util/json_in.h"
#include "util/json_out.h"
#include "util/sha.h"

#include <miniz.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>

namespace bro::engine {

namespace fs = std::filesystem;
namespace asym = brokit::api::asym;

namespace {

constexpr uint64_t kMaxFile = uint64_t{8} << 30;
constexpr size_t kMaxFiles = 200000;
constexpr size_t kChunk = 1 << 18;

fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string u8str(const fs::path& p) {
    const std::u8string u = p.generic_u8string();
    return {u.begin(), u.end()};
}

constexpr char kBase64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string toBase64(const asym::Bytes& in) {
    std::string out;
    for (size_t i = 0; i < in.size(); i += 3) {
        const uint32_t v = (uint32_t(in[i]) << 16) | (i + 1 < in.size() ? uint32_t(in[i + 1]) << 8 : 0) |
                           (i + 2 < in.size() ? in[i + 2] : 0);
        out += kBase64[v >> 18];
        out += kBase64[(v >> 12) & 63];
        out += i + 1 < in.size() ? kBase64[(v >> 6) & 63] : '=';
        out += i + 2 < in.size() ? kBase64[v & 63] : '=';
    }
    return out;
}

bool fromBase64(const std::string& in, asym::Bytes& out) {
    out.clear();
    uint32_t v = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=' || c == '\n' || c == '\r' || c == ' ') continue;
        const char* at = c ? std::strchr(kBase64, c) : nullptr;
        if (!at) return false;
        v = (v << 6) | static_cast<uint32_t>(at - kBase64);
        if ((bits += 6) >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>(v >> bits));
            v &= (1u << bits) - 1;
        }
    }
    return !out.empty();
}

asym::Bytes digestOf(const std::string& text) {
    util::Sha256 h;
    h.update(text.data(), text.size());
    const std::string hex = h.hex();
    asym::Bytes out;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) out.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
    return out;
}

bool isP256(const asym::Key& k) { return k.kind == asym::Kind::Ec && k.curve == asym::Curve::P256; }

bool readPrivate(const std::string& text, asym::Key& k) {
    asym::Bytes der;
    return fromBase64(text, der) && asym::decodePkcs8(der, k) && isP256(k) && k.priv && asym::complete(k);
}

bool readPublic(const std::string& text, asym::Key& k) {
    asym::Bytes der;
    return fromBase64(text, der) && asym::decodeSpki(der, k) && isP256(k) && asym::complete(k);
}

bool isHash(const std::string& s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == std::string::npos;
}

// A whole number JSON's doubles hold exactly; false for anything else.
bool wholeNumber(const util::JsonValue& v, uint64_t max, uint64_t& out) {
    if (!v.isNumber() || !(v.number >= 0) || v.number > static_cast<double>(max)) return false;
    out = static_cast<uint64_t>(v.number);
    return static_cast<double>(out) == v.number;
}

std::string lowered(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return s;
}

bool readJson(const fs::path& path, util::JsonValue& out) {
    std::ifstream f(path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return f && util::parseJson(ss.str(), out) && out.isObject();
}

}  // namespace

bool isSafeUpdatePath(const std::string& path) {
    if (path.empty() || path.size() > 400) return false;
    std::stringstream parts(path + "/");
    std::string part;
    while (std::getline(parts, part, '/')) {
        if (part.empty() || part == "." || part == "..") return false;
        if (part.back() == '.' || part.back() == ' ') return false;  // Windows drops them
        for (unsigned char c : part)
            if (c < 32 || c == 127 || std::string_view("\\:*?\"<>|").find(static_cast<char>(c)) != std::string_view::npos) return false;
        // Windows' devices, with any extension.
        const std::string stem = lowered(part.substr(0, part.find('.')));
        if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul") return false;
        if (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '0' && stem[3] <= '9') return false;
    }
    return path.back() != '/';
}

bool checkUpdateSource(UpdateSource& s, std::string& error) {
    asym::Key k;
    if (!isValidAppId(s.app)) error = "update needs an app id";
    else if (s.url.rfind("https://", 0) != 0 && s.url.rfind("http://", 0) != 0) error = "update.url is not an http(s) address";
    else if (!readPublic(s.key, k)) error = "update.key is not a key `bro --update-key` printed";
    else {
        if (s.url.back() != '/') s.url += '/';
        return true;
    }
    return false;
}

bool readUpdateSource(const fs::path& bundle, UpdateSource& out, std::string& error) {
    error.clear();
    util::JsonValue root;
    if (!readJson(bundle / "bro.json", root)) return false;
    if (!root.get("update").isObject() && root.get("default_app").isString()) {
        const std::string app = root.get("default_app").string;
        if (!isSafeUpdatePath(app) || !readJson(bundle / u8path(app) / "bro.json", root)) return false;
    }
    const util::JsonValue& u = root.get("update");
    if (!u.isObject()) return false;
    UpdateSource s;
    s.url = u.get("url").string;
    s.key = u.get("key").string;
    s.app = u.get("app").isString() ? u.get("app").string : root.get("id").string;
    if (!checkUpdateSource(s, error)) {
        error = "bro.json: " + error;
        return false;
    }
    out = std::move(s);
    return true;
}

bool openUpdateList(const std::string& text, const UpdateSource& source, UpdateList& out, std::string& error) {
    auto fail = [&](const char* why) {
        error = why;
        return false;
    };
    util::JsonValue sealed;
    if (!util::parseJson(text, sealed) || !sealed.get("list").isString() || !sealed.get("signature").isString())
        return fail("the list is not one");
    const std::string& body = sealed.get("list").string;
    asym::Key key;
    asym::Bytes signature;
    if (!readPublic(source.key, key)) return fail("the key is not usable");
    if (!fromBase64(sealed.get("signature").string, signature) || !asym::ecdsaVerify(key, digestOf(body), signature))
        return fail("the list's signature is not good");

    util::JsonValue v;
    UpdateList list;
    uint64_t format = 0;
    if (!util::parseJson(body, v) || !wholeNumber(v.get("format"), 1000, format)) return fail("the list cannot be read");
    if (format != 1) return fail("the list is of a newer kind");
    list.app = v.get("app").string;
    list.version = v.get("version").string;
    if (list.app != source.app) return fail("the list is another app's");
    if (!wholeNumber(v.get("number"), uint64_t{1} << 53, list.number) || !list.number) return fail("the list has no number");
    const util::JsonValue& files = v.get("files");
    if (!files.isArray() || files.array.empty() || files.array.size() > kMaxFiles) return fail("the list names no files");
    std::set<std::string> seen;
    for (const util::JsonValue& f : files.array) {
        UpdateFile file;
        file.path = f.get("path").string;
        file.sha256 = f.get("sha256").string;
        file.packedSha256 = f.get("packed").get("sha256").string;
        if (!isSafeUpdatePath(file.path) || !seen.insert(lowered(file.path)).second) return fail("the list names a path it may not");
        if (!isHash(file.sha256) || !isHash(file.packedSha256) || !wholeNumber(f.get("size"), kMaxFile, file.size) ||
            !wholeNumber(f.get("packed").get("size"), kMaxFile, file.packedSize))
            return fail("the list describes a file wrongly");
        list.files.push_back(std::move(file));
    }
    out = std::move(list);
    return true;
}

bool listUpdateFiles(const fs::path& dir, UpdateList& out, std::string& error) {
    std::error_code ec;
    out.files.clear();
    for (auto it = fs::recursive_directory_iterator(dir, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        UpdateFile f;
        f.path = u8str(it->path().lexically_relative(dir));
        if (f.path == kUpdateStartedFile) continue;
        if (!isSafeUpdatePath(f.path)) {
            error = "a file name that not every system takes: " + f.path;
            return false;
        }
        f.sha256 = hashFile(it->path(), &f.size);
        if (f.sha256.empty()) {
            error = "cannot read " + f.path;
            return false;
        }
        out.files.push_back(std::move(f));
    }
    if (ec) error = ec.message();
    else if (out.files.empty()) error = "no files";
    std::sort(out.files.begin(), out.files.end(), [](const UpdateFile& a, const UpdateFile& b) { return a.path < b.path; });
    return error.empty();
}

std::string sealUpdateList(const UpdateList& list, const std::string& privateKey, std::string& error) {
    asym::Key key;
    if (!readPrivate(privateKey, key)) {
        error = "not a key `bro --update-key` made";
        return {};
    }
    util::JsonOut j;
    j.beginObject();
    j.key("format").integer(1);
    j.key("app").string(list.app);
    j.key("number").integer(static_cast<int64_t>(list.number));
    j.key("version").string(list.version);
    j.key("files").beginArray();
    for (const UpdateFile& f : list.files) {
        j.beginObject();
        j.key("path").string(f.path);
        j.key("size").integer(static_cast<int64_t>(f.size));
        j.key("sha256").string(f.sha256);
        j.key("packed").beginObject();
        j.key("size").integer(static_cast<int64_t>(f.packedSize));
        j.key("sha256").string(f.packedSha256);
        j.endObject();
        j.endObject();
    }
    j.endArray();
    j.endObject();
    const std::string body = j.str();
    asym::Bytes signature;
    if (!asym::ecdsaSign(key, digestOf(body), signature)) {
        error = "the system's cryptography did not sign it";
        return {};
    }
    util::JsonOut s;
    s.beginObject();
    s.key("list").string(body);
    s.key("signature").string(toBase64(signature));
    s.endObject();
    return s.str();
}

bool makeUpdateKey(std::string& privateKey, std::string& publicKey) {
    asym::Key k;
    if (!asym::generateEc(asym::Curve::P256, k)) return false;
    privateKey = toBase64(asym::encodePkcs8(k));
    publicKey = toBase64(asym::encodeSpki(k));
    return true;
}

std::string publicUpdateKey(const std::string& privateKey) {
    asym::Key k;
    return readPrivate(privateKey, k) ? toBase64(asym::encodeSpki(k)) : std::string();
}

std::string hashFile(const fs::path& path, uint64_t* size) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    util::Sha256 h;
    uint64_t total = 0;
    std::vector<char> buf(kChunk);
    while (f) {
        f.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        h.update(buf.data(), static_cast<size_t>(f.gcount()));
        total += static_cast<uint64_t>(f.gcount());
    }
    if (f.bad()) return {};
    if (size) *size = total;
    return h.hex();
}

bool packFile(const fs::path& from, const fs::path& to) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) return false;
    mz_stream z{};
    if (mz_deflateInit(&z, 6) != MZ_OK) return false;
    std::vector<char> a(kChunk), b(kChunk);
    int rc = MZ_OK;
    while (rc == MZ_OK) {
        in.read(a.data(), static_cast<std::streamsize>(a.size()));
        z.next_in = reinterpret_cast<const unsigned char*>(a.data());
        z.avail_in = static_cast<unsigned>(in.gcount());
        const bool last = !in;
        do {
            z.next_out = reinterpret_cast<unsigned char*>(b.data());
            z.avail_out = static_cast<unsigned>(b.size());
            rc = mz_deflate(&z, last ? MZ_FINISH : MZ_NO_FLUSH);
            if (rc == MZ_BUF_ERROR) rc = MZ_OK;
            out.write(b.data(), static_cast<std::streamsize>(b.size() - z.avail_out));
        } while (rc == MZ_OK && (z.avail_out == 0 || z.avail_in));
    }
    mz_deflateEnd(&z);
    out.close();
    return rc == MZ_STREAM_END && !in.bad() && out;
}

bool unpackFile(const fs::path& from, const fs::path& to, const UpdateFile& expected,
                const std::function<bool()>& stopped, std::string& error) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out) {
        error = "cannot write " + expected.path;
        return false;
    }
    mz_stream z{};
    mz_inflateInit(&z);
    util::Sha256 h;
    uint64_t total = 0;
    std::vector<char> a(kChunk), b(kChunk);
    int rc = MZ_OK;
    while (rc == MZ_OK && total <= expected.size && !stopped()) {
        if (!z.avail_in) {
            in.read(a.data(), static_cast<std::streamsize>(a.size()));
            z.next_in = reinterpret_cast<const unsigned char*>(a.data());
            z.avail_in = static_cast<unsigned>(in.gcount());
        }
        z.next_out = reinterpret_cast<unsigned char*>(b.data());
        z.avail_out = static_cast<unsigned>(b.size());
        rc = mz_inflate(&z, MZ_SYNC_FLUSH);
        const size_t n = b.size() - z.avail_out;
        h.update(b.data(), n);
        total += n;
        out.write(b.data(), static_cast<std::streamsize>(n));
        if (!out) break;
    }
    mz_inflateEnd(&z);
    out.close();
    if (rc == MZ_STREAM_END && out && total == expected.size && h.hex() == expected.sha256) return true;
    error = !out ? "cannot write " + expected.path : expected.path + " is not what the list says";
    std::error_code ec;
    fs::remove(to, ec);
    return false;
}

}  // namespace bro::engine
