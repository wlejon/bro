#pragma once

#include "webgpu/wgsl/wgsl_ast.h"
#include "webgpu/wgsl/wgsl_syntax.h"

#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace bro::webgpu::wgsl {

/// Makes a Module of a tree of syntax, and says what is wrong with it. A
/// declaration is checked when it is first named, wherever it is; an error ends
/// the check of the declaration it is in, and what depends on that one fails
/// without a word.
///
/// Declarations are in wgsl_check_module.cpp, types in wgsl_check_type.cpp,
/// expressions in wgsl_check_expr.cpp, calls in wgsl_check_call.cpp, statements
/// in wgsl_check_stmt.cpp, entry points and what a whole call tree does in
/// wgsl_check_entry.cpp.
class Checker {
public:
    Checker(Syntax& in, const Options& options, Module& out, std::vector<Message>& messages);
    bool run();

private:
    enum StageBits : unsigned { kVertex = 1, kFragment = 2, kCompute = 4, kEvery = 7 };

    // What a name in a function stands for: a value put in its place, or a variable.
    struct Local {
        const Expr* value = nullptr;
        const Var* var = nullptr;
    };
    using Scope = std::unordered_map<std::string_view, Local>;

    // What `break` and `continue` may leave.
    struct Jump {
        bool isLoop = false;
        bool inContinuing = false;
        uint32_t continueAt = UINT32_MAX;  // the declarations there were at the first `continue`,
        uint32_t continuingAt = 0;         // and where the continuing block starts
    };

    // What is known of a function beside its Func.
    struct FuncInfo {
        Func* func = nullptr;
        Decl* decl = nullptr;
        unsigned stages = kEvery;  // it can run in,
        std::string limitedBy;     // because of this
        Span limitedAt;
        std::vector<const Expr*> calls;
        std::vector<SampledPair> sampled;  // of module variables or of its own parameters
        std::set<const Var*> reads;        // likewise, memory
        std::set<const Var*> writes;
        bool discards = false;
        bool subgroups = false;
        int visit = 0;

        std::vector<Scope> scopes;
        std::vector<Jump> jumps;
        uint32_t order = 0;
    };

    // Counts how deep the checker is in itself.
    struct Deeper {
        Deeper(Checker& checker, Span span);
        ~Deeper() { --c.depth_; }
        Checker& c;
    };
    // While it lives, an expression that cannot be computed is no error: it is not evaluated.
    struct Unevaluated {
        Unevaluated(Checker& checker, bool on) : c(checker), n(on ? 1 : 0) { c.skipEval_ += n; }
        ~Unevaluated() { c.skipEval_ -= n; }
        Checker& c;
        int n;
    };

    [[noreturn]] static void fail(Span span, std::string text) { throw CompileError{span, std::move(text)}; }
    void report(const CompileError& e);
    void warn(Span span, std::string text);

    // --- the module
    void directives();
    void enable(std::string_view name, Span span);
    void diagnosticRule(const Attribute& a, const Span* over);  // null: a directive's
    void collect();
    void resolve(Decl& d, Span use);
    void declaration(Decl& d);
    void constant(Decl& d);
    void overrideConstant(Decl& d);
    void variable(Decl& d);
    void uniformLayout(const Type* t, Span span) const;
    void structure(Decl& d);
    void signature(Decl& d);
    void body(FuncInfo& info);
    void constAssert(const Syn* s);
    void allow(const Attributes& attributes, std::initializer_list<std::string_view> names, const char* what) const;
    static const Attribute* find(const Attributes& attributes, std::string_view name);
    int64_t attributeInt(const Attribute& a, int64_t least, int64_t most);
    std::string_view attributeWord(const Attribute& a, size_t i) const;
    IoAttributes ioAttributes(const Attributes& attributes, const Type* type, Span span);

    // --- entry points
    bool finish();
    void visit(FuncInfo& info);
    void checkCall(FuncInfo& info, const Expr& call);
    void entryPoint(FuncInfo& info);
    void ioSlots(EntryPoint& e, const Type* type, const IoAttributes& io, const std::string& name, Span span, int param);
    void ioSlot(EntryPoint& e, IoSlot slot, Span span) const;
    void overridesOf(const Expr* e, std::vector<const Var*>& out) const;
    void overridesOf(const Type* t, std::vector<const Var*>& out) const;

