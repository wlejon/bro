// Fuzz harness for Bronze JS/TS lexer+parser, Bronze RegExp compiler/matcher,
// and brosearch linear-time regex compiler/matcher.

#include "fuzz_driver.h"

#include "lex/lexer.h"
#include "parse/parser.h"
#include "regex/regex.h"
#include "support/diagnostics.h"
#include "support/source.h"
#include <brosearch/regex.h>

#include <algorithm>
#include <string>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    if (!data || size < 2) return 0;
    const uint8_t selector = data[0] % 4u;
    const size_t n = std::min<size_t>(size - 1, 8192);
    std::string input(reinterpret_cast<const char*>(data + 1), n);

    switch (selector) {
        case 0:
        case 1: {
            // JS (selector 0) and TS (selector 1) lexer + recursive-descent parser.
            const bool isTs = (selector == 1);
            bronze::SourceBuffer src(isTs ? "fuzz.ts" : "fuzz.js", std::move(input));
            bronze::DiagnosticSink diags;
            bronze::Lexer lexer(src, diags);
            auto tokens = lexer.lex();
            if (!diags.hasErrors()) {
                bronze::Parser parser(std::move(tokens), diags);
                parser.setTypeScript(isTs);
                (void)parser.parseModule(isTs ? "fuzz.ts" : "fuzz.js", /*forceStrict=*/(n & 1u) != 0);
            }
            break;
        }
        case 2: {
            // Bronze ECMAScript RegExp compiler (UTF-16 units + flags).
            bronze::regex::Flags flags;
            if (n > 0) {
                const uint8_t fb = data[1];
                flags.ignoreCase = (fb & 1u) != 0;
                flags.multiline = (fb & 2u) != 0;
                flags.dotAll = (fb & 4u) != 0;
                if (fb & 8u) flags.unicode = true;
                else if (fb & 16u) flags.unicodeSets = true;
            }
            bronze::regex::Units pat;
            pat.reserve(n);
            for (size_t i = 1; i < n; ++i) pat.push_back(static_cast<char16_t>(data[1 + i]));
            std::string err;
            auto compiled = bronze::regex::compile(pat, flags, err);
            if (compiled) {
                (void)bronze::regex::firstCandidateIndex(*compiled, u"abc123 \n\u00e9", 0);
            }
            break;
        }
        case 3: {
            // brosearch Rust/ripgrep linear-time regex compiler + matcher.
            bro::search::RegexOptions opts;
            opts.size_limit = 1u << 18;
            if (n > 0) {
                opts.case_insensitive = (data[1] & 1u) != 0;
                opts.multi_line = (data[1] & 2u) != 0;
                opts.dot_matches_new_line = (data[1] & 4u) != 0;
            }
            std::string_view sv(input);
            if (!sv.empty()) sv.remove_prefix(1);
            std::string err;
            auto rx = bro::search::Regex::compile(sv, opts, &err);
            if (rx) {
                (void)rx->find_all("hello world\nfoo_bar 12345\r\n\xce\xb1\xce\xb2\xce\xb3");
            }
            break;
        }
    }
    return 0;
}

#ifndef BRO_FUZZ_LIBFUZZER
int main(int argc, char** argv) {
    const std::vector<std::string> seeds = {
        std::string("\x00", 1) + "export function f(x, ...rest) { return x?.a ?? [1, 2, ...rest]; }",
        std::string("\x00", 1) + "class A extends B { #p = 1; async *g() { yield await this.#p; } }",
        std::string("\x00", 1) + "const r = /(?<n>[a-z]+)\\1/gu; const s = `a${1 + 2}b`;",
        std::string("\x01", 1) + "interface Foo<T extends string> { readonly x?: T | number; }",
        std::string("\x01", 1) + "enum E { A = 1, B } type U<T> = T extends infer R ? R[] : never;",
        std::string("\x02\x08", 2) + "(?:[a-z&&[^aeiou]]+|\\p{L}){1,5}",
        std::string("\x02\x10", 2) + "[[a-z]--[m-z]]+\\q{ab|cd}",
        std::string("\x03\x01", 2) + "(?i)\\b[\\w&&[^0-9]]{1,8}\\b",
        std::string("\x03\x00", 2) + "[[:alpha:]\\p{Greek}]+(?:foo|bar){0,10}",
    };
    return bro::fuzz::runStandalone("bro_fuzz_bronze_search", argc, argv, seeds, 4000, 4096);
}
#endif
