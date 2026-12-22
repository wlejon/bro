// Zero-SAT cryptographic proof-bundle verifier for `bro.verify.verifyBundle`.
// Matches `brass/tools/brass-lrat-check/{main.c,bundle.c}` 1:1 on strict
// `brass-proof-bundle-v1` manifest schema validation, flat filename allowlist
// + Windows DOS reserved-stem rejection, single-read TOCTOU-free FIPS 180-4
// SHA-256 verification, strict DIMACS CNF + LRAT parsing, and linear-time
// independent `brass::verify::verify_lrat_proof` checking.

#include "bronze_host/host_verify.h"

#include "bronze_host/host_access.h"
#include "bronze_host/host_builder.h"
#include "embed/embed_options.h"
#include "util/time.h"

#include <brass/verify/sat_proof.hpp>
#include <brass/verify/verify_sha256.hpp>

#include <cctype>
#include <climits>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace bro::bronze_host {

namespace {

constexpr size_t kMaxBundleFileBytes = 64u * 1024u * 1024u;
constexpr uint64_t kMaxBundleVars = 16u * 1024u * 1024u;

std::filesystem::path utf8Path(std::string_view s) {
    return std::filesystem::path(std::u8string(s.begin(), s.end()));
}

std::string pathToUtf8(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool isPlainJsObject(Value v) {
    return ev::isObject(v) && !ev::isArray(v) && !ev::isFunction(v);
}

bool readFileStrictText(const std::filesystem::path& p, std::string& out, std::string& err) {
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) {
        err = "cannot open '" + pathToUtf8(p) + "'";
        return false;
    }
    const std::streamoff sz = ifs.tellg();
    if (sz < 0) {
        err = "failed to determine size of '" + pathToUtf8(p) + "'";
        return false;
    }
    if (static_cast<uint64_t>(sz) > kMaxBundleFileBytes) {
        err = "file exceeds 64 MiB limit: '" + pathToUtf8(p) + "'";
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (sz > 0 && !ifs.read(out.data(), sz)) {
        err = "read error on '" + pathToUtf8(p) + "'";
        return false;
    }
    if (out.find('\0') != std::string::npos) {
        err = "input file contains NUL byte: '" + pathToUtf8(p) + "'";
        return false;
    }
    return true;
}

// ── Strict manifest JSON parser (matching brass-lrat-check/bundle.c) ─────────

struct JsonScanner {
    const char* cur = nullptr;
    const char* end = nullptr;
};

void jsonSkipWs(JsonScanner& js) {
    while (js.cur < js.end) {
        const char c = *js.cur;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++js.cur;
        else break;
    }
}

bool jsonExpectChar(JsonScanner& js, char expected) {
    jsonSkipWs(js);
    if (js.cur >= js.end || *js.cur != expected) return false;
    ++js.cur;
    return true;
}

int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

bool jsonParseString(JsonScanner& js, std::string& out, std::string& err) {
    out.clear();
    jsonSkipWs(js);
    if (js.cur >= js.end || *js.cur != '"') {
        err = "manifest JSON: expected string";
        return false;
    }
    ++js.cur;
    while (js.cur < js.end) {
        const unsigned char c = static_cast<unsigned char>(*js.cur++);
        if (c == '"') return true;
        if (c < 0x20u) {
            err = "manifest JSON: unescaped control character in string";
            return false;
        }
        char decoded = static_cast<char>(c);
        if (c == '\\') {
            if (js.cur >= js.end) {
                err = "manifest JSON: truncated escape sequence";
                return false;
            }
            const char esc = *js.cur++;
            switch (esc) {
                case '"':  decoded = '"';  break;
                case '\\': decoded = '\\'; break;
                case '/':  decoded = '/';  break;
                case 'b':  decoded = '\b'; break;
                case 'f':  decoded = '\f'; break;
                case 'n':  decoded = '\n'; break;
                case 'r':  decoded = '\r'; break;
                case 't':  decoded = '\t'; break;
                case 'u': {
                    if (static_cast<size_t>(js.end - js.cur) < 4u) {
                        err = "manifest JSON: truncated \\uXXXX escape";
                        return false;
                    }
                    const int d0 = hexVal(js.cur[0]);
                    const int d1 = hexVal(js.cur[1]);
                    const int d2 = hexVal(js.cur[2]);
                    const int d3 = hexVal(js.cur[3]);
                    if (d0 < 0 || d1 < 0 || d2 < 0 || d3 < 0) {
                        err = "manifest JSON: invalid hex in \\uXXXX escape";
                        return false;
                    }
                    const uint32_t cp = (static_cast<uint32_t>(d0) << 12) |
                                        (static_cast<uint32_t>(d1) << 8) |
                                        (static_cast<uint32_t>(d2) << 4) |
                                        static_cast<uint32_t>(d3);
                    if (cp == 0u || cp > 0x7fu) {
                        err = "manifest JSON: unsupported non-ASCII or NUL \\uXXXX escape";
                        return false;
                    }
                    decoded = static_cast<char>(cp);
                    js.cur += 4;
                    break;
                }
                default:
                    err = "manifest JSON: invalid escape sequence";
                    return false;
            }
        }
        out.push_back(decoded);
    }
    err = "manifest JSON: unterminated string";
    return false;
}

bool jsonParseU64(JsonScanner& js, uint64_t& out, std::string& err) {
    jsonSkipWs(js);
    if (js.cur >= js.end || *js.cur < '0' || *js.cur > '9') {
        err = "manifest JSON: expected unsigned integer";
        return false;
    }
    if (*js.cur == '0' && js.cur + 1 < js.end && js.cur[1] >= '0' && js.cur[1] <= '9') {
        err = "manifest JSON: leading zero in integer";
        return false;
    }
    uint64_t v = 0;
    while (js.cur < js.end && *js.cur >= '0' && *js.cur <= '9') {
        const uint64_t d = static_cast<uint64_t>(*js.cur - '0');
        if (v > (std::numeric_limits<uint64_t>::max() - d) / 10ULL) {
            err = "manifest JSON: uint64 overflow";
            return false;
        }
        v = v * 10ULL + d;
        ++js.cur;
    }
    if (js.cur < js.end && (*js.cur == '.' || *js.cur == 'e' || *js.cur == 'E')) {
        err = "manifest JSON: expected integer, got floating-point number";
        return false;
    }
    out = v;
    return true;
}

bool isValidHex64(std::string_view s, bool& outAllZero) {
    if (s.size() != 64u) return false;
    bool allZero = true;
    for (char c : s) {
        const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!ok) return false;
        if (c != '0') allZero = false;
    }
    outAllZero = allZero;
    return true;
}

bool isWinReservedStem(std::string_view name, size_t stemLen) {
    if (stemLen == 0u || stemLen > 4u) return false;
    char upper[5]{};
    for (size_t i = 0; i < stemLen; ++i) {
        char c = name[i];
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        upper[i] = c;
    }
    const std::string_view sv(upper, stemLen);
    if (sv == "CON" || sv == "PRN" || sv == "AUX" || sv == "NUL") return true;
    if (stemLen == 4u && (sv.substr(0, 3) == "COM" || sv.substr(0, 3) == "LPT") &&
        upper[3] >= '1' && upper[3] <= '9') {
        return true;
    }
    return false;
}

bool isSafeBundleFilename(std::string_view name, std::string_view requiredSuffix) {
    if (name.size() <= requiredSuffix.size() || name[0] == '.') return false;
    if (name.substr(name.size() - requiredSuffix.size()) != requiredSuffix) return false;
    size_t firstDot = name.size();
    for (size_t i = 0; i < name.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
        if (c == '.' && firstDot == name.size()) firstDot = i;
        if (c == '.' && i + 1u < name.size() && name[i + 1u] == '.') return false;
    }
    return !isWinReservedStem(name, firstDot);
}

struct ParsedManifestEntry {
    std::string stage;
    std::string functionName;
    std::string vc;
    std::string certKind;
    std::string cnfFile;
    std::string lratFile;
    std::string vcSmt2Sha256;
    std::string cnfSha256;
    uint64_t proofSteps = 0;
    uint64_t proofHints = 0;
};

bool parseManifestEntry(JsonScanner& js, ParsedManifestEntry& e, std::string& err) {
    if (!jsonExpectChar(js, '{')) {
        err = "manifest JSON: expected '{' for entry";
        return false;
    }
    jsonSkipWs(js);
    if (js.cur < js.end && *js.cur == '}') {
        err = "manifest JSON: empty entry object";
        return false;
    }
    uint32_t seenMask = 0;
    constexpr uint32_t kAllFields = (1u << 10) - 1u;
    for (;;) {
        std::string key;
        if (!jsonParseString(js, key, err)) return false;
        if (!jsonExpectChar(js, ':')) {
            err = "manifest JSON: expected ':' after entry key";
            return false;
        }
        uint32_t bit = 0;
        if (key == "stage") bit = 1u << 0;
        else if (key == "function") bit = 1u << 1;
        else if (key == "vc") bit = 1u << 2;
        else if (key == "cert_kind") bit = 1u << 3;
        else if (key == "cnf_file") bit = 1u << 4;
        else if (key == "lrat_file") bit = 1u << 5;
        else if (key == "vc_smt2_sha256") bit = 1u << 6;
        else if (key == "cnf_sha256") bit = 1u << 7;
        else if (key == "proof_steps") bit = 1u << 8;
        else if (key == "proof_hints") bit = 1u << 9;
        else {
            err = "manifest JSON: unknown key '" + key + "' in entry object";
            return false;
        }
        if ((seenMask & bit) != 0u) {
            err = "manifest JSON: duplicate key '" + key + "' in entry object";
            return false;
        }
        seenMask |= bit;

        bool ok = false;
        switch (bit) {
            case 1u << 0: ok = jsonParseString(js, e.stage, err); break;
            case 1u << 1: ok = jsonParseString(js, e.functionName, err); break;
            case 1u << 2: ok = jsonParseString(js, e.vc, err); break;
            case 1u << 3: ok = jsonParseString(js, e.certKind, err); break;
            case 1u << 4: ok = jsonParseString(js, e.cnfFile, err); break;
            case 1u << 5: ok = jsonParseString(js, e.lratFile, err); break;
            case 1u << 6: ok = jsonParseString(js, e.vcSmt2Sha256, err); break;
            case 1u << 7: ok = jsonParseString(js, e.cnfSha256, err); break;
            case 1u << 8: ok = jsonParseU64(js, e.proofSteps, err); break;
            case 1u << 9: ok = jsonParseU64(js, e.proofHints, err); break;
            default: break;
        }
        if (!ok) return false;

        jsonSkipWs(js);
        if (js.cur >= js.end) {
            err = "manifest JSON: unexpected EOF in entry object";
            return false;
        }
        if (*js.cur == ',') { ++js.cur; continue; }
        if (*js.cur == '}') { ++js.cur; break; }
        err = "manifest JSON: expected ',' or '}' in entry object";
        return false;
    }
    if (seenMask != kAllFields) {
        err = "manifest JSON: entry object missing one or more required fields";
        return false;
    }
    return true;
}

bool parseManifestText(std::string_view text, std::vector<ParsedManifestEntry>& entries, std::string& err) {
    JsonScanner js{text.data(), text.data() + text.size()};
    if (!jsonExpectChar(js, '{')) {
        err = "manifest JSON: expected top-level '{'";
        return false;
    }
    bool seenFormat = false;
    bool seenEntries = false;
    for (;;) {
        std::string key;
        if (!jsonParseString(js, key, err)) return false;
        if (!jsonExpectChar(js, ':')) {
            err = "manifest JSON: expected ':' after top-level key";
            return false;
        }
        if (key == "format") {
            if (seenFormat) { err = "manifest JSON: duplicate 'format' key"; return false; }
            seenFormat = true;
            std::string fmt;
            if (!jsonParseString(js, fmt, err)) return false;
            if (fmt != "brass-proof-bundle-v1") {
                err = "manifest JSON: unsupported bundle format '" + fmt + "' (expected brass-proof-bundle-v1)";
                return false;
            }
        } else if (key == "entries") {
            if (seenEntries) { err = "manifest JSON: duplicate 'entries' key"; return false; }
            seenEntries = true;
            if (!jsonExpectChar(js, '[')) { err = "manifest JSON: expected '[' for entries"; return false; }
            jsonSkipWs(js);
            if (js.cur < js.end && *js.cur == ']') {
                err = "manifest JSON: entries array must not be empty";
                return false;
            }
            for (;;) {
                ParsedManifestEntry ent;
                if (!parseManifestEntry(js, ent, err)) return false;
                entries.push_back(std::move(ent));
                jsonSkipWs(js);
                if (js.cur >= js.end) { err = "manifest JSON: unexpected EOF in entries array"; return false; }
                if (*js.cur == ',') { ++js.cur; continue; }
                if (*js.cur == ']') { ++js.cur; break; }
                err = "manifest JSON: expected ',' or ']' in entries array";
                return false;
            }
        } else {
            err = "manifest JSON: unknown top-level key '" + key + "'";
            return false;
        }

        jsonSkipWs(js);
        if (js.cur >= js.end) { err = "manifest JSON: unexpected EOF in top-level object"; return false; }
        if (*js.cur == ',') { ++js.cur; continue; }
        if (*js.cur == '}') { ++js.cur; break; }
        err = "manifest JSON: expected ',' or '}' in top-level object";
        return false;
    }
    jsonSkipWs(js);
    if (js.cur != js.end) {
        err = "manifest JSON: trailing garbage after top-level '}'";
        return false;
    }
    if (!seenFormat || !seenEntries || entries.empty()) {
        err = "manifest JSON: missing required 'format' or non-empty 'entries'";
        return false;
    }
    return true;
}

// ── Strict DIMACS CNF & LRAT text parsers (matching brass-lrat-check/main.c) ─

struct TokenScanner {
    const char* cur = nullptr;
    const char* end = nullptr;
    bool atLineStart = true;
};

void skipWsAndComments(TokenScanner& sc) {
    while (sc.cur < sc.end) {
        while (sc.cur < sc.end && std::isspace(static_cast<unsigned char>(*sc.cur))) {
            if (*sc.cur == '\n') sc.atLineStart = true;
            ++sc.cur;
        }
        if (sc.atLineStart && sc.cur < sc.end && *sc.cur == 'c' &&
            (sc.cur + 1 == sc.end || std::isspace(static_cast<unsigned char>(sc.cur[1])))) {
            while (sc.cur < sc.end && *sc.cur != '\n') ++sc.cur;
            if (sc.cur < sc.end && *sc.cur == '\n') {
                ++sc.cur;
                sc.atLineStart = true;
            }
        } else {
            break;
        }
    }
}

bool nextToken(TokenScanner& sc, std::string_view& tok) {
    while (sc.cur < sc.end && std::isspace(static_cast<unsigned char>(*sc.cur))) {
        if (*sc.cur == '\n') sc.atLineStart = true;
        ++sc.cur;
    }
    if (sc.cur >= sc.end) return false;
    const char* start = sc.cur;
    while (sc.cur < sc.end && !std::isspace(static_cast<unsigned char>(*sc.cur))) ++sc.cur;
    tok = std::string_view(start, static_cast<size_t>(sc.cur - start));
    sc.atLineStart = false;
    return true;
}

bool consumeRestOfLineBlank(TokenScanner& sc) {
    while (sc.cur < sc.end && (*sc.cur == ' ' || *sc.cur == '\t' || *sc.cur == '\r')) ++sc.cur;
    if (sc.cur == sc.end) { sc.atLineStart = true; return true; }
    if (*sc.cur == '\n') { ++sc.cur; sc.atLineStart = true; return true; }
    return false;
}

bool parseU64Token(std::string_view s, uint64_t& out) {
    if (s.empty()) return false;
    uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const uint64_t d = static_cast<uint64_t>(c - '0');
        if (v > (std::numeric_limits<uint64_t>::max() - d) / 10ULL) return false;
        v = v * 10ULL + d;
    }
    out = v;
    return true;
}

