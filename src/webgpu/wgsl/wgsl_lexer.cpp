// The tokens of WGSL, and which of its < and > hold template lists: that is
// decided here, by the language's own rule, before there is any grammar.

#include "webgpu/wgsl/wgsl_syntax.h"

#include <unordered_set>

namespace bro::webgpu::wgsl {

namespace {

bool isDigit(char32_t c) { return c >= '0' && c <= '9'; }
bool isHexDigit(char32_t c) { return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
bool isLineBreak(char32_t c) { return (c >= 0x0A && c <= 0x0D) || c == 0x85 || c == 0x2028 || c == 0x2029; }
bool isBlank(char32_t c) { return c == ' ' || c == '\t' || c == 0x200E || c == 0x200F || isLineBreak(c); }

// Letters beyond ASCII are taken as a class: everything but the blocks that
// hold no letters.
bool isNameStart(char32_t c) {
    if (c < 0x80) return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
    if (c < 0xC0) return c == 0xAA || c == 0xB5 || c == 0xBA;
    if (c == 0xD7 || c == 0xF7) return false;
    if (c >= 0x2000 && c <= 0x206F) return false;                    // punctuation and marks
    if (c >= 0x20A0 && c <= 0x20CF) return false;                    // currency
    if (c >= 0x2190 && c <= 0x2BFF) return false;                    // arrows, mathematics, shapes
    if (c >= 0x3000 && c <= 0x3004) return false;                    // CJK punctuation
    if (c >= 0x3008 && c <= 0x3020) return false;
    if (c >= 0xE000 && c <= 0xF8FF) return false;                    // private use
    if (c >= 0xFE00 && c <= 0xFE0F) return false;                    // variation selectors
    if (c >= 0xFFF0 && c <= 0xFFFF) return false;
    if (c >= 0x1F000 && c <= 0x1FAFF) return false;                  // pictures
    return c < 0xE0000;
}
bool isNamePart(char32_t c) { return isNameStart(c) || isDigit(c) || c == 0xB7 || (c >= 0xFE00 && c <= 0xFE0F); }

constexpr std::string_view kPuncts[] = {
    "<<=", ">>=", "<<", "<=", ">>", ">=", "==", "!=", "&&", "||", "->", "++", "--", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
    "(", ")", "[", "]", "{", "}", ";", ":", ",", ".", "@", "=", "<", ">", "+", "-", "*", "/", "%", "&", "|", "^", "!", "~",
};

class Lexer {
public:
    explicit Lexer(std::string_view source) : src_(source) {}

    std::vector<Token> run() {
        for (;;) {
            skipBlank();
            if (at_ >= src_.size()) break;
            const size_t begin = at_;
            size_t next = begin;
            const char32_t c = decode(next);
            if (isDigit(c) || (c == '.' && isDigit(peek(1)))) {
                number();
                add(Token::Kind::Number, begin);
            } else if (isNameStart(c)) {
                do at_ = next;
                while (at_ < src_.size() && isNamePart(decode(next)));
                add(Token::Kind::Name, begin);
            } else {
                punct();
            }
        }
        add(Token::Kind::End, at_);
        return std::move(tokens_);
    }

private:
    struct Candidate { size_t token; int depth; };

    [[noreturn]] void fail(size_t begin, size_t end, std::string text) const {
        throw CompileError{{static_cast<uint32_t>(begin), static_cast<uint32_t>(end)}, std::move(text)};
    }

    char32_t peek(size_t n) const { return at_ + n < src_.size() ? static_cast<unsigned char>(src_[at_ + n]) : 0; }

    // The code point at `at`, which moves past it.
    char32_t decode(size_t& at) const {
        const size_t begin = at;
        const auto byte = [&](size_t i) { return i < src_.size() ? static_cast<unsigned char>(src_[i]) : 0u; };
        const uint32_t c = byte(at++);
        if (c < 0x80) return c;
        const int more = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : 0;
        if (!more) fail(begin, begin + 1, "the source is not UTF-8");
        uint32_t code = c & (0x3Fu >> more);
        for (int i = 0; i < more; ++i) {
            const uint32_t b = byte(at++);
            if ((b & 0xC0) != 0x80) fail(begin, begin + 1, "the source is not UTF-8");
            code = code << 6 | (b & 0x3F);
        }
        return code;
    }

    void add(Token::Kind kind, size_t begin) {
        tokens_.push_back({kind, src_.substr(begin, at_ - begin), {static_cast<uint32_t>(begin), static_cast<uint32_t>(at_)}});
    }

    void skipBlank() {
        while (at_ < src_.size()) {
            size_t next = at_;
            const char32_t c = decode(next);
            if (isBlank(c)) {
                at_ = next;
            } else if (c == '/' && peek(1) == '/') {
                while (at_ < src_.size()) {
                    next = at_;
                    if (isLineBreak(decode(next))) break;
                    at_ = next;
                }
            } else if (c == '/' && peek(1) == '*') {
                const size_t begin = at_;
                int depth = 0;
                do {
                    if (at_ >= src_.size()) fail(begin, begin + 2, "the comment is not closed");
                    if (peek(0) == '/' && peek(1) == '*') { ++depth; at_ += 2; }
                    else if (peek(0) == '*' && peek(1) == '/') { --depth; at_ += 2; }
                    else ++at_;
                } while (depth);
            } else {
                return;
            }
        }
    }

    void number() {
        const size_t begin = at_;
        const auto digits = [&](bool hex) { while (hex ? isHexDigit(peek(0)) : isDigit(peek(0))) ++at_; };
        const auto exponent = [&](char32_t lower, char32_t upper) {
            if (peek(0) != lower && peek(0) != upper) return false;
            const size_t sign = peek(1) == '+' || peek(1) == '-' ? 1 : 0;
            if (!isDigit(peek(1 + sign))) return false;
            at_ += 1 + sign;
            digits(false);
            return true;
        };
        bool isFloat = false;
        if (peek(0) == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
            at_ += 2;
            const size_t first = at_;
            digits(true);
            size_t count = at_ - first;
            if (peek(0) == '.') {
                ++at_;
                const size_t fraction = at_;
                digits(true);
                count += at_ - fraction;
                isFloat = true;
            }
            if (!count) fail(begin, at_, "a hexadecimal number has no digits");
            if (exponent('p', 'P')) {
                if (peek(0) == 'f' || peek(0) == 'h') ++at_;
            } else if (!isFloat && (peek(0) == 'i' || peek(0) == 'u')) {
                ++at_;
            }
        } else {
            digits(false);
            const size_t whole = at_ - begin;
            if (peek(0) == '.') { ++at_; digits(false); isFloat = true; }
            isFloat = exponent('e', 'E') || isFloat;
            if (!isFloat && whole > 1 && src_[begin] == '0' && peek(0) != 'f' && peek(0) != 'h') fail(begin, at_, "a decimal integer cannot start with 0");
            if (peek(0) == 'f' || peek(0) == 'h' || (!isFloat && (peek(0) == 'i' || peek(0) == 'u'))) ++at_;
        }
        if (isDigit(peek(0)) || (peek(0) && peek(0) < 0x80 && isNameStart(peek(0)))) fail(begin, at_ + 1, "this is not a number");
    }

    void punct() {
        const size_t begin = at_;
        const char c = src_[at_];
        const char after = static_cast<char>(peek(1));
        if (c == '<' && !tokens_.empty() && tokens_.back().kind == Token::Kind::Name && after != '<' && after != '=') {
            open_.push_back({tokens_.size(), depth_});
            ++at_;
            add(Token::Kind::Punct, begin);
            return;
        }
        if (c == '>' && !open_.empty() && open_.back().depth == depth_) {
            tokens_[open_.back().token].kind = Token::Kind::TemplateStart;
            open_.pop_back();
            ++at_;
            add(Token::Kind::TemplateEnd, begin);
            return;
        }
        std::string_view text;
        for (const std::string_view p : kPuncts)
            if (src_.substr(at_, p.size()) == p) { text = p; break; }
        if (text.empty()) {
            size_t next = at_;
            decode(next);
            fail(at_, next, "'" + std::string(src_.substr(at_, next - at_)) + "' has no meaning here");
        }
        at_ += text.size();
        add(Token::Kind::Punct, begin);

        const auto closeInner = [&] { while (!open_.empty() && open_.back().depth >= depth_) open_.pop_back(); };
        if (text == "(" || text == "[") {
            ++depth_;
        } else if (text == ")" || text == "]") {
            closeInner();
            if (depth_) --depth_;
        } else if (text == "&&" || text == "||") {
            closeInner();
        } else if (text == ";" || text == "{" || text == ":" || (text.back() == '=' && text != "==" && text != "!=" && text != "<=" && text != ">=")) {
            open_.clear();
            depth_ = 0;
        }
    }

    std::string_view src_;
    size_t at_ = 0;
    std::vector<Token> tokens_;
    std::vector<Candidate> open_;
    int depth_ = 0;
};

} // namespace

std::vector<Token> tokenize(std::string_view source) { return Lexer(source).run(); }

bool isReservedWord(std::string_view word) {
    static const std::unordered_set<std::string_view> kWords = {
        // Keywords.
        "alias", "break", "case", "const", "const_assert", "continue", "continuing", "default", "diagnostic", "discard", "else", "enable",
        "false", "fn", "for", "if", "let", "loop", "override", "requires", "return", "struct", "switch", "true", "var", "while",
        // Words kept for later.
        "NULL", "Self", "abstract", "active", "alignas", "alignof", "as", "asm", "asm_fragment", "async", "attribute", "auto", "await",
        "become", "cast", "catch", "class", "co_await", "co_return", "co_yield", "coherent", "column_major", "common", "compile",
        "compile_fragment", "concept", "const_cast", "consteval", "constexpr", "constinit", "crate", "debugger", "decltype", "delete",
        "demote", "demote_to_helper", "do", "dynamic_cast", "enum", "explicit", "export", "extends", "extern", "external", "fallthrough",
        "filter", "final", "finally", "friend", "from", "fxgroup", "get", "goto", "groupshared", "highp", "impl", "implements", "import",
        "inline", "instanceof", "interface", "layout", "lowp", "macro", "macro_rules", "match", "mediump", "meta", "mod", "module",
        "move", "mut", "mutable", "namespace", "new", "nil", "noexcept", "noinline", "nointerpolation", "non_coherent", "noncoherent",
        "noperspective", "null", "nullptr", "of", "operator", "package", "packoffset", "pass", "patch", "pixelfragment", "precise",
        "precision", "premerge", "priv", "protected", "pub", "public", "readonly", "ref", "regardless", "register", "reinterpret_cast",
        "require", "resource", "restrict", "self", "set", "shared", "sizeof", "smooth", "snorm", "static", "static_assert", "static_cast",
        "std", "subroutine", "super", "target", "template", "this", "thread_local", "throw", "trait", "try", "type", "typedef", "typeid",
        "typename", "typeof", "union", "unless", "unorm", "unsafe", "unsized", "use", "using", "varying", "virtual", "volatile", "wgsl",
        "where", "with", "writeonly", "yield",
    };
    return kWords.count(word) != 0;
}

} // namespace bro::webgpu::wgsl
