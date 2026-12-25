// The grammar of WGSL: tokens into a tree.

#include "webgpu/wgsl/wgsl_fold.h"
#include "webgpu/wgsl/wgsl_syntax.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace bro::webgpu::wgsl {

namespace {

constexpr int kMaxNesting = 300;

struct OpText { std::string_view text; Op op; };
constexpr OpText kRelational[] = {{"==", Op::Eq}, {"!=", Op::Ne}, {"<", Op::Lt}, {">", Op::Gt}, {"<=", Op::Le}, {">=", Op::Ge}};
constexpr OpText kAdditive[] = {{"+", Op::Add}, {"-", Op::Sub}};
constexpr OpText kMultiplicative[] = {{"*", Op::Mul}, {"/", Op::Div}, {"%", Op::Mod}};
constexpr OpText kShift[] = {{"<<", Op::Shl}, {">>", Op::Shr}};
constexpr OpText kBitwise[] = {{"&", Op::And}, {"|", Op::Or}, {"^", Op::Xor}};
constexpr OpText kLogical[] = {{"&&", Op::LogAnd}, {"||", Op::LogOr}};
constexpr OpText kAssign[] = {
    {"=", Op::None}, {"+=", Op::Add}, {"-=", Op::Sub}, {"*=", Op::Mul}, {"/=", Op::Div}, {"%=", Op::Mod},
    {"&=", Op::And}, {"|=", Op::Or}, {"^=", Op::Xor}, {"<<=", Op::Shl}, {">>=", Op::Shr},
};

Span join(Span a, Span b) { return {a.begin, b.end}; }

class Parser {
public:
    explicit Parser(Syntax& out) : out_(out) {}

    void run() {
        while (directive()) {}
        while (now().kind != Token::Kind::End) {
            if (!eat(";")) declaration();
        }
    }

private:
    struct Deeper {
        explicit Deeper(Parser& parser) : p(parser) { if (++p.depth_ > kMaxNesting) p.fail("the module is nested too deeply"); }
        ~Deeper() { --p.depth_; }
        Parser& p;
    };
    // What a @diagnostic read while it lives is over ends where it does.
    struct Ranged {
        explicit Ranged(Parser& parser) : p(parser), from(parser.out_.scoped.size()) {}
        ~Ranged() {
            for (size_t i = from; i < p.out_.scoped.size(); ++i)
                if (Span& over = p.out_.scoped[i].over; !over.end) over.end = p.last().end;
        }
        Parser& p;
        size_t from;
    };

    // --- tokens
    const Token& now() const { return out_.tokens[at_]; }
    const Token& ahead() const { return out_.tokens[std::min(at_ + 1, out_.tokens.size() - 1)]; }
    static bool isText(const Token& t, std::string_view s) { return (t.kind == Token::Kind::Name || t.kind == Token::Kind::Punct) && t.text == s; }
    bool is(std::string_view s) const { return isText(now(), s); }
    bool eat(std::string_view s) {
        if (!is(s)) return false;
        ++at_;
        return true;
    }
    void need(std::string_view s) { if (!eat(s)) expected("'" + std::string(s) + "'"); }
    [[noreturn]] void fail(std::string text) const { throw CompileError{now().span, std::move(text)}; }
    [[noreturn]] void expected(const std::string& what) const {
        fail("expected " + what + (now().kind == Token::Kind::End ? std::string(", not the end of the source") : ", not '" + std::string(now().text) + "'"));
    }
    Span last() const { return out_.tokens[at_ ? at_ - 1 : 0].span; }
    Span since(Span begin) const { return join(begin, last()); }

    // A name the module gives.
    std::string_view declared(const char* what) {
        if (now().kind != Token::Kind::Name) expected(std::string("the name of ") + what);
        const std::string_view name = now().text;
        checkName(name);
        ++at_;
        return name;
    }
    void checkName(std::string_view name) const {
        if (isReservedWord(name)) fail("'" + std::string(name) + "' is a reserved word");
        if (name == "_") fail("'_' is not a name");
        if (name.substr(0, 2) == "__") fail("a name cannot start with two underscores");
    }