bool parseI32LitToken(std::string_view s, int32_t& out) {
    if (s.empty()) return false;
    bool neg = false;
    size_t i = 0;
    if (s[0] == '-') {
        neg = true;
        i = 1;
        if (i == s.size()) return false;
    }
    uint64_t mag = 0;
    for (; i < s.size(); ++i) {
        const char c = s[i];
        if (c < '0' || c > '9') return false;
        const uint64_t d = static_cast<uint64_t>(c - '0');
        if (mag > (static_cast<uint64_t>(INT32_MAX) - d) / 10ULL) return false;
        mag = mag * 10ULL + d;
    }
    if (neg && mag == 0) return false;
    out = neg ? -static_cast<int32_t>(mag) : static_cast<int32_t>(mag);
    return true;
}

bool parseDimacsCnf(std::string_view text, brass::verify::SatProof& outProof, std::string& err) {
    TokenScanner sc{text.data(), text.data() + text.size(), true};
    skipWsAndComments(sc);
    std::string_view tok;
    if (!nextToken(sc, tok) || tok != "p") { err = "CNF missing 'p' header"; return false; }
    if (!nextToken(sc, tok) || tok != "cnf") { err = "CNF header missing 'cnf'"; return false; }
    uint64_t nvars = 0, nclauses = 0;
    if (!nextToken(sc, tok) || !parseU64Token(tok, nvars) || nvars > kMaxBundleVars) {
        err = "CNF invalid or excessive num_vars";
        return false;
    }
    if (!nextToken(sc, tok) || !parseU64Token(tok, nclauses)) {
        err = "CNF invalid num_clauses";
        return false;
    }
    if (!consumeRestOfLineBlank(sc)) {
        err = "CNF header has unexpected trailing tokens on 'p cnf' line";
        return false;
    }
    outProof.num_vars = static_cast<uint32_t>(nvars);
    outProof.original_clauses.clear();
    outProof.original_clauses.reserve(std::min<uint64_t>(nclauses, 4096ULL));

    uint64_t cid = 0;
    for (;;) {
        skipWsAndComments(sc);
        if (!nextToken(sc, tok)) break;
        ++cid;
        if (cid > nclauses) { err = "CNF contains more clauses than declared in header"; return false; }
        brass::verify::SatClause cl;
        cl.id = cid;
        for (;;) {
            int32_t lit = 0;
            if (!parseI32LitToken(tok, lit)) { err = "CNF invalid literal"; return false; }
            if (lit == 0) break;
            const uint32_t var = static_cast<uint32_t>(lit > 0 ? lit : -lit);
            if (var > nvars) { err = "CNF literal variable exceeds declared num_vars"; return false; }
            cl.lits.push_back(lit);
            if (!nextToken(sc, tok)) { err = "CNF clause truncated before terminating 0"; return false; }
        }
        outProof.original_clauses.push_back(std::move(cl));
    }
    if (cid != nclauses) {
        err = "CNF contains fewer clauses than declared in header";
        return false;
    }
    return true;
}

