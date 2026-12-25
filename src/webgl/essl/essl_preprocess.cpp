// The preprocessor of GLSL ES: tokens, conditions, macros, #version and
// #extension. A macro is replaced as in C, each token remembering the macros it
// came out of so that none is replaced within itself.

#include "webgl/essl/essl_preprocess.h"

#include <algorithm>
#include <cstdlib>
#include <unordered_map>

namespace bro::webgl::essl {

struct Hidden {
    const void* macro;
    const Hidden* next;
};

namespace {

// Macros can multiply without bound; a shader is not this large.
constexpr size_t kMaxTokens = 2'000'000;
constexpr int kMaxDepth = 400;

constexpr std::pair<std::string_view, Extension> kExtensions[] = {
    {"GL_OES_standard_derivatives", kDerivatives}, {"GL_EXT_shader_texture_lod", kTextureLod}, {"GL_EXT_frag_depth", kFragDepth}, {"GL_EXT_draw_buffers", kDrawBuffers}};

[[noreturn]] void fail(int line, std::string_view token, std::string message) {
    throw CompileError{line, std::string(token), std::move(message)};
}

bool nameStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
bool digit(char c) { return c >= '0' && c <= '9'; }
bool nameChar(char c) { return nameStart(c) || digit(c); }

// Lines joined by a backslash: the newline goes, and is given back after the
// next real one, so lines keep their numbers.
std::string joinLines(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 1);
    int owed = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size() && (s[i + 1] == '\n' || (s[i + 1] == '\r' && i + 2 < s.size() && s[i + 2] == '\n'))) {
            i += s[i + 1] == '\r' ? 2 : 1;
            ++owed;
            continue;
        }
        if (s[i] == '\r') {
            if (i + 1 < s.size() && s[i + 1] == '\n') continue;
            out.push_back('\n');
        } else {
            out.push_back(s[i]);
        }
        if (out.back() == '\n') {
            out.append(static_cast<size_t>(owed), '\n');
            owed = 0;
        }
    }
    return out;
}

class Lexer {
public:
    explicit Lexer(std::string_view s) : s_(s) {}

    std::vector<Token> run() {
        std::vector<Token> out;
        bool start = true, space = false;
        while (at_ < s_.size()) {
            const char c = s_[at_];
            if (c == '\n') { ++line_; ++at_; start = true; space = false; continue; }
            if (c == ' ' || c == '\t' || c == '\v' || c == '\f') { ++at_; space = true; continue; }
            if (c == '/' && peek(1) == '/') {
                while (at_ < s_.size() && s_[at_] != '\n') ++at_;
                continue;
            }
            if (c == '/' && peek(1) == '*') {
                const int from = line_;
                at_ += 2;
                while (at_ < s_.size() && !(s_[at_] == '*' && peek(1) == '/')) line_ += s_[at_++] == '\n';
                if (at_ >= s_.size()) fail(from, "/*", "the comment has no end");
                at_ += 2;
                space = true;
                continue;
            }
            Token t = next();
            t.lineStart = start;
            t.spaceBefore = space;
            start = space = false;
            out.push_back(t);
        }
        Token end;
        end.line = line_;
        end.lineStart = true;
        out.push_back(end);
        return out;
    }

private:
    char peek(size_t n) const { return at_ + n < s_.size() ? s_[at_ + n] : '\0'; }

    Token next() {
        Token t;
        t.line = line_;
        const size_t from = at_;
        const char c = s_[at_];
        if (nameStart(c)) {
            t.kind = Token::Kind::Name;
            while (at_ < s_.size() && nameChar(s_[at_])) ++at_;
        } else if (digit(c) || (c == '.' && digit(peek(1)))) {
            t.kind = number();
        } else {
            t.kind = Token::Kind::Punct;
            static const char* const kPuncts[] = {"<<=", ">>=", "++", "--", "<=", ">=", "==", "!=", "&&", "||", "^^",
                                                  "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=", "<<", ">>", "##"};
            size_t n = 1;
            for (const char* p : kPuncts) {
                const std::string_view v(p);
                if (s_.substr(at_, v.size()) == v) { n = v.size(); break; }
            }
            at_ += n;
        }
        t.text = s_.substr(from, at_ - from);
        return t;
    }