    template <size_t N>
    const OpText* among(const OpText (&ops)[N]) const {
        if (now().kind != Token::Kind::Punct) return nullptr;
        for (const OpText& o : ops)
            if (o.text == now().text) return &o;
        return nullptr;
    }

    // --- expressions
    Syn* node(Syn::Kind kind, Span span, std::vector<const Syn*> args = {}) {
        Syn& s = out_.exprs.emplace_back();
        s.kind = kind;
        s.span = span;
        s.args = std::move(args);
        return &s;
    }
    const Syn* binary(Op op, const Syn* a, const Syn* b) {
        Syn* s = node(Syn::Kind::Binary, join(a->span, b->span), {a, b});
        s->op = op;
        return s;
    }

    const Syn* expression() {
        Deeper deeper(*this);
        const Syn* a = unary();
        if (const OpText* o = among(kBitwise)) {
            const std::string_view text = o->text;
            while (now().kind == Token::Kind::Punct && eat(text)) a = binary(o->op, a, unary());
        } else {
            a = relational(a);
            if (const OpText* l = among(kLogical)) {
                const std::string_view text = l->text;
                while (eat(text)) a = binary(l->op, a, relational(unary()));
            }
        }
        if (among(kBitwise) || among(kLogical) || among(kRelational) || among(kShift) || among(kAdditive) || among(kMultiplicative))
            fail("'" + std::string(now().text) + "' needs parentheses to be mixed with the operator before it");
        return a;
    }
    const Syn* relational(const Syn* first) {
        const Syn* a = shift(first);
        const OpText* o = among(kRelational);
        if (!o) return a;
        ++at_;
        return binary(o->op, a, shift(unary()));
    }
    const Syn* shift(const Syn* first) {
        if (const OpText* o = among(kShift)) {
            ++at_;
            return binary(o->op, first, unary());
        }
        const Syn* a = multiplicative(first);
        while (const OpText* o = among(kAdditive)) {
            ++at_;
            a = binary(o->op, a, multiplicative(unary()));
        }
        return a;
    }
    const Syn* multiplicative(const Syn* a) {
        while (const OpText* o = among(kMultiplicative)) {
            ++at_;
            a = binary(o->op, a, unary());
        }
        return a;
    }

    const Syn* unary() {
        const Span begin = now().span;
        if (now().kind != Token::Kind::Punct) return postfix();
        const Op op = is("-") ? Op::Neg : is("!") ? Op::Not : is("~") ? Op::BitNot : Op::None;
        const bool deref = is("*"), address = is("&");
        if (op == Op::None && !deref && !address) return postfix();
        Deeper deeper(*this);
        ++at_;
        const Syn* a = unary();
        Syn* s = node(deref ? Syn::Kind::Deref : address ? Syn::Kind::AddressOf : Syn::Kind::Unary, since(begin), {a});
        s->op = op;
        return s;
    }

    const Syn* postfix() {
        const Syn* a = primary();
        for (;;) {
            if (eat("[")) {
                const Syn* i = expression();
                need("]");
                a = node(Syn::Kind::Index, since(a->span), {a, i});
            } else if (eat(".")) {
                if (now().kind != Token::Kind::Name) expected("a member's name");
                const std::string_view text = now().text;
                ++at_;
                Syn* s = node(Syn::Kind::Member, since(a->span), {a});
                s->text = text;
                a = s;
            } else {
                return a;
            }
        }
    }

    const Syn* primary() {
        if (now().kind == Token::Kind::Number) return number();
        if (is("true") || is("false")) {
            Syn* s = node(Syn::Kind::Literal, now().span);
            s->value.i = is("true");
            ++at_;
            return s;
        }
        if (eat("(")) {
            const Syn* a = expression();
            need(")");
            return a;
        }
        if (now().kind != Token::Kind::Name) expected("an expression");
        const Syn* name = typeOrName();
        if (!is("(")) return name;
        std::vector<const Syn*> args = {name};
        arguments(args);
        return node(Syn::Kind::Call, since(name->span), std::move(args));
    }