bool parseLratSteps(std::string_view text, brass::verify::SatProof& proof, std::string& err) {
    TokenScanner sc{text.data(), text.data() + text.size(), true};
    proof.steps.clear();
    uint64_t maxId = proof.original_clauses.size();
    bool derivedEmpty = false;
    std::string_view tok;
    while ((skipWsAndComments(sc), nextToken(sc, tok))) {
        if (derivedEmpty) {
            err = "LRAT contains unexpected step after empty clause derivation";
            return false;
        }
        uint64_t stepId = 0;
        if (!parseU64Token(tok, stepId) || stepId == 0) {
            err = "LRAT invalid step clause id";
            return false;
        }
        if (!nextToken(sc, tok)) {
            err = "LRAT truncated step";
            return false;
        }
        if (tok == "d") {
            brass::verify::SatProofStep step;
            step.kind = brass::verify::SatProofStep::Kind::Delete;
            step.id = stepId;
            for (;;) {
                if (!nextToken(sc, tok)) { err = "LRAT delete step truncated before 0"; return false; }
                uint64_t did = 0;
                if (!parseU64Token(tok, did)) { err = "LRAT invalid delete clause id"; return false; }
                if (did == 0) break;
                step.hints.push_back(did);
            }
            if (step.hints.empty()) { err = "LRAT delete step has no clause ids"; return false; }
            proof.steps.push_back(std::move(step));
            continue;
        }

        if (stepId <= maxId) {
            err = "LRAT add step clause id is not strictly increasing";
            return false;
        }
        maxId = stepId;

        brass::verify::SatProofStep step;
        step.kind = brass::verify::SatProofStep::Kind::Add;
        step.id = stepId;
        for (;;) {
            int32_t lit = 0;
            if (!parseI32LitToken(tok, lit)) { err = "LRAT invalid literal in add step"; return false; }
            if (lit == 0) break;
            const uint32_t var = static_cast<uint32_t>(lit > 0 ? lit : -lit);
            if (var > proof.num_vars) { err = "LRAT literal variable exceeds CNF num_vars"; return false; }
            step.lits.push_back(lit);
            if (!nextToken(sc, tok)) { err = "LRAT add step truncated before literal terminator 0"; return false; }
        }
        for (;;) {
            if (!nextToken(sc, tok)) { err = "LRAT add step truncated before hint terminator 0"; return false; }
            uint64_t hid = 0;
            if (!parseU64Token(tok, hid)) { err = "LRAT invalid or negative hint id (RAT unsupported)"; return false; }
            if (hid == 0) break;
            step.hints.push_back(hid);
        }
        if (step.hints.empty()) { err = "LRAT add step has empty hint list"; return false; }
        if (step.lits.empty()) derivedEmpty = true;
        proof.steps.push_back(std::move(step));
    }
    if (!derivedEmpty) {
        err = "LRAT proof ended without deriving the empty clause";
        return false;
    }
    return true;
}