    Token::Kind number() {
        bool isFloat = false;
        if (s_[at_] == '0' && (peek(1) == 'x' || peek(1) == 'X')) {
            at_ += 2;
            while (at_ < s_.size() && (digit(s_[at_]) || (s_[at_] >= 'a' && s_[at_] <= 'f') || (s_[at_] >= 'A' && s_[at_] <= 'F'))) ++at_;
        } else {
            while (digit(peek(0))) ++at_;
            if (peek(0) == '.') { isFloat = true; ++at_; while (digit(peek(0))) ++at_; }
            if (peek(0) == 'e' || peek(0) == 'E') {
                const size_t sign = peek(1) == '+' || peek(1) == '-' ? 2 : 1;
                if (digit(peek(sign))) { isFloat = true; at_ += sign; while (digit(peek(0))) ++at_; }
            }
        }
        Token::Kind kind = isFloat ? Token::Kind::Float : Token::Kind::Int;
        if ((peek(0) == 'f' || peek(0) == 'F') && isFloat) ++at_;
        else if ((peek(0) == 'u' || peek(0) == 'U') && !isFloat) { ++at_; kind = Token::Kind::Uint; }
        if (nameChar(peek(0))) {
            const size_t from = at_;
            while (nameChar(peek(0))) ++at_;
            fail(line_, s_.substr(from, at_ - from), "not a number's ending");
        }
        return kind;
    }

    std::string_view s_;
    size_t at_ = 0;
    int line_ = 1;
};

struct Macro {
    bool function = false;
    std::vector<std::string_view> params;
    std::vector<Token> body;
    bool line = false;  // __LINE__
};

class Preprocessor {
public:
    Preprocessor(Preprocessed& out, Stage stage, const Limits& limits) : out_(out), stage_(stage), limits_(limits) {}

    void run() {
        const std::vector<Token> in = Lexer(out_.source).run();
        size_t i = 0;
        i = version(in);
        predefine();
        std::vector<Token> text;
        while (in[i].kind != Token::Kind::End) {
            if (in[i].lineStart && in[i].is("#")) {
                flush(text);
                size_t end = i + 1;
                while (!in[end].lineStart) ++end;
                directive(in, i + 1, end);
                i = end;
            } else {
                if (active()) text.push_back(in[i]);
                ++i;
            }
        }
        flush(text);
        if (!ifs_.empty()) fail(ifs_.back().line, "#if", "has no #endif");
        out_.tokens.push_back(in[i]);
    }

private:
    struct If {
        bool outer;   // what holds it is read
        bool now;     // this branch is
        bool taken;   // a branch has been
        bool otherwise;
        int line;
    };

    bool active() const { return ifs_.empty() || ifs_.back().now; }

    // `#version 300 es`, before anything else; without it the shader is ES 1.00.
    size_t version(const std::vector<Token>& in) {
        if (!in[0].is("#") || !in[1].is("version") || in[1].lineStart) return 0;
        size_t end = 2;
        while (!in[end].lineStart) ++end;
        if (end == 4 && in[2].is("300") && in[3].is("es")) out_.dialect = Dialect::Es300;
        else if (!(end == 3 && in[2].is("100"))) fail(in[0].line, end > 2 ? in[2].text : "version", "version number not supported");
        return end;
    }

    void define(std::string_view name, std::string_view value) {
        Macro m;
        Token t;
        t.kind = Token::Kind::Int;
        t.text = value;
        m.body.push_back(t);
        macros_[name] = std::move(m);
    }

    void predefine() {
        define("GL_ES", "1");
        define("__FILE__", "0");
        define("__VERSION__", out_.dialect == Dialect::Es300 ? "300" : "100");
        macros_["__LINE__"].line = true;
        if (stage_ == Stage::Fragment) define("GL_FRAGMENT_PRECISION_HIGH", "1");
        if (out_.dialect == Dialect::Es100)
            for (const auto& [e, bit] : kExtensions)
                if (limits_.extensions & bit) define(e, "1");
    }

    void flush(std::vector<Token>& text) {
        if (!text.empty()) expand(text, out_.tokens, 0);
        text.clear();
    }