    // In parentheses, with a comma allowed at the end.
    void arguments(std::vector<const Syn*>& out) {
        need("(");
        while (!is(")")) {
            out.push_back(expression());
            if (!eat(",")) break;
        }
        need(")");
    }

    const Syn* typeOrName() {
        if (now().kind != Token::Kind::Name) expected("a type");
        checkName(now().text);
        Syn* s = node(Syn::Kind::Name, now().span);
        s->text = now().text;
        ++at_;
        if (now().kind == Token::Kind::TemplateStart) {
            s->templated = true;
            s->args = templateList();
            s->span = since(s->span);
        }
        return s;
    }

    std::vector<const Syn*> templateList() {
        std::vector<const Syn*> out;
        ++at_;
        while (now().kind != Token::Kind::TemplateEnd) {
            out.push_back(expression());
            if (!eat(",")) break;
        }
        if (now().kind != Token::Kind::TemplateEnd) expected("'>'");
        if (out.empty()) fail("a template list cannot be empty");
        ++at_;
        return out;
    }

    const Syn* number() {
        const std::string text(now().text);
        const bool hex = text.size() > 1 && (text[1] == 'x' || text[1] == 'X');
        const bool exponent = text.find_first_of(hex ? "pP" : "eE") != std::string::npos;
        const char end = text.back();
        const bool isFloat = text.find('.') != std::string::npos || exponent || (!hex && (end == 'f' || end == 'h'));
        Syn* s = node(Syn::Kind::Literal, now().span);
        errno = 0;
        if (isFloat) {
            const bool suffixed = (!hex || exponent) && (end == 'f' || end == 'h');
            s->literal = !suffixed ? TypeKind::AbstractFloat : end == 'f' ? TypeKind::F32 : TypeKind::F16;
            const std::string digits = suffixed ? text.substr(0, text.size() - 1) : text;
            const double exact = std::strtod(digits.c_str(), nullptr);
            s->value.f = s->literal == TypeKind::F32 ? static_cast<double>(std::strtof(digits.c_str(), nullptr)) : quantize(s->literal, exact);
            if (!std::isfinite(s->value.f)) fail("the number is too large for its type, " + typeText(s->literal));
            if (hex && s->value.f != exact) fail("the number is not exact in its type, " + typeText(s->literal));
        } else {
            s->literal = end == 'i' ? TypeKind::I32 : end == 'u' ? TypeKind::U32 : TypeKind::AbstractInt;
            const unsigned long long v = std::strtoull(text.c_str(), nullptr, hex ? 16 : 10);
            const unsigned long long most = s->literal == TypeKind::I32 ? 0x7FFFFFFFull : s->literal == TypeKind::U32 ? 0xFFFFFFFFull : 0x7FFFFFFFFFFFFFFFull;
            if (errno == ERANGE || v > most) fail("the number is too large for its type, " + typeText(s->literal));
            s->value.i = static_cast<int64_t>(v);
        }
        ++at_;
        return s;
    }
    static std::string typeText(TypeKind kind) {
        return kind == TypeKind::F32 ? "f32" : kind == TypeKind::F16 ? "f16" : kind == TypeKind::I32 ? "i32" : kind == TypeKind::U32 ? "u32"
             : kind == TypeKind::AbstractInt ? "abstract-int" : "abstract-float";
    }

    // --- attributes and directives
    Attributes attributes() {
        Attributes out;
        while (eat("@")) {
            const Span begin = last();
            if (now().kind != Token::Kind::Name) expected("an attribute");
            Attribute& a = out.emplace_back();
            a.name = now().text;
            ++at_;
            if (is("(")) arguments(a.args);
            a.span = since(begin);
        }
        return out;
    }

