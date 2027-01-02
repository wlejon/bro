#pragma once

#include "webgl/essl/essl_ast.h"
#include "webgl/essl/essl_preprocess.h"

#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace bro::webgl::essl {

/// Reads the tokens of a shader and checks them as it goes: what it makes is
/// right by the language's rules, and it throws CompileError at the first
/// thing that is not. Declarations and statements are in essl_parser.cpp,
/// expressions in essl_expr.cpp.
class Parser {
public:
    Parser(const Preprocessed& in, Stage stage, const Limits& limits, Shader& out);
    void run();

private:
    struct FuncSet { std::vector<Func*> of; };
    struct Named {
        const Var* var = nullptr;
        const StructDef* type = nullptr;
        FuncSet* funcs = nullptr;
    };
    struct Qualifiers {
        bool isConst = false, in = false, out = false, uniform = false, attribute = false, varying = false;
        bool flat = false, smooth = false, centroid = false, invariant = false, precision = false;
        bool std140 = false, shared = false, packed = false;
        int8_t rowMajor = -1;
        int location = -1;
        bool any = false;      // one that makes a declaration of what follows
        bool layout = false;
        int line = 0;
    };
    // Counts how deep the parser is in itself, for a shader made to overflow it.
    struct Deeper {
        explicit Deeper(Parser& p);
        ~Deeper() { --p.depth_; }
        Parser& p;
    };

    // --- tokens
    const Token& now() const { return in_.tokens[at_]; }
    const Token& ahead(size_t n = 1) const { return in_.tokens[std::min(at_ + n, in_.tokens.size() - 1)]; }
    bool is(std::string_view s) const { return now().text == s && now().kind != Token::Kind::End; }
    bool eat(std::string_view s);
    void need(std::string_view s);
    std::string name(const char* what);
    [[noreturn]] void fail(const std::string& message) const;
    [[noreturn]] static void fail(int line, std::string_view token, const std::string& message);

    // --- names
    void builtins();
    Var* builtin(const char* name, Type type, BuiltInVar which, bool readOnly);
    const Named* find(std::string_view name) const;
    void declare(const std::string& name, Named what, int line);
    void checkName(const std::string& name, int line) const;
    Var* makeVar(std::string name, Type type, Storage storage, int line);

    // --- declarations
    Qualifiers qualifiers();
    void layout(Qualifiers& q);
    bool builtinType(std::string_view name, Type& out) const;
    bool typeAhead() const;
    Type typeSpecifier();
    Type arraySuffix(Type t);
    int arraySize();
    const StructDef* structDefinition();
    void precisionStatement();
    void external();
    void invariantStatement();
    void uniformBlock(const Qualifiers& q);
    void globalVariables(const Qualifiers& q, Type type);
    void checkInterface(const Qualifiers& q, const Type& t, const std::string& name, int line) const;
    void function(Type ret);
    void finish();

    // --- statements
    std::vector<const Stmt*> compound(bool ownScope);
    void statement(std::vector<const Stmt*>& out);
    std::vector<const Stmt*> scoped();
    void localDeclaration(std::vector<const Stmt*>& out);
    const Expr* condition(const Var*& declared);
    void loop(std::vector<const Stmt*>& out);
    void switchStatement(std::vector<const Stmt*>& out);
    Stmt* add(std::vector<const Stmt*>& out, Stmt::Kind kind);
    void initialise(Var& v, const Expr* init, int line);

    // --- expressions
    const Expr* expression();
    const Expr* assignment();
    const Expr* ternary();
    const Expr* binary(int least);
    const Expr* unary();
    const Expr* postfix();
    const Expr* primary();
    std::vector<const Expr*> arguments();
    const Expr* number();
    const Expr* constantInt(const char* what);

    Expr* node(Expr::Kind kind, const Type& type, int line, std::vector<const Expr*> args);
    const Expr* constant(const Type& type, Value value, int line);
    const Expr* makeUnary(Op op, const Expr* a, int line);
    const Expr* makeBinary(Op op, const Expr* a, const Expr* b, int line, std::string_view text);
    const Expr* makeAssign(Op op, const Expr* to, const Expr* v, int line, std::string_view text);
    const Expr* makeIndex(const Expr* a, const Expr* i, int line);
    const Expr* makeField(const Expr* a, std::string_view field, int line);
    const Expr* makeCall(const std::string& name, std::vector<const Expr*> args, int line);
    const Expr* makeConstruct(Type type, std::vector<const Expr*> args, int line);
    bool binaryType(Op op, const Type& a, const Type& b, Type& out) const;
    void checkWritable(const Expr* e, int line) const;

    const Preprocessed& in_;
    size_t at_ = 0;
    Stage stage_;
    Dialect dialect_;
    const Limits& limits_;
    Shader& out_;
    std::vector<std::unordered_map<std::string, Named>> scopes_;
    std::deque<FuncSet> funcSets_;
    Func* func_ = nullptr;
    int depth_ = 0;
    int structDepth_ = 0;
    int loops_ = 0;
    int switches_ = 0;
    int8_t defaultRowMajor_ = 0;
};

} // namespace bro::webgl::essl