struct BundleEntryResult {
    std::string stage;
    std::string functionName;
    std::string vc;
    std::string certKind;
    std::string vcSmt2Sha256;
    std::string cnfSha256;
    uint64_t proofSteps = 0;
    uint64_t proofHints = 0;
    bool ok = false;
    std::string error;
};

}  // namespace

Value jsVerifyBundle(Value, std::span<const Value> args) {
    if (args.empty() || !ev::isString(args[0])) {
        return ev::throwTypeError("bro.verify.verifyBundle(bundleDir, opts?) requires a bundleDir string");
    }
    const std::string bundleDir = ev::toUtf8(args[0]);
    if (bundleDir.empty()) {
        return ev::throwTypeError("bro.verify.verifyBundle: bundleDir must be non-empty");
    }
    bool requireLrat = false;
    if (args.size() > 1 && !ev::isUndefined(args[1]) && !ev::isNull(args[1])) {
        if (!isPlainJsObject(args[1])) {
            return ev::throwTypeError("bro.verify.verifyBundle: opts must be a plain object");
        }
        const ev::Options op(args[1], "bro.verify.verifyBundle", {"requireLrat"});
        Value rl = op.get("requireLrat");
        if (!ev::isUndefined(rl)) {
            if (!ev::isBool(rl)) {
                return ev::throwTypeError("bro.verify.verifyBundle: opts.requireLrat must be a boolean");
            }
            requireLrat = ev::toBool(rl);
        }
    }

    const std::filesystem::path dirPath = utf8Path(bundleDir);
    const std::filesystem::path manifestPath = dirPath / utf8Path("manifest.json");
    // Permission gate BEFORE touching the filesystem (throws EACCES if denied).
    requirePathAccess(bundleDir, /*write=*/false);
    requirePathAccess(pathToUtf8(manifestPath), /*write=*/false);

    const double t0 = util::currentTimeMs();
    std::string manifestText;
    std::string topErr;
    std::vector<ParsedManifestEntry> parsed;
    std::vector<BundleEntryResult> results;
    uint64_t lratCount = 0;
    uint64_t cfCount = 0;
    uint64_t totalSteps = 0;
    uint64_t totalHints = 0;
    bool ok = false;

    try {
        ok = readFileStrictText(manifestPath, manifestText, topErr) &&
             parseManifestText(manifestText, parsed, topErr);

        if (ok) {
            results.reserve(parsed.size());
            for (const auto& e : parsed) {
                BundleEntryResult r;
                r.stage = e.stage;
                r.functionName = e.functionName;
                r.vc = e.vc;
                r.certKind = e.certKind;
                r.vcSmt2Sha256 = e.vcSmt2Sha256;
                r.cnfSha256 = e.cnfSha256;
                r.proofSteps = e.proofSteps;
                r.proofHints = e.proofHints;

                bool vcShaZero = false;
                bool cnfShaZero = false;
                if (e.stage.empty() || e.functionName.empty() || e.vc.empty()) {
                    r.error = "manifest entry has empty stage, function, or vc";
                } else if (!isValidHex64(e.vcSmt2Sha256, vcShaZero) || vcShaZero) {
                    r.error = "manifest entry has invalid or all-zero vc_smt2_sha256";
                } else if (!isValidHex64(e.cnfSha256, cnfShaZero)) {
                    r.error = "manifest entry has invalid cnf_sha256 hex digest";
                } else if (e.certKind == "LratSatProof") {
                    if (cnfShaZero) {
                        r.error = "LratSatProof entry has all-zero cnf_sha256";
                    } else if (!isSafeBundleFilename(e.cnfFile, ".cnf") ||
                               !isSafeBundleFilename(e.lratFile, ".lrat")) {
                        r.error = "LratSatProof entry has unsafe or invalid cnf_file/lrat_file name";
                    } else {
                        const std::filesystem::path cnfPath = dirPath / utf8Path(e.cnfFile);
                        const std::filesystem::path lratPath = dirPath / utf8Path(e.lratFile);
                        // BrassException does not inherit std::exception, so EACCES propagates untouched.
                        requirePathAccess(pathToUtf8(cnfPath), /*write=*/false);
                        requirePathAccess(pathToUtf8(lratPath), /*write=*/false);

                        std::string cnfText, lratText, ioErr;
                        if (!readFileStrictText(cnfPath, cnfText, ioErr) ||
                            !readFileStrictText(lratPath, lratText, ioErr)) {
                            r.error = ioErr;
                        } else {
                            const std::string actualHex = brass::verify::sha256_string(cnfText).hex();
                            if (actualHex != e.cnfSha256) {
                                r.error = "cnf_sha256 mismatch for '" + e.cnfFile + "' (expected " +
                                          e.cnfSha256 + ", got " + actualHex + ")";
                            } else {
                                brass::verify::SatProof satProof;
                                std::string parseErr;
                                if (!parseDimacsCnf(cnfText, satProof, parseErr) ||
                                    !parseLratSteps(lratText, satProof, parseErr)) {
                                    r.error = parseErr;
                                } else {
                                    const auto chk = brass::verify::verify_lrat_proof(satProof);
                                    if (!chk.valid) {
                                        r.error = "LRAT proof verification failed: " + chk.diagnostic;
                                    } else if (chk.steps_checked != e.proofSteps ||
                                               chk.hints_checked != e.proofHints) {
                                        r.error = "proof step/hint count mismatch (manifest " +
                                                  std::to_string(e.proofSteps) + "/" + std::to_string(e.proofHints) +
                                                  ", actual " + std::to_string(chk.steps_checked) + "/" +
                                                  std::to_string(chk.hints_checked) + ")";
                                    } else {
                                        r.ok = true;
                                        ++lratCount;
                                        totalSteps += chk.steps_checked;
                                        totalHints += chk.hints_checked;
                                    }
                                }
                            }
                        }
                    }
                } else if (e.certKind == "ConstantFalse") {
                    if (requireLrat) {
                        r.error = "ConstantFalse entry rejected under requireLrat";
                    } else if (!e.cnfFile.empty() || !e.lratFile.empty() || !cnfShaZero ||
                               e.proofSteps != 0 || e.proofHints != 0) {
                        r.error = "ConstantFalse entry carries unexpected CNF/LRAT payload or counts";
                    } else {
                        r.ok = true;
                        ++cfCount;
                    }
                } else {
                    r.error = "unsupported or unchecked cert_kind '" + e.certKind + "'";
                }

                if (!r.ok) {
                    ok = false;
                    if (topErr.empty()) topErr = r.error;
                }
                results.push_back(std::move(r));
            }

            if (ok && requireLrat && (lratCount == 0 || cfCount > 0)) {
                ok = false;
                topErr = "bundle failed requireLrat (must contain only verified LratSatProof entries)";
            }
        }
    } catch (const std::exception& ex) {
        ok = false;
        topErr = std::string("internal error during verifyBundle: ") + ex.what();
    }

    const double elapsedMs = util::currentTimeMs() - t0;

    ObjectBuilder o;
    o.set("ok", ev::fromBool(ok));
    {
        ev::Persistent fmt(ev::fromUtf8("brass-proof-bundle-v1"));
        ev::Persistent dir(ev::fromUtf8(bundleDir));
        o.set("format", fmt.get());
        o.set("bundleDir", dir.get());
    }
    o.set("requireLrat", ev::fromBool(requireLrat));
    o.set("entriesVerified", ev::fromDouble(static_cast<double>(lratCount + cfCount)));
    o.set("lratEntries", ev::fromDouble(static_cast<double>(lratCount)));
    o.set("constantFalseEntries", ev::fromDouble(static_cast<double>(cfCount)));
    o.set("totalProofSteps", ev::fromDouble(static_cast<double>(totalSteps)));
    o.set("totalProofHints", ev::fromDouble(static_cast<double>(totalHints)));
    o.set("elapsedMs", ev::fromDouble(elapsedMs));
    if (!topErr.empty()) {
        ev::Persistent er(ev::fromUtf8(topErr));
        o.set("error", er.get());
    }
    {
        ev::Persistent arr(hostArrayOf(results.size(), [&](size_t i) -> Value {
            const auto& r = results[i];
            ObjectBuilder eb;
            ev::Persistent st(ev::fromUtf8(r.stage));
            ev::Persistent fn(ev::fromUtf8(r.functionName));
            ev::Persistent vc(ev::fromUtf8(r.vc));
            ev::Persistent ck(ev::fromUtf8(r.certKind));
            ev::Persistent vs(ev::fromUtf8(r.vcSmt2Sha256));
            ev::Persistent cs(ev::fromUtf8(r.cnfSha256));
            eb.set("stage", st.get());
            eb.set("function", fn.get());
            eb.set("vc", vc.get());
            eb.set("certKind", ck.get());
            eb.set("ok", ev::fromBool(r.ok));
            eb.set("proofSteps", ev::fromDouble(static_cast<double>(r.proofSteps)));
            eb.set("proofHints", ev::fromDouble(static_cast<double>(r.proofHints)));
            eb.set("vcSmt2Sha256", vs.get());
            eb.set("cnfSha256", cs.get());
            if (!r.error.empty()) {
                ev::Persistent er(ev::fromUtf8(r.error));
                eb.set("error", er.get());
            }
            return eb.get();
        }));
        o.set("entries", arr.get());
    }
    return o.get();
}

}  // namespace bro::bronze_host