    bool directive() {
        if (eat(";")) return true;
        const Span begin = now().span;
        if (is("diagnostic")) {
            Directive& d = out_.directives.emplace_back();
            d.kind = Directive::Kind::Diagnostic;
            d.diagnostic.name = now().text;
            ++at_;
            arguments(d.diagnostic.args);
            d.span = d.diagnostic.span = since(begin);
            need(";");
            return true;
        }
        if (!is("enable") && !is("requires")) return false;
        Directive& d = out_.directives.emplace_back();
        d.kind = is("enable") ? Directive::Kind::Enable : Directive::Kind::Requires;
        ++at_;
        do {
            if (is(";") && !d.names.empty()) break;
            if (now().kind != Token::Kind::Name) expected("the name of an extension");
            d.names.push_back(now());
            ++at_;
        } while (eat(","));
        d.span = since(begin);
        need(";");
        return true;
    }

    // --- declarations
    void declaration() {
        Attributes attrs = attributes();
        if (is("enable") || is("requires") || is("diagnostic")) fail("directives come before every declaration");
        Decl& d = out_.declStore.emplace_back();
        d.attributes = std::move(attrs);
        if (is("const_assert")) {
            d.kind = Decl::Kind::ConstAssert;
            d.span = now().span;
            ++at_;
            d.expr = expression();
            need(";");
        } else if (eat("fn")) {
            function(d);
        } else if (eat("struct")) {
            d.kind = Decl::Kind::Struct;
            named(d, "a structure");
            need("{");
            while (!is("}")) {
                d.members.push_back(member("a member"));
                if (!eat(",")) break;
            }
            need("}");
        } else if (eat("alias")) {
            d.kind = Decl::Kind::Alias;
            named(d, "an alias");
            need("=");
            d.type = typeOrName();
            need(";");
        } else if (is("const") || is("override") || is("var")) {
            d.kind = is("const") ? Decl::Kind::Const : is("var") ? Decl::Kind::Var : Decl::Kind::Override;
            ++at_;
            if (d.kind == Decl::Kind::Var && now().kind == Token::Kind::TemplateStart) d.qualifiers = templateList();
            named(d, d.kind == Decl::Kind::Var ? "a variable" : "a constant");
            if (eat(":")) d.type = typeOrName();
            if (d.kind == Decl::Kind::Const) need("=");
            if (d.kind == Decl::Kind::Const || eat("=")) d.expr = expression();
            need(";");
        } else if (is("let")) {
            fail("a module's constants are 'const' or 'override', not 'let'");
        } else {
            expected("a declaration");
        }
        out_.decls.push_back(&d);
    }
    void named(Decl& d, const char* what) {
        d.span = now().span;
        d.name = declared(what);
    }
    SynMember member(const char* what) {
        SynMember m;
        m.attributes = attributes();
        m.span = now().span;
        m.name = declared(what);
        need(":");
        m.type = typeOrName();
        return m;
    }
    void function(Decl& d) {
        Ranged ranged(*this);
        d.kind = Decl::Kind::Func;
        named(d, "a function");
        need("(");
        while (!is(")")) {
            d.members.push_back(member("a parameter"));
            if (!eat(",")) break;
        }
        need(")");
        if (eat("->")) {
            d.resultAttributes = attributes();
            d.type = typeOrName();
        }
        attributesOf("a function's body");
        d.body = compound();
        d.end = last();
    }

    // Those of a statement can only be @diagnostic.
    void attributesOf(const char* what) {
        const Attributes all = attributes();
        for (const Attribute& a : all) {
            checkStatementAttribute(a, what);
            out_.scoped.push_back({a, {a.span.begin, 0}});
        }
    }
    static void checkStatementAttribute(const Attribute& a, const char* what) {
        if (a.name != "diagnostic") throw CompileError{a.span, "@" + std::string(a.name) + " is not an attribute of " + what};
        Severity severity;
        if (!severityOf(a, severity)) throw CompileError{a.span, "@diagnostic takes a severity (error, warning, info or off) and a rule"};
    }

public:
    static bool severityOf(const Attribute& a, Severity& out) {
        if (a.args.size() != 2 || a.args[0]->kind != Syn::Kind::Name || a.args[0]->templated) return false;
        const Syn* rule = a.args[1];
        if (rule->kind == Syn::Kind::Member) rule = rule->args[0];
        if (rule->kind != Syn::Kind::Name || rule->templated) return false;
        const std::string_view s = a.args[0]->text;
        if (s == "error") out = Severity::Error;
        else if (s == "warning") out = Severity::Warning;
        else if (s == "info") out = Severity::Info;
        else if (s == "off") out = Severity::Off;
        else return false;
        return true;
    }

private:
    // --- statements
    SynStmt* statement(SynStmt::Kind kind, Span span) {
        SynStmt& s = out_.stmts.emplace_back();
        s.kind = kind;
        s.span = span;
        return &s;
    }