    // --- names
    const Local* local(std::string_view name) const;
    Decl* global(std::string_view name) const;
    void declareLocal(std::string_view name, Span span, Local what);
    Var& makeVar(std::string_view name, Var::Kind kind, const Type* type, Span span);
    void uses(const Var* v, Span span);
    void limit(unsigned stages, const std::string& what, Span span);

    // --- types
    const Type* type(const Syn* s);
    const Type* predeclared(const Syn* s);  // null if there is none of the name
    const Type* textureType(const Syn* s);
    const Type* arrayType(const Syn* s);
    const Type* pointerType(const Syn* s);
    const Type* scalarArgument(const Syn* s, size_t i);
    std::string_view enumerant(const Syn* s, const char* what) const;
    void argumentCount(const Syn* s, size_t least, size_t most) const;
    void needF16(Span span) const;

    // --- expressions
    const Expr* expr(const Syn* s);             // may name memory
    const Expr* value(const Syn* s);            // never does
    const Expr* loaded(const Expr* e);
    const Expr* nameExpr(const Syn* s);
    const Expr* varExpr(const Var* v, Span span);
    const Expr* memberExpr(const Syn* s);
    const Expr* swizzle(const Expr* a, std::string_view text, Span span);
    const Expr* indexExpr(const Syn* s);
    const Expr* unaryExpr(const Syn* s);
    const Expr* binaryExpr(const Syn* s);
    const Expr* shortCircuit(const Syn* s);
    const Expr* addressOf(const Syn* s);
    const Expr* deref(const Expr* a, Span span);
    // Converts the operands to what the operator takes, and says what it gives.
    const Type* operands(Op op, const Expr*& a, const Expr*& b, Span span);

    Expr* node(Expr::Kind kind, const Type* type, Span span, std::vector<const Expr*> args);
    const Expr* folded(Expr* e);
    const Expr* constExpr(const Type* type, Value value, Span span);
    const Expr* constInt(const Type* type, int64_t v, Span span);
    const Expr* convert(const Expr* e, const Type* to, const char* what);
    const Expr* concrete(const Expr* e);
    const Expr* condition(const Syn* s, const char* what);

    // --- calls
    const Expr* callExpr(const Syn* s);
    const Expr* userCall(Decl& d, const Syn* s);
    const Expr* builtinCall(const Syn* s);
    void checkBuiltin(const Expr& e) const;
    const Expr* bitcast(const Syn* s);
    std::vector<const Expr*> arguments(const Syn* s);
    const Expr* construct(const Type* type, std::vector<const Expr*> args, Span span);
    const Expr* constructVector(const Type* type, std::vector<const Expr*> args, Span span);
    const Expr* constructMatrix(const Type* type, std::vector<const Expr*> args, Span span);
    const Expr* infer(const Syn* s);  // vec3(...), mat2x2(...), array(...); null if it is none of them

    // --- statements. Each gives the ways it can end, as bits.
    enum Ends : unsigned { kNext = 1, kBreak = 2, kContinue = 4, kReturn = 8 };
    unsigned block(const SynBlock& in, Block& out);
    unsigned statements(const SynBlock& in, Block& out);
    unsigned statement(const SynStmt& s, Block& out);
    void declarationStatement(const SynStmt& s, Block& out);
    void assignment(const SynStmt& s, Block& out);
    void callStatement(const SynStmt& s, Block& out);
    unsigned switchStatement(const SynStmt& s, Block& out);
    unsigned loopStatement(const SynStmt& s, Block& out);
    void jump(const SynStmt& s) const;
    unsigned returnStatement(const SynStmt& s, Block& out);
    Stmt& add(Block& out, Stmt::Kind kind, Span span);
    Jump* nearestLoop();

    Syntax& in_;
    const Options& options_;
    Module& out_;
    std::vector<Message>& messages_;
    TypeTable& types_;

    std::unordered_map<std::string_view, Decl*> decls_;
    std::deque<FuncInfo> infos_;
    std::unordered_map<const Func*, FuncInfo*> infoOf_;
    std::unordered_map<int, const Var*> overrideIds_;
    FuncInfo* fn_ = nullptr;  // the function whose body is being checked
    bool f16_ = false, clipDistances_ = false, dualSource_ = false, subgroups_ = false, primitiveIndex_ = false;
    bool failed_ = false;
    int depth_ = 0;
    int skipEval_ = 0;
};

/// `vec3` or `vec3f`: its width and the letter after it, or 0. False if it is
/// no vector's name.
bool vectorName(std::string_view name, int& width, char& suffix);
bool matrixName(std::string_view name, int& cols, int& rows, char& suffix);

} // namespace bro::webgpu::wgsl
