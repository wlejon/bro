#pragma once

#include "webgl/essl/essl_ast.h"

#include <deque>
#include <string>
#include <string_view>
#include <vector>

namespace bro::webgl::essl {

struct Hidden;  // the macros a token is not to be replaced by again

struct Token {
    enum class Kind : uint8_t { End, Name, Int, Uint, Float, Punct } kind = Kind::End;
    bool lineStart = false;
    bool spaceBefore = false;
    int line = 1;
    std::string_view text;
    const Hidden* hidden = nullptr;
    bool is(std::string_view s) const { return text == s && kind != Kind::End; }
};

/// The source after its directives and macros: what is left to parse. The
/// tokens' text lies in `source` and `made`.
struct Preprocessed {
    Dialect dialect = Dialect::Es100;
    uint8_t asked = 0;          // the extensions `#extension` turned on, a set of Extension
    bool invariantAll = false;  // #pragma STDGL invariant(all)
    std::vector<Token> tokens;  // the last is End
    std::string source;
    std::deque<std::string> made;
};

/// Throws CompileError.
void preprocess(std::string_view source, Stage stage, const Limits& limits, Preprocessed& out);

} // namespace bro::webgl::essl