    void directive(const std::vector<Token>& in, size_t i, size_t end) {
        if (i == end) return;
        const Token& name = in[i];
        const std::vector<Token> rest(in.begin() + static_cast<std::ptrdiff_t>(i) + 1, in.begin() + static_cast<std::ptrdiff_t>(end));
        if (name.is("if") || name.is("ifdef") || name.is("ifndef")) {
            bool on = false;
            if (active()) {
                if (name.is("if")) on = condition(rest, name.line);
                else {
                    if (rest.size() != 1 || rest[0].kind != Token::Kind::Name) fail(name.line, name.text, "takes one name");
                    on = (macros_.count(rest[0].text) != 0) == name.is("ifdef");
                }
            }
            ifs_.push_back({active(), on, on, false, name.line});
        } else if (name.is("elif") || name.is("else")) {
            if (ifs_.empty() || ifs_.back().otherwise) fail(name.line, name.text, "without an #if");
            If& f = ifs_.back();
            f.otherwise = name.is("else");
            f.now = f.outer && !f.taken && (f.otherwise || condition(rest, name.line));
            f.taken = f.taken || f.now;
        } else if (name.is("endif")) {
            if (ifs_.empty()) fail(name.line, name.text, "without an #if");
            ifs_.pop_back();
        } else if (!active()) {
            return;
        } else if (name.is("define")) {
            defineMacro(rest, name.line);
        } else if (name.is("undef")) {
            if (rest.size() != 1 || rest[0].kind != Token::Kind::Name) fail(name.line, "undef", "takes one name");
            macros_.erase(rest[0].text);
        } else if (name.is("error")) {
            std::string said;
            for (const Token& t : rest) said += (said.empty() ? "" : " ") + std::string(t.text);
            fail(name.line, "#error", said);
        } else if (name.is("extension")) {
            extension(rest, name.line);
        } else if (name.is("version")) {
            fail(name.line, "#version", "must be the shader's first line");
        } else if (name.is("pragma")) {
            if (rest.size() == 5 && rest[0].is("STDGL") && rest[1].is("invariant") && rest[3].is("all")) out_.invariantAll = true;
        } else if (!name.is("line")) {
            fail(name.line, name.text, "not a directive");
        }
    }

    void defineMacro(const std::vector<Token>& rest, int line) {
        if (rest.empty() || rest[0].kind != Token::Kind::Name) fail(line, "define", "takes a name");
        if (rest[0].is("defined")) fail(line, "defined", "cannot be a macro");
        Macro m;
        size_t i = 1;
        if (rest.size() > 1 && rest[1].is("(") && !rest[1].spaceBefore) {
            m.function = true;
            i = 2;
            while (i < rest.size() && !rest[i].is(")")) {
                if (!m.params.empty()) {
                    if (!rest[i].is(",") || ++i >= rest.size()) fail(line, rest[0].text, "the macro's parameters are not a list of names");
                }
                if (rest[i].kind != Token::Kind::Name) fail(line, rest[i].text, "the macro's parameters are not a list of names");
                m.params.push_back(rest[i++].text);
            }
            if (i >= rest.size()) fail(line, rest[0].text, "the macro's parameters have no ')'");
            ++i;
        }
        m.body.assign(rest.begin() + static_cast<std::ptrdiff_t>(i), rest.end());
        if (auto it = macros_.find(rest[0].text); it != macros_.end()) {
            const Macro& was = it->second;
            const bool same = was.function == m.function && was.params == m.params &&
                              std::equal(was.body.begin(), was.body.end(), m.body.begin(), m.body.end(),
                                         [](const Token& a, const Token& b) { return a.text == b.text; });
            if (!same) fail(line, rest[0].text, "the macro is already defined as something else");
            return;
        }
        macros_[rest[0].text] = std::move(m);
    }

    // No others than those of WebGL 1 are known, and those only as `limits`
    // has them: one that is only wished for is ignored.
    void extension(const std::vector<Token>& rest, int line) {
        if (rest.size() != 3 || rest[0].kind != Token::Kind::Name || !rest[1].is(":")) fail(line, "extension", "takes a name, ':' and a behaviour");
        const std::string_view name = rest[0].text, how = rest[2].text;
        if (how != "require" && how != "enable" && how != "warn" && how != "disable") fail(line, how, "not an extension's behaviour");
        for (const auto& [e, bit] : kExtensions)
            if (name == e && (limits_.extensions & bit)) {
                if (how == "disable") out_.asked &= static_cast<uint8_t>(~bit);
                else out_.asked |= bit;
                return;
            }
        if (how == "require" || (name == "all" && how == "enable")) fail(line, name, "extension is not supported");
    }

    bool hides(const Token& t, const Macro& m) const {
        for (const Hidden* h = t.hidden; h; h = h->next)
            if (h->macro == &m) return true;
        return false;
    }
    const Hidden* hide(const Hidden* in, const void* macro) {
        hidden_.push_back({macro, in});
        return &hidden_.back();
    }

