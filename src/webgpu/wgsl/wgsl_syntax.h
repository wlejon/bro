#pragma once

// A module as it is written: its tokens, and the tree the parser makes of them,
// in which names are names yet. The checker makes a Module of it.

#include "webgpu/wgsl/wgsl_ast.h"

#include <deque>
#include <string_view>

namespace bro::webgpu::wgsl {

/// What is thrown where a module goes wrong. One with no text is about
/// something an earlier error has told of.
struct CompileError {
    Span span;
    std::string text;
};

struct Token {
    enum class Kind : uint8_t {
        Name, Number, Punct,
        TemplateStart, TemplateEnd,  // the < and > around a template list
        End,
    };
    Kind kind = Kind::End;
    std::string_view text;
    Span span;
};
/// The last token is an End. Throws CompileError.
std::vector<Token> tokenize(std::string_view source);

/// Whether a word is a keyword or kept for one, and so no name.
bool isReservedWord(std::string_view word);

/// An expression or a type.
struct Syn {
    enum class Kind : uint8_t {
        Literal,    // `value`, of `literal`
        Name,       // `text`, with args its template list if `templated`
        Call,       // args[0], a Name, of the others
        Member,     // args[0].text
        Index,      // args[0][args[1]]
        Unary, Binary, AddressOf, Deref,
    };
    Kind kind = Kind::Name;
    Op op = Op::None;
    bool templated = false;
    TypeKind literal = TypeKind::Bool;
    Scalar value;
    std::string_view text;
    Span span;
    std::vector<const Syn*> args;
};

struct Attribute {
    std::string_view name;
    Span span;
    std::vector<const Syn*> args;
};
using Attributes = std::vector<Attribute>;

struct SynStmt;
using SynBlock = std::vector<const SynStmt*>;

struct SynCase {
    std::vector<const Syn*> selectors;  // null: default
    SynBlock body;
    Span span;
};

struct SynStmt {
    enum class Kind : uint8_t {
        Block, Var, Let, Const, ConstAssert, Assign, Phony, Call, If, Switch, Loop, For, While, Break, BreakIf, Continue, Return, Discard,
    };
    Kind kind = Kind::Block;
    Op op = Op::None;              // of a compound assignment
    bool step = false;             // ++ or --, with no `expr`
    bool hasContinuing = false;
    Span span;
    std::string_view name;
    Span nameSpan;
    std::vector<const Syn*> qualifiers;  // of var<...>
    const Syn* type = nullptr;
    const Syn* target = nullptr;
    const Syn* expr = nullptr;
    const SynStmt* init = nullptr;    // of a for,
    const SynStmt* update = nullptr;  // and its third part
    SynBlock body;
    SynBlock other;
    SynBlock continuing;
    std::vector<SynCase> cases;
};

struct SynMember {
    std::string_view name;
    Span span;
    Attributes attributes;
    const Syn* type = nullptr;
};

struct Decl {
    enum class Kind : uint8_t { Const, Override, Var, Alias, Struct, Func, ConstAssert };
    Kind kind = Kind::Const;
    std::string_view name;
    Span span;      // of the name
    Attributes attributes;
    std::vector<const Syn*> qualifiers;
    const Syn* type = nullptr;  // a function's result
    const Syn* expr = nullptr;
    std::vector<SynMember> members;  // a function's parameters
    Attributes resultAttributes;
    SynBlock body;
    Span end;       // the closing brace of a function

    // What the checker has made of it: it is checked when it is first named.
    enum class State : uint8_t { Unseen, Busy, Done, Failed } state = State::Unseen;
    const Expr* constant = nullptr;
    const wgsl::Var* var = nullptr;
    const wgsl::Type* resolved = nullptr;
    wgsl::Func* func = nullptr;
};

struct Directive {
    enum class Kind : uint8_t { Enable, Requires, Diagnostic } kind = Kind::Enable;
    Span span;
    std::vector<Token> names;
    Attribute diagnostic;
};

/// A `@diagnostic` inside a function, and the source of what it is of.
struct ScopedRule {
    Attribute rule;
    Span over;
};

struct Syntax {
    std::vector<Token> tokens;
    std::vector<Directive> directives;
    std::vector<ScopedRule> scoped;
    std::vector<Decl*> decls;

    std::deque<Syn> exprs;
    std::deque<SynStmt> stmts;
    std::deque<Decl> declStore;
};

/// Read a module into its tree. Throws CompileError at the first thing the
/// grammar does not allow. `source` must outlive the tree.
void parseSyntax(std::string_view source, Syntax& out);

/// The severity of a `diagnostic(severity, rule)`; false if it is not one.
bool severityOf(const Attribute& diagnostic, Severity& out);

} // namespace bro::webgpu::wgsl