    SynBlock compound() {
        Deeper deeper(*this);
        need("{");
        SynBlock out;
        while (!is("}")) {
            if (now().kind == Token::Kind::End) expected("'}'");
            if (const SynStmt* s = statement()) out.push_back(s);
        }
        need("}");
        return out;
    }

    // Null for an empty one.
    const SynStmt* statement() {
        Deeper deeper(*this);
        Ranged ranged(*this);
        if (eat(";")) return nullptr;
        const bool attributed = is("@");
        if (attributed) attributesOf("a statement");
        const Span begin = now().span;
        if (is("{")) {
            SynStmt* s = statement(SynStmt::Kind::Block, begin);
            s->body = compound();
            return s;
        }
        if (is("if")) return ifStatement();
        if (is("switch")) return switchStatement();
        if (is("loop")) return loopStatement();
        if (is("for")) return forStatement();
        if (eat("while")) {
            SynStmt* s = statement(SynStmt::Kind::While, begin);
            s->expr = expression();
            attributesOf("a loop's body");
            s->body = compound();
            return s;
        }
        if (attributed) expected("a statement that can have attributes");
        const SynStmt* s = nullptr;
        if (eat("break")) {
            if (is("if")) throw CompileError{since(begin), "'break if' can only be the last statement of a continuing block"};
            s = statement(SynStmt::Kind::Break, begin);
        } else if (eat("continue")) {
            s = statement(SynStmt::Kind::Continue, begin);
        } else if (eat("discard")) {
            s = statement(SynStmt::Kind::Discard, begin);
        } else if (eat("return")) {
            SynStmt* r = statement(SynStmt::Kind::Return, begin);
            if (!is(";")) r->expr = expression();
            r->span = since(begin);
            s = r;
        } else if (eat("const_assert")) {
            SynStmt* a = statement(SynStmt::Kind::ConstAssert, begin);
            a->expr = expression();
            a->span = since(begin);
            s = a;
        } else {
            s = simple(true);
        }
        need(";");
        return s;
    }

    // One a for's parentheses can hold.
    const SynStmt* simple(bool declarations) {
        const Span begin = now().span;
        if (is("var") || is("let") || is("const")) {
            if (!declarations) fail("a declaration cannot be here");
            const SynStmt::Kind kind = is("var") ? SynStmt::Kind::Var : is("let") ? SynStmt::Kind::Let : SynStmt::Kind::Const;
            SynStmt* s = statement(kind, begin);
            ++at_;
            if (kind == SynStmt::Kind::Var && now().kind == Token::Kind::TemplateStart) s->qualifiers = templateList();
            s->nameSpan = now().span;
            s->name = declared(kind == SynStmt::Kind::Var ? "a variable" : "a constant");
            if (eat(":")) s->type = typeOrName();
            if (kind != SynStmt::Kind::Var) need("=");
            if (kind != SynStmt::Kind::Var || eat("=")) s->expr = expression();
            s->span = since(begin);
            return s;
        }
        if (is("_") && isText(ahead(), "=")) {
            SynStmt* s = statement(SynStmt::Kind::Phony, begin);
            at_ += 2;
            s->expr = expression();
            s->span = since(begin);
            return s;
        }
        if (is("++") || is("--")) fail("'" + std::string(now().text) + "' goes after what it changes");
        if (now().kind == Token::Kind::Name && isReservedWord(now().text) && !is("true") && !is("false")) expected("a statement");
        const Syn* target = unary();
        if (is("++") || is("--")) {
            SynStmt* s = statement(SynStmt::Kind::Assign, begin);
            s->op = is("++") ? Op::Add : Op::Sub;
            s->step = true;
            s->target = target;
            ++at_;
            s->span = since(begin);
            return s;
        }
        if (const OpText* o = among(kAssign)) {
            SynStmt* s = statement(SynStmt::Kind::Assign, begin);
            ++at_;
            s->op = o->op;
            s->target = target;
            s->expr = expression();
            s->span = since(begin);
            return s;
        }
        if (target->kind != Syn::Kind::Call) expected("an assignment or a call");
        SynStmt* s = statement(SynStmt::Kind::Call, target->span);
        s->expr = target;
        return s;
    }

