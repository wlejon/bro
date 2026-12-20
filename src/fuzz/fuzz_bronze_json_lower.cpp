// ASan+UBSan fuzz harness for Bronze's untrusted-input parsers and compiler
// front-end stages:
//   - Selector 0: bronze::json::parse (UTF-16 units, deep nesting, lone surrogates, numbers)
//   - Selector 1: bronze::regex::compile + search + matchAt (pattern + haystack split)
//   - Selector 2: bronze Lexer -> Parser -> lowerModule -> il::verify (JS)
//   - Selector 3: bronze Lexer -> Parser -> lowerModule -> il::verify (TS)

#include "fuzz_driver.h"

#include "il/verifier.h"
#include "json/json.h"
#include "lex/lexer.h"
#include "lower/lower.h"
#include "parse/parser.h"
#include "regex/regex.h"
#include "support/diagnostics.h"
#include "support/source.h"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace {

bronze::json::Units bytesToUtf16(const uint8_t* p, size_t n, bool rawPairs) {
    bronze::json::Units out;
    if (rawPairs && n >= 2) {
        const size_t count = n / 2;
        out.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            out.push_back(static_cast<char16_t>(uint16_t(p[2 * i]) | (uint16_t(p[2 * i + 1]) << 8)));
        }
    } else {
        out.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            out.push_back(static_cast<char16_t>(p[i]));
        }
    }
    return out;
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 3) return 0;
    const uint8_t selector = data[0] % 4u;
    const uint8_t flagsByte = data[1];
    const uint8_t* payload = data + 2;
    const size_t n = std::min<size_t>(size - 2, 4096);

    switch (selector) {
        case 0: {
            // Bronze RFC 8259 / ECMA-262 JSON.parse on both ASCII/Latin-1 and
            // raw UTF-16 code units (including lone surrogates & deep nesting).
            bronze::json::Units units = bytesToUtf16(payload, n, (flagsByte & 1u) != 0);
            std::string err;
            (void)bronze::json::parse(units, err);
            break;
        }
        case 1: {
            // Bronze RegExp compile + search + matchAt on fuzzed pattern and haystack.
            bronze::regex::Flags flags;
            flags.ignoreCase = (flagsByte & 1u) != 0;
            flags.multiline = (flagsByte & 2u) != 0;
            flags.dotAll = (flagsByte & 4u) != 0;
            if (flagsByte & 8u) flags.unicode = true;
            else if (flagsByte & 16u) flags.unicodeSets = true;
            flags.sticky = (flagsByte & 32u) != 0;
            flags.hasIndices = (flagsByte & 64u) != 0;

            // Split payload at first NUL byte (or 2/3 mark) into pattern + haystack.
            size_t split = n;
            for (size_t i = 0; i < n; ++i) {
                if (payload[i] == 0) {
                    split = i;
                    break;
                }
            }
            const size_t patLen = std::min<size_t>(split == n ? (n * 2) / 3 : split, 256);
            const size_t hayStart = (split == n) ? patLen : std::min<size_t>(split + 1, n);
            const size_t hayLen = std::min<size_t>(n - hayStart, 128);

            bronze::regex::Units pat = bytesToUtf16(payload, patLen, false);
            bronze::regex::Units hay = bytesToUtf16(payload + hayStart, hayLen, (flagsByte & 128u) != 0);
            std::string err;
            auto compiled = bronze::regex::compile(pat, flags, err);
            if (compiled) {
                bronze::regex::MatchResult m;
                std::string execErr;
                (void)bronze::regex::firstCandidateIndex(*compiled, hay, 0);
                (void)bronze::regex::search(*compiled, hay, 0, m, execErr, /*extractCaptures=*/true);
                if (!hay.empty()) {
                    (void)bronze::regex::matchAt(*compiled, hay, hay.size() / 2, m, execErr, false);
                }
            }
            break;
        }
        case 2:
        case 3: {
            // Full Bronze front-end: Lexer -> Parser -> lowerModule -> il::verify.
            const bool isTs = (selector == 3);
            std::string srcText(reinterpret_cast<const char*>(payload), n);
            bronze::SourceBuffer src(isTs ? "fuzz.ts" : "fuzz.js", std::move(srcText));
            bronze::DiagnosticSink diags;
            bronze::Lexer lexer(src, diags);
            auto tokens = lexer.lex();
            if (diags.hasErrors()) break;
            bronze::Parser parser(std::move(tokens), diags);
            parser.setTypeScript(isTs);
            auto astMod = parser.parseModule(isTs ? "fuzz.ts" : "fuzz.js", /*forceStrict=*/(flagsByte & 1u) != 0);
            if (diags.hasErrors() || !astMod) break;
            bronze::DiagnosticSink lowerDiags;
            auto ilMod = bronze::lower::lowerModule(*astMod, lowerDiags);
            if (ilMod && !lowerDiags.hasErrors()) {
                bronze::DiagnosticSink verifyDiags;
                (void)bronze::il::verify(*ilMod, verifyDiags);
            }
            break;
        }
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::string deepBrackets = std::string(600, '[') + "1" + std::string(600, ']');
    const std::string deepParens = "let x = " + std::string(2000, '(') + "1" + std::string(2000, ')') + ";";
    const std::string deepBlocks = std::string(2000, '{') + "1;" + std::string(2000, '}');
    const std::string deepTs = "type T = " + std::string(1500, 'A') + ";";
    std::string deepGeneric = "type T = ";
    for (int i = 0; i < 1500; ++i) deepGeneric += "Array<";
    deepGeneric += "number";
    for (int i = 0; i < 1500; ++i) deepGeneric += ">";
    deepGeneric += ";";
    const std::vector<std::string> seeds = {
        std::string("\x00\x00", 2) + R"({"a":1,"b":[true,false,null,-1.25e-9,"\u0041\uD83D\uDE00"],"a":2})",
        std::string("\x00\x00", 2) + deepBrackets,
        std::string("\x00\x01", 2) + std::string("\x22\x00\x00\xD8\x22\x00", 6),  // lone surrogate in UTF-16 JSON string
        std::string("\x01\x08", 2) + "(?<w>[a-z]+)\\s+\\k<w>" + std::string("\x00", 1) + "foo foo bar",
        std::string("\x01\x10", 2) + "[[a-z]--[aeiou]]+" + std::string("\x00", 1) + "strength",
        std::string("\x01\x01", 2) + "(a+)+$" + std::string("\x00", 1) + "aaaaaaaaaaaaaaaaaaaa!",
        std::string("\x01\x00", 2) + "(?<=ab)(?=cd)cd" + std::string("\x00", 1) + "abcd",
        std::string("\x02\x00", 2) + "export function f(a = 1, ...r) { try { return a?.b ?? r[0]; } catch (e) { return e; } finally { a++; } }",
        std::string("\x02\x01", 2) + "class C extends Base { #x = 1; async *g() { for await (const v of [1,2]) yield v + this.#x; } }",
        std::string("\x02\x00", 2) + deepParens,
        std::string("\x02\x00", 2) + deepBlocks,
        std::string("\x03\x00", 2) + "interface I<T> { x: T } export function id<T>(v: T): T { return v as T; }",
        std::string("\x03\x00", 2) + deepGeneric,
        std::string("\x03\x00", 2) + deepTs,
    };
    return bro::fuzz::runStandalone("bro_fuzz_bronze_json_lower", argc, argv, seeds, 4000, 4096);
}
#endif