    void expand(const std::vector<Token>& in, std::vector<Token>& out, int depth) {
        if (depth > kMaxDepth) fail(in[0].line, in[0].text, "macros are nested too deeply");
        std::vector<Token> stack(in.rbegin(), in.rend());
        while (!stack.empty()) {
            Token t = stack.back();
            stack.pop_back();
            const auto it = t.kind == Token::Kind::Name ? macros_.find(t.text) : macros_.end();
            if (it == macros_.end() || hides(t, it->second) ||
                (it->second.function && (stack.empty() || !stack.back().is("(")))) {
                count(1, t);
                out.push_back(t);
                continue;
            }
            const Macro& m = it->second;
            if (m.line) {
                out_.made.push_back(std::to_string(t.line));
                t.text = out_.made.back();
                t.kind = Token::Kind::Int;
                out.push_back(t);
                continue;
            }
            std::vector<Token> made;
            const Hidden* hidden = t.hidden;
            if (m.function) {
                std::vector<std::vector<Token>> args = arguments(stack, t, m, hidden);
                std::vector<std::vector<Token>> full(args.size());
                for (const Token& b : m.body) {
                    const auto p = b.kind == Token::Kind::Name ? std::find(m.params.begin(), m.params.end(), b.text) : m.params.end();
                    if (p == m.params.end()) { made.push_back(b); continue; }
                    const size_t k = static_cast<size_t>(p - m.params.begin());
                    if (full[k].empty() && !args[k].empty()) expand(args[k], full[k], depth + 1);
                    count(full[k].size(), t);
                    made.insert(made.end(), full[k].begin(), full[k].end());
                }
            } else {
                made = m.body;
            }
            count(made.size(), t);
            for (auto b = made.rbegin(); b != made.rend(); ++b) {
                Token n = *b;
                n.line = t.line;
                const Hidden* h = n.hidden;
                for (const Hidden* x = hidden; x; x = x->next) h = hide(h, x->macro);
                n.hidden = hide(h, &m);
                stack.push_back(n);
            }
        }
    }

    // The arguments of a macro, from the '(' on top of the stack to its ')'.
    // `hidden` becomes what both the name and the ')' hide.
    std::vector<std::vector<Token>> arguments(std::vector<Token>& stack, const Token& name, const Macro& m, const Hidden*& hidden) {
        stack.pop_back();
        std::vector<std::vector<Token>> args(1);
        int depth = 0;
        for (;;) {
            if (stack.empty()) fail(name.line, name.text, "the macro's arguments have no ')'");
            const Token t = stack.back();
            stack.pop_back();
            if (t.is(")") && depth == 0) {
                const Hidden* both = nullptr;
                for (const Hidden* h = hidden; h; h = h->next)
                    for (const Hidden* o = t.hidden; o; o = o->next)
                        if (o->macro == h->macro) { both = hide(both, h->macro); break; }
                hidden = both;
                break;
            }
            if (t.is(",") && depth == 0) { args.emplace_back(); continue; }
            depth += t.is("(") ? 1 : t.is(")") ? -1 : 0;
            args.back().push_back(t);
        }
        if (m.params.empty() && args.size() == 1 && args[0].empty()) args.clear();
        if (args.size() != m.params.size())
            fail(name.line, name.text, "the macro takes " + std::to_string(m.params.size()) + " arguments, not " + std::to_string(args.size()));
        return args;
    }

    void count(size_t n, const Token& t) {
        work_ += n;
        if (work_ > kMaxTokens) fail(t.line, t.text, "the macros make too large a shader");
    }

    // --- #if ---------------------------------------------------------------
    bool condition(const std::vector<Token>& rest, int line) {
        std::vector<Token> known;
        for (size_t i = 0; i < rest.size(); ++i) {
            if (!rest[i].is("defined")) { known.push_back(rest[i]); continue; }
            const bool paren = i + 1 < rest.size() && rest[i + 1].is("(");
            const size_t at = i + (paren ? 2 : 1);
            if (at >= rest.size() || rest[at].kind != Token::Kind::Name || (paren && (at + 1 >= rest.size() || !rest[at + 1].is(")"))))
                fail(line, "defined", "takes a name");
            Token t = rest[i];
            t.kind = Token::Kind::Int;
            t.text = macros_.count(rest[at].text) ? "1" : "0";
            known.push_back(t);
            i = at + (paren ? 1 : 0);
        }
        cond_.clear();
        if (!known.empty()) expand(known, cond_, 0);
        condAt_ = 0;
        condLine_ = line;
        condDepth_ = 0;
        const int64_t v = binary(0, true);
        if (condAt_ != cond_.size()) fail(line, cond_[condAt_].text, "not part of a condition");
        return v != 0;
    }