    const SynStmt* ifStatement() {
        Deeper deeper(*this);
        SynStmt* s = statement(SynStmt::Kind::If, now().span);
        need("if");
        s->expr = expression();
        s->body = compound();
        if (eat("else")) {
            if (is("if")) s->other.push_back(ifStatement());
            else s->other = compound();
        }
        return s;
    }

    const SynStmt* switchStatement() {
        SynStmt* s = statement(SynStmt::Kind::Switch, now().span);
        need("switch");
        s->expr = expression();
        attributesOf("a switch's body");
        need("{");
        while (!is("}")) {
            Ranged ranged(*this);
            SynCase c;
            c.span = now().span;
            if (eat("default")) {
                c.selectors.push_back(nullptr);
            } else {
                need("case");
                while (!is(":") && !is("{") && !is("@")) {
                    if (eat("default")) c.selectors.push_back(nullptr);
                    else c.selectors.push_back(expression());
                    if (!eat(",")) break;
                }
                if (c.selectors.empty()) expected("a case's value");
            }
            eat(":");
            attributesOf("a case's body");
            c.body = compound();
            s->cases.push_back(std::move(c));
        }
        need("}");
        return s;
    }

    const SynStmt* loopStatement() {
        SynStmt* s = statement(SynStmt::Kind::Loop, now().span);
        need("loop");
        attributesOf("a loop's body");
        need("{");
        while (!is("}")) {
            if (now().kind == Token::Kind::End) expected("'}'");
            if (eat("continuing")) {
                s->hasContinuing = true;
                attributesOf("a continuing block");
                continuing(s->continuing);
                if (!is("}")) fail("a continuing block is the last thing in its loop");
                break;
            }
            if (const SynStmt* inner = statement()) s->body.push_back(inner);
        }
        need("}");
        return s;
    }
    void continuing(SynBlock& out) {
        need("{");
        while (!is("}")) {
            if (now().kind == Token::Kind::End) expected("'}'");
            if (is("break") && isText(ahead(), "if")) {
                const Span begin = now().span;
                at_ += 2;
                SynStmt* s = statement(SynStmt::Kind::BreakIf, begin);
                s->expr = expression();
                s->span = since(begin);
                need(";");
                if (!is("}")) fail("'break if' is the last statement of its continuing block");
                out.push_back(s);
                break;
            }
            if (const SynStmt* s = statement()) out.push_back(s);
        }
        need("}");
    }

    const SynStmt* forStatement() {
        SynStmt* s = statement(SynStmt::Kind::For, now().span);
        need("for");
        need("(");
        if (!is(";")) s->init = simple(true);
        need(";");
        if (!is(";")) s->expr = expression();
        need(";");
        if (!is(")")) s->update = simple(false);
        need(")");
        attributesOf("a loop's body");
        s->body = compound();
        return s;
    }

    Syntax& out_;
    size_t at_ = 0;
    int depth_ = 0;
};

} // namespace

void parseSyntax(std::string_view source, Syntax& out) {
    out.tokens = tokenize(source);
    Parser(out).run();
}

bool severityOf(const Attribute& a, Severity& out) { return Parser::severityOf(a, out); }

} // namespace bro::webgpu::wgsl
