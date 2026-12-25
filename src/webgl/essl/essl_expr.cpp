// Expressions: read by precedence, typed as they are made, and worked out where
// everything in them is constant.

#include "util/from_chars.h"
#include "webgl/essl/essl_builtins.h"
#include "webgl/essl/essl_parser.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>

namespace bro::webgl::essl {

namespace {

// How deep a tree may be: what follows it does so by recursion.
constexpr int kMaxExprDepth = 500;

struct Binary { std::string_view text; Op op; int precedence; };
constexpr Binary kBinary[] = {
    {"||", Op::LogOr, 1}, {"^^", Op::LogXor, 2}, {"&&", Op::LogAnd, 3}, {"|", Op::Or, 4}, {"^", Op::Xor, 5}, {"&", Op::And, 6},
    {"==", Op::Eq, 7}, {"!=", Op::Ne, 7}, {"<", Op::Lt, 8}, {">", Op::Gt, 8}, {"<=", Op::Le, 8}, {">=", Op::Ge, 8},
    {"<<", Op::Shl, 9}, {">>", Op::Shr, 9}, {"+", Op::Add, 10}, {"-", Op::Sub, 10}, {"*", Op::Mul, 11}, {"/", Op::Div, 11}, {"%", Op::Mod, 11},
};
constexpr Binary kAssign[] = {
    {"=", Op::None, 0}, {"+=", Op::Add, 0}, {"-=", Op::Sub, 0}, {"*=", Op::Mul, 0}, {"/=", Op::Div, 0}, {"%=", Op::Mod, 0},
    {"&=", Op::And, 0}, {"|=", Op::Or, 0}, {"^=", Op::Xor, 0}, {"<<=", Op::Shl, 0}, {">>=", Op::Shr, 0},
};
bool bitwise(Op op) { return op == Op::Mod || (op >= Op::And && op <= Op::Shr) || op == Op::BitNot; }

bool allConst(const std::vector<const Expr*>& args) {
    return std::all_of(args.begin(), args.end(), [](const Expr* e) { return e->kind == Expr::Kind::Const; });
}

// Where a component is in its set, or -1; the sets do not mix.
int component(char c, int& set) {
    static constexpr std::string_view kSets[] = {"xyzw", "rgba", "stpq"};
    for (int s = 0; s < 3; ++s)
        if (const size_t at = kSets[s].find(c); at != std::string_view::npos) {
            if (set >= 0 && set != s) return -1;
            set = s;
            return static_cast<int>(at);
        }
    return -1;
}

} // namespace

Expr* Parser::node(Expr::Kind kind, const Type& type, int line, std::vector<const Expr*> args) {
    Expr& e = out_.exprs.emplace_back();
    e.kind = kind;
    e.type = type;
    e.line = line;
    e.args = std::move(args);
    int depth = 0;
    for (const Expr* a : e.args) {
        depth = std::max<int>(depth, a->depth);
        e.effects = e.effects || a->effects;
    }
    if (depth >= kMaxExprDepth) fail(line, "expression", "is nested too deeply");
    e.depth = static_cast<uint16_t>(depth + 1);
    return &e;
}

const Expr* Parser::constant(const Type& type, Value value, int line) {
    Expr* e = node(Expr::Kind::Const, type, line, {});
    e->value = std::move(value);
    return e;
}

const Expr* Parser::expression() {
    const Expr* e = assignment();
    while (is(",")) {
        const int line = now().line;
        need(",");
        const Expr* b = assignment();
        // In GLSL ES 3.00 a sequence is no constant expression, whatever is in it.
        const bool constant = dialect_ == Dialect::Es100 && e->kind == Expr::Kind::Const && b->kind == Expr::Kind::Const;
        e = constant ? b : node(Expr::Kind::Comma, b->type, line, {e, b});
    }
    return e;
}

const Expr* Parser::assignment() {
    Deeper deeper(*this);
    const Expr* to = ternary();
    for (const Binary& b : kAssign) {
        if (!is(b.text)) continue;
        const int line = now().line;
        need(b.text);
        return makeAssign(b.op, to, assignment(), line, b.text);
    }
    return to;
}

const Expr* Parser::ternary() {
    const Expr* c = binary(0);
    if (!is("?")) return c;
    const int line = now().line;
    need("?");
    const Expr* a = assignment();  // the grammar's own: a sequence needs no parentheses here, but none is lost by this
    while (is(",")) { need(","); const Expr* b = assignment(); a = node(Expr::Kind::Comma, b->type, line, {a, b}); }
    need(":");
    const Expr* b = assignment();
    if (!(c->type == vec(Basic::Bool, 1))) fail(line, "?", "the condition is a " + typeName(c->type) + ", not a bool");
    if (!(a->type == b->type)) fail(line, "?", "chooses between a " + typeName(a->type) + " and a " + typeName(b->type));
    if (a->type.isArray() || a->type.basic == Basic::Sampler || contains(a->type, Basic::Sampler)) fail(line, "?", "cannot choose a " + typeName(a->type));
    if (c->kind == Expr::Kind::Const) {
        const Expr* taken = c->value[0].u ? a : b;
        // A sequence of one: the value, and no longer a variable to write to.
        return taken->kind == Expr::Kind::Const ? taken : node(Expr::Kind::Comma, taken->type, line, {taken});
    }
    return node(Expr::Kind::Ternary, a->type, line, {c, a, b});
}

const Expr* Parser::binary(int least) {
    const Expr* a = unary();
    for (;;) {
        const Binary* op = nullptr;
        if (now().kind == Token::Kind::Punct)
            for (const Binary& b : kBinary)
                if (is(b.text)) op = &b;
        if (!op || op->precedence <= least) return a;
        const int line = now().line;
        need(op->text);
        a = makeBinary(op->op, a, binary(op->precedence), line, op->text);
    }
}

const Expr* Parser::unary() {
    Deeper deeper(*this);
    static constexpr Binary kUnary[] = {{"++", Op::PreInc, 0}, {"--", Op::PreDec, 0}, {"-", Op::Neg, 0}, {"+", Op::Plus, 0}, {"!", Op::Not, 0}, {"~", Op::BitNot, 0}};
    for (const Binary& u : kUnary) {
        if (!is(u.text) || now().kind != Token::Kind::Punct) continue;
        const int line = now().line;
        need(u.text);
        return makeUnary(u.op, unary(), line);
    }
    return postfix();
}

const Expr* Parser::postfix() {
    const Expr* e = primary();
    for (;;) {
        const int line = now().line;
        if (eat("[")) {
            const Expr* i = expression();
            need("]");
            e = makeIndex(e, i, line);
        } else if (eat(".")) {
            const std::string field = now().kind == Token::Kind::Name ? std::string(now().text) : "";
            if (field.empty()) fail("a member's name is expected");
            ++at_;
            if (is("(")) {
                need("(");
                if (field != "length" || !e->type.isArray() || dialect_ == Dialect::Es100) fail(line, field, "not a method of a " + typeName(e->type));
                need(")");
                Scalar n;
                n.i = e->type.array;
                e = constant(vec(Basic::Int, 1), {n}, line);
            } else {
                e = makeField(e, field, line);
            }
        } else if (is("++") || is("--")) {
            const Op op = is("++") ? Op::PostInc : Op::PostDec;
            ++at_;
            e = makeUnary(op, e, line);
        } else {
            return e;
        }
    }
}

const Expr* Parser::number() {
    const Token t = now();
    ++at_;
    const std::string text(t.text);
    Scalar v;
    if (t.kind == Token::Kind::Float) {
        if (dialect_ == Dialect::Es100 && (text.back() == 'f' || text.back() == 'F')) fail(t.line, text, "a float's suffix is of GLSL ES 3.00");
        double d = 0;
        const char* end = text.data() + text.size() - (text.back() == 'f' || text.back() == 'F' ? 1 : 0);
        if (util::from_chars(text.data(), end, d).ec == std::errc::result_out_of_range) d = std::strtod(text.c_str(), nullptr);
        v.f = static_cast<float>(d);
        return constant(vec(Basic::Float, 1), {v}, t.line);
    }
    const bool isUint = t.kind == Token::Kind::Uint;
    if (isUint && dialect_ == Dialect::Es100) fail(t.line, text, "a uint is of GLSL ES 3.00");
    const bool hex = text.size() > 1 && (text[1] == 'x' || text[1] == 'X'), octal = !hex && text.size() > 1 && text[0] == '0';
    const char* from = text.data() + (hex ? 2 : 0);
    const char* end = text.data() + text.size() - (isUint ? 1 : 0);
    if (octal && isUint && text.size() == 2) return constant(vec(Basic::Uint, 1), {v}, t.line);
    uint32_t u = 0;
    const auto r = std::from_chars(from, end, u, hex ? 16 : octal ? 8 : 10);
    if (r.ec != std::errc{} || r.ptr != end) fail(t.line, text, "not a 32-bit integer");
    v.u = u;
    return constant(vec(isUint ? Basic::Uint : Basic::Int, 1), {v}, t.line);
}

std::vector<const Expr*> Parser::arguments() {
    std::vector<const Expr*> args;
    need("(");
    if (is("void") && ahead().is(")")) ++at_;
    if (!is(")")) {
        do args.push_back(assignment());
        while (eat(","));
    }
    need(")");
    return args;
}

const Expr* Parser::primary() {
    const Token& t = now();
    const int line = t.line;
    if (t.kind == Token::Kind::Int || t.kind == Token::Kind::Uint || t.kind == Token::Kind::Float) return number();
    if (eat("(")) {
        const Expr* e = expression();
        need(")");
        return e;
    }
    if (t.kind != Token::Kind::Name) fail("syntax error");
    if (is("true") || is("false")) {
        Scalar v;
        v.u = is("true");
        ++at_;
        return constant(vec(Basic::Bool, 1), {v}, line);
    }
    const Named* named = find(t.text);
    if (Type type; (!named && builtinType(t.text, type)) || (named && named->type)) {
        type = typeSpecifier();
        if (!is("(")) fail("a type's constructor takes its arguments in '('");
        return makeConstruct(type, arguments(), line);
    }
    const std::string id(t.text);
    ++at_;
    if (is("(")) {
        if (named && named->var) fail(line, id, "is a variable, not a function");
        return makeCall(id, arguments(), line);
    }
    if (!named || !named->var) fail(line, id, named ? "is a function, not a variable" : "undeclared identifier");
    const Var* v = named->var;
    if (v->isConst) {
        Expr* e = node(Expr::Kind::Const, v->type, line, {});
        e->value = v->value;
        return e;
    }
    Expr* e = node(Expr::Kind::Var, v->type, line, {});
    e->var = v;
    return e;
}

const Expr* Parser::constantInt(const char* what) {
    const int line = now().line;
    const Expr* e = ternary();
    if (e->kind != Expr::Kind::Const || !e->type.isScalar() || !e->type.isInteger()) fail(line, what, "must be a constant integer");
    return e;
}

// --- meaning ---------------------------------------------------------------

const Expr* Parser::makeUnary(Op op, const Expr* a, int line) {
    static constexpr const char* kText[] = {"-", "+", "!", "~", "++", "--", "++", "--"};
    const char* text = kText[static_cast<int>(op) - static_cast<int>(Op::Neg)];
    const bool ok = op == Op::Not ? a->type == vec(Basic::Bool, 1) : op == Op::BitNot ? a->type.isInteger() && dialect_ == Dialect::Es300 : a->type.isNumeric();
    if (!ok) fail(line, text, "cannot be done to a " + typeName(a->type));
    if (op >= Op::PreInc) {
        checkWritable(a, line);
        Expr* e = node(Expr::Kind::Unary, a->type, line, {a});
        e->op = op;
        e->effects = true;
        return e;
    }
    if (a->kind == Expr::Kind::Const) {
        Value v;
        foldUnary(op, *a, v);
        return constant(a->type, std::move(v), line);
    }
    Expr* e = node(Expr::Kind::Unary, a->type, line, {a});
    e->op = op;
    return e;
}

bool Parser::binaryType(Op op, const Type& a, const Type& b, Type& out) const {
    if (op >= Op::LogAnd && op <= Op::LogXor) {
        out = vec(Basic::Bool, 1);
        return a == out && b == out;
    }
    if (op == Op::Eq || op == Op::Ne) {
        out = vec(Basic::Bool, 1);
        return a == b && a.basic != Basic::Void && !contains(a, Basic::Sampler) && (!a.isArray() || dialect_ == Dialect::Es300);
    }
    if (op >= Op::Lt && op <= Op::Ge) {
        out = vec(Basic::Bool, 1);
        return a == b && a.isScalar() && a.isNumeric();
    }
    if (!a.isNumeric() || !b.isNumeric()) return false;
    if (bitwise(op) && (dialect_ == Dialect::Es100 || !a.isInteger() || !b.isInteger())) return false;
    if (op == Op::Shl || op == Op::Shr) {
        out = a;
        return b.rows == 1 || a.rows == b.rows;
    }
    if (a.basic != b.basic) return false;
    if (op == Op::Mul && (a.isMatrix() || b.isMatrix()) && !a.isScalar() && !b.isScalar()) {
        if (a.isMatrix() && b.isMatrix()) { out = mat(b.cols, a.rows); return a.cols == b.rows; }
        if (a.isMatrix()) { out = vec(Basic::Float, a.rows); return a.cols == b.rows; }
        out = vec(Basic::Float, b.cols);
        return a.rows == b.rows;
    }
    out = a.isScalar() ? b : a;
    return a == b || a.isScalar() || b.isScalar();
}

const Expr* Parser::makeBinary(Op op, const Expr* a, const Expr* b, int line, std::string_view text) {
    Type type;
    if (!binaryType(op, a->type, b->type, type))
        fail(line, text, "wrong operand types: no operation '" + std::string(text) + "' takes a " + typeName(a->type) + " and a " + typeName(b->type));
    if (a->kind == Expr::Kind::Const && b->kind == Expr::Kind::Const) {
        Value v;
        if (foldBinary(op, type, *a, *b, v)) return constant(type, std::move(v), line);
    }
    Expr* e = node(Expr::Kind::Binary, type, line, {a, b});
    e->op = op;
    return e;
}

void Parser::checkWritable(const Expr* e, int line) const {
    while (e->kind == Expr::Kind::Member || e->kind == Expr::Kind::Index || e->kind == Expr::Kind::Swizzle) {
        if (e->kind == Expr::Kind::Swizzle)
            for (int i = 0; i < e->type.rows; ++i)
                for (int j = 0; j < i; ++j)
                    if (e->swizzle[i] == e->swizzle[j]) fail(line, "=", "l-value required: a component is named twice");
        e = e->args[0];
    }
    if (e->kind != Expr::Kind::Var) fail(line, "=", "l-value required: this is a value, not a variable");
    if (e->var->readOnly) fail(line, e->var->name, "l-value required: it can't be modified");
}

const Expr* Parser::makeAssign(Op op, const Expr* to, const Expr* v, int line, std::string_view text) {
    checkWritable(to, line);
    if (contains(to->type, Basic::Sampler)) fail(line, text, "cannot assign a " + typeName(to->type));
    Type type = to->type;
    const bool ok = op == Op::None ? to->type == v->type : binaryType(op, to->type, v->type, type) && type == to->type;
    if (!ok) fail(line, text, "cannot convert from '" + typeName(v->type) + "' to '" + typeName(to->type) + "'");
    Expr* e = node(Expr::Kind::Assign, to->type, line, {to, v});
    e->op = op;
    e->effects = true;
    return e;
}

const Expr* Parser::makeIndex(const Expr* a, const Expr* i, int line) {
    if (!i->type.isScalar() || !i->type.isInteger()) fail(line, "[]", "the index is a " + typeName(i->type) + ", not an integer");
    const Type& t = a->type;
    if (!t.isArray() && !t.isMatrix() && !t.isVector()) fail(line, "[]", "cannot index a " + typeName(t));
    const int n = t.isArray() ? t.array : t.isMatrix() ? t.cols : t.rows;
    const Type type = t.isArray() ? t.element() : t.isMatrix() ? t.column() : t.scalar();
    if (i->kind == Expr::Kind::Const) {
        const int64_t at = i->type.basic == Basic::Int ? static_cast<int64_t>(i->value[0].i) : static_cast<int64_t>(i->value[0].u);
        if (at < 0 || at >= n) fail(line, "[]", "index " + std::to_string(at) + " is out of range: there are " + std::to_string(n));
        if (a->kind == Expr::Kind::Const) {
            const size_t each = a->value.size() / static_cast<size_t>(n);
            const auto from = a->value.begin() + static_cast<std::ptrdiff_t>(each * static_cast<size_t>(at));
            return constant(type, Value(from, from + static_cast<std::ptrdiff_t>(each)), line);
        }
    }
    return node(Expr::Kind::Index, type, line, {a, i});
}

const Expr* Parser::makeField(const Expr* a, std::string_view field, int line) {
    if (a->type.isStruct()) {
        size_t skip = 0;
        for (size_t k = 0; k < a->type.def->fields.size(); ++k) {
            const Field& f = a->type.def->fields[k];
            const size_t n = static_cast<size_t>(componentCount(f.type));
            if (f.name == field) {
                if (a->kind == Expr::Kind::Const) {
                    const auto from = a->value.begin() + static_cast<std::ptrdiff_t>(skip);
                    return constant(f.type, Value(from, from + static_cast<std::ptrdiff_t>(n)), line);
                }
                Expr* e = node(Expr::Kind::Member, f.type, line, {a});
                e->member = static_cast<int>(k);
                return e;
            }
            skip += n;
        }
        fail(line, field, "no such field in structure " + a->type.def->name);
    }
    if (!a->type.isVector()) fail(line, field, "a " + typeName(a->type) + " has no fields");
    if (field.size() > 4) fail(line, field, "illegal vector field selection");
    int set = -1;
    uint8_t at[4] = {0, 0, 0, 0};
    for (size_t k = 0; k < field.size(); ++k) {
        const int c = component(field[k], set);
        if (c < 0 || c >= a->type.rows) fail(line, field, "illegal vector field selection");
        at[k] = static_cast<uint8_t>(c);
    }
    const Type type = vec(a->type.basic, static_cast<int>(field.size()));
    if (a->kind == Expr::Kind::Const) {
        Value v;
        for (size_t k = 0; k < field.size(); ++k) v.push_back(a->value[at[k]]);
        return constant(type, std::move(v), line);
    }
    const Expr* of = a;
    if (a->kind == Expr::Kind::Swizzle) {
        for (size_t k = 0; k < field.size(); ++k) at[k] = a->swizzle[at[k]];
        of = a->args[0];
    }
    Expr* e = node(Expr::Kind::Swizzle, type, line, {of});
    std::copy(at, at + 4, e->swizzle);
    return e;
}

const Expr* Parser::makeCall(const std::string& name, std::vector<const Expr*> args, int line) {
    const auto it = scopes_[1].find(name);
    const Named* named = it == scopes_[1].end() ? nullptr : &it->second;
    if (const Named* nearer = find(name); nearer && nearer->var) fail(line, name, "is a variable, not a function");
    if (named && named->funcs) {
        for (Func* f : named->funcs->of) {
            if (f->params.size() != args.size()) continue;
            bool same = true;
            for (size_t k = 0; k < args.size(); ++k) same = same && args[k]->type == f->params[k]->type;
            if (!same) continue;
            for (size_t k = 0; k < args.size(); ++k)
                if (f->params[k]->storage != Storage::ParamIn) checkWritable(args[k], line);
            if (func_ && std::find(func_->calls.begin(), func_->calls.end(), f) == func_->calls.end()) func_->calls.push_back(f);
            Expr* e = node(Expr::Kind::Call, f->ret, line, std::move(args));
            e->func = f;
            e->effects = true;
            return e;
        }
    }
    if (const auto b = findBuiltin(name, args, dialect_, stage_)) {
        if (dialect_ == Dialect::Es100) {
            const bool derivative = b->fn == Fn::DFdx || b->fn == Fn::DFdy || b->fn == Fn::Fwidth;
            if (derivative && !(in_.asked & kDerivatives)) fail(line, name, "needs '#extension GL_OES_standard_derivatives : enable'");
            if (name.ends_with("EXT") && !(in_.asked & kTextureLod)) fail(line, name, "needs '#extension GL_EXT_shader_texture_lod : enable'");
        }
        if (b->out >= 0) checkWritable(args[static_cast<size_t>(b->out)], line);
        if (b->texture.offset) {
            // After the coordinate, and the level or the two gradients.
            const size_t k = 2 + (b->fn == Fn::TexelFetch || b->texture.lod ? 1 : b->texture.grad ? 2 : 0);
            if (args[k]->kind != Expr::Kind::Const) fail(line, name, "the offset must be constant");
            for (const Scalar v : args[k]->value)
                if (v.i < -8 || v.i > 7) fail(line, name, "the offset must be from -8 to 7");
        }
        if (b->out < 0 && allConst(args)) {
            Value v;
            if (foldBuiltin(b->fn, b->type, args, v)) return constant(b->type, std::move(v), line);
        }
        Expr* e = node(Expr::Kind::Builtin, b->type, line, std::move(args));
        e->fn = b->fn;
        e->texture = b->texture;
        e->effects = e->effects || b->out >= 0 || b->fn == Fn::Texture || b->fn == Fn::TexelFetch || b->fn == Fn::Inverse;
        return e;
    }
    std::string took;
    for (const Expr* a : args) took += (took.empty() ? "" : ", ") + typeName(a->type);
    const bool known = (named && named->funcs) || isBuiltin(name, dialect_);
    fail(line, name, known ? "no matching overloaded function found: none takes (" + took + ")" : "undeclared function");
}

const Expr* Parser::makeConstruct(Type type, std::vector<const Expr*> args, int line) {
    const std::string name = typeName(type);
    if (type.isArray()) {
        if (type.array < 0) type.array = static_cast<int>(args.size());
        if (args.empty() || static_cast<size_t>(type.array) != args.size()) fail(line, name, "the constructor takes " + std::to_string(type.array) + " elements, not " + std::to_string(args.size()));
        for (const Expr* a : args)
            if (!(a->type == type.element())) fail(line, name, "an element is a " + typeName(a->type));
    } else if (type.isStruct()) {
        if (type.def->hasSampler) fail(line, name, "a structure with a sampler cannot be made");
        if (args.size() != type.def->fields.size()) fail(line, name, "the constructor takes " + std::to_string(type.def->fields.size()) + " arguments, not " + std::to_string(args.size()));
        for (size_t k = 0; k < args.size(); ++k)
            if (!(args[k]->type == type.def->fields[k].type)) fail(line, name, "'" + type.def->fields[k].name + "' is a " + typeName(type.def->fields[k].type) + ", not a " + typeName(args[k]->type));
    } else {
        if (type.basic == Basic::Void || type.basic == Basic::Sampler) fail(line, name, "cannot be constructed");
        if (args.empty()) fail(line, name, "the constructor has no arguments");
        const size_t want = static_cast<size_t>(type.cols) * type.rows;
        size_t have = 0;
        for (const Expr* a : args) {
            const Type& t = a->type;
            if (t.isArray() || t.basic == Basic::Void || t.basic >= Basic::Sampler) fail(line, name, "cannot be made of a " + typeName(t));
            if (t.isMatrix() && type.isMatrix() && args.size() > 1) fail(line, name, "a matrix from a matrix takes no other argument");
            if (have >= want) fail(line, name, "too many arguments");
            have += static_cast<size_t>(t.cols) * t.rows;
        }
        const bool whole = args.size() == 1 && (args[0]->type.isScalar() || (args[0]->type.isMatrix() && type.isMatrix()));
        if (!whole && have < want) fail(line, name, "not enough data provided for construction");
        if (args.size() == 1 && args[0]->type == type && args[0]->kind == Expr::Kind::Const) return args[0];
    }
    if (allConst(args)) {
        Value v;
        foldConstruct(type, args, v);
        return constant(type, std::move(v), line);
    }
    return node(Expr::Kind::Construct, type, line, std::move(args));
}

} // namespace bro::webgl::essl