    static int precedence(std::string_view op) {
        static const std::unordered_map<std::string_view, int> kOf = {
            {"||", 1}, {"&&", 2}, {"|", 3}, {"^", 4}, {"&", 5}, {"==", 6}, {"!=", 6}, {"<", 7}, {">", 7}, {"<=", 7}, {">=", 7},
            {"<<", 8}, {">>", 8}, {"+", 9}, {"-", 9}, {"*", 10}, {"/", 10}, {"%", 10}};
        const auto it = kOf.find(op);
        return it == kOf.end() ? 0 : it->second;
    }

    int64_t unary(bool live) {
        if (condAt_ >= cond_.size()) fail(condLine_, "#if", "the condition ends too soon");
        if (++condDepth_ > kMaxDepth) fail(condLine_, "#if", "the condition is nested too deeply");
        const Token t = cond_[condAt_++];
        int64_t v = 0;
        if (t.is("(")) {
            v = binary(0, live);
            if (condAt_ >= cond_.size() || !cond_[condAt_].is(")")) fail(condLine_, "(", "has no ')'");
            ++condAt_;
        } else if (t.is("!")) v = !unary(live);
        else if (t.is("-")) v = static_cast<int32_t>(0u - static_cast<uint32_t>(unary(live)));
        else if (t.is("+")) v = unary(live);
        else if (t.is("~")) v = static_cast<int32_t>(~unary(live));
        else if (t.kind == Token::Kind::Int || t.kind == Token::Kind::Uint) v = static_cast<int32_t>(std::strtoull(std::string(t.text).c_str(), nullptr, 0));
        else if (t.kind != Token::Kind::Name) fail(condLine_, t.text, "not part of a condition");
        --condDepth_;
        return v;  // a name that is no macro is 0
    }

    int64_t binary(int least, bool live) {
        int64_t a = unary(live);
        while (condAt_ < cond_.size()) {
            const std::string_view op = cond_[condAt_].text;
            const int p = precedence(op);
            if (p == 0 || p <= least) break;
            ++condAt_;
            const bool need = live && !(op == "&&" && !a) && !(op == "||" && a);
            const int64_t b = binary(p, need);
            const uint32_t ua = static_cast<uint32_t>(a), ub = static_cast<uint32_t>(b);
            if ((op == "/" || op == "%") && b == 0) {
                if (need) fail(condLine_, op, "divides by zero");
                a = 0;
            } else if (op == "||") a = a || b;
            else if (op == "&&") a = a && b;
            else if (op == "|") a = static_cast<int32_t>(ua | ub);
            else if (op == "^") a = static_cast<int32_t>(ua ^ ub);
            else if (op == "&") a = static_cast<int32_t>(ua & ub);
            else if (op == "==") a = a == b;
            else if (op == "!=") a = a != b;
            else if (op == "<") a = a < b;
            else if (op == ">") a = a > b;
            else if (op == "<=") a = a <= b;
            else if (op == ">=") a = a >= b;
            else if (op == "<<") a = static_cast<int32_t>(ua << (ub & 31));
            else if (op == ">>") a = static_cast<int32_t>(a) >> (ub & 31);
            else if (op == "+") a = static_cast<int32_t>(ua + ub);
            else if (op == "-") a = static_cast<int32_t>(ua - ub);
            else if (op == "*") a = static_cast<int32_t>(ua * ub);
            else if (op == "/") a = static_cast<int32_t>(a / b);
            else a = a % b;
        }
        return a;
    }

    Preprocessed& out_;
    Stage stage_;
    const Limits& limits_;
    std::unordered_map<std::string_view, Macro> macros_;  // its nodes stay where they are
    std::deque<Hidden> hidden_;
    std::vector<If> ifs_;
    size_t work_ = 0;
    std::vector<Token> cond_;
    size_t condAt_ = 0;
    int condLine_ = 0;
    int condDepth_ = 0;
};

} // namespace

void preprocess(std::string_view source, Stage stage, const Limits& limits, Preprocessed& out) {
    out.source = joinLines(source);
    Preprocessor(out, stage, limits).run();
    for (Token& t : out.tokens) t.hidden = nullptr;
}

} // namespace bro::webgl::essl
