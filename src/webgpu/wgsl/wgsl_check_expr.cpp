// Expressions: typed as they are made, with loads and conversions put in, and
// worked out where everything in them is constant.

#include "webgpu/wgsl/wgsl_builtins.h"
#include "webgpu/wgsl/wgsl_checker.h"
#include "webgpu/wgsl/wgsl_fold.h"

#include <algorithm>

namespace bro::webgpu::wgsl {

namespace {

// How deep a tree may be: what follows it does so by recursion.
constexpr int kMaxExprDepth = 500;

const char* opText(Op op) {
    static constexpr const char* kText[] = {"+", "-", "*", "/", "%", "&", "|", "^", "<<", ">>", "&&", "||", "==", "!=", "<", ">", "<=", ">=", "-", "!", "~", ""};
    return kText[static_cast<size_t>(op)];
}

std::string quoted(std::string_view s) { return "'" + std::string(s) + "'"; }

} // namespace

// --- making nodes ------------------------------------------------------------

Expr* Checker::node(Expr::Kind kind, const Type* t, Span span, std::vector<const Expr*> args) {
    Expr& e = out_.exprs.emplace_back();
    e.kind = kind;
    e.type = t;
    e.span = span;
    e.args = std::move(args);
    int depth = 0;
    for (const Expr* a : e.args) {
        depth = std::max<int>(depth, a->depth);
        e.stage = std::max(e.stage, a->stage);
    }
    if (depth >= kMaxExprDepth) fail(span, "the expression is nested too deeply");
    e.depth = static_cast<uint16_t>(depth + 1);
    return &e;
}

const Expr* Checker::folded(Expr* e) {
    if (e->stage != Stage::Const || e->isConst()) return e;
    Operands operands;
    for (const Expr* a : e->args) operands.push_back(&a->value);
    Value v;
    std::string why;
    if (!fold(*e, operands, v, why)) {
        if (!skipEval_) fail(e->span, why);
        v = zeroValue(e->type);
    }
    e->kind = Expr::Kind::Const;
    e->value = std::move(v);
    e->args.clear();
    e->depth = 1;
    return e;
}

const Expr* Checker::constExpr(const Type* t, Value v, Span span) {
    Expr* e = node(Expr::Kind::Const, t, span, {});
    e->value = std::move(v);
    return e;
}

const Expr* Checker::constInt(const Type* t, int64_t v, Span span) {
    Scalar s;
    s.i = v;
    return constExpr(t, {s}, span);
}

const Expr* Checker::convert(const Expr* e, const Type* to, const char* what) {
    if (e->type == to) return e;
    if (conversionRank(e->type, to) < 0) fail(e->span, std::string(what) + " is " + typeName(to) + ", not " + typeName(e->type));
    Value v;
    std::string why;
    if (!convertValue(e->type, to, e->value, v, why)) {
        if (!skipEval_) fail(e->span, why);
        v = zeroValue(to);
    }
    return constExpr(to, std::move(v), e->span);
}

const Expr* Checker::concrete(const Expr* e) { return convert(e, types_.concrete(e->type), "the value"); }

const Expr* Checker::loaded(const Expr* e) {
    if (!e->type->isReference()) return e;
    const Type* store = e->type->element;
    if (!store->constructible) {
        if (store->kind == TypeKind::Atomic) fail(e->span, "an atomic is read by atomicLoad");
        fail(e->span, "a " + typeName(store) + " cannot be read as a value");
    }
    if (fn_)
        if (const Var* root = rootOf(e)) fn_->reads.insert(root);
    Expr* load = node(Expr::Kind::Load, store, e->span, {e});
    load->stage = Stage::Runtime;
    return load;
}

const Expr* Checker::value(const Syn* s) {
    const Expr* e = loaded(expr(s));
    if (e->type->kind == TypeKind::Void) fail(e->span, "the function gives no value");
    return e;
}

const Expr* Checker::condition(const Syn* s, const char* what) {
    const Expr* e = value(s);
    if (e->type != types_.boolean()) fail(e->span, std::string(what) + " is a bool, not " + typeName(e->type));
    return e;
}

// --- by kind -----------------------------------------------------------------

const Expr* Checker::expr(const Syn* s) {
    Deeper deeper(*this, s->span);
    switch (s->kind) {
        case Syn::Kind::Literal:
            if (s->literal == TypeKind::F16) needF16(s->span);
            return constExpr(types_.basic(s->literal), {s->value}, s->span);
        case Syn::Kind::Name: return nameExpr(s);
        case Syn::Kind::Call: return callExpr(s);
        case Syn::Kind::Member: return memberExpr(s);
        case Syn::Kind::Index: return indexExpr(s);
        case Syn::Kind::Unary: return unaryExpr(s);
        case Syn::Kind::Binary: return s->op == Op::LogAnd || s->op == Op::LogOr ? shortCircuit(s) : binaryExpr(s);
        case Syn::Kind::AddressOf: return addressOf(s);
        case Syn::Kind::Deref: return deref(value(s->args[0]), s->span);
    }
    fail(s->span, "an expression is expected");
}

const Expr* Checker::nameExpr(const Syn* s) {
    const auto copied = [&](const Expr* e) {
        Expr& c = out_.exprs.emplace_back(*e);
        c.span = s->span;
        return &c;
    };
    const Expr* e = nullptr;
    if (const Local* l = local(s->text)) {
        if (l->var) {
            for (const Jump& j : fn_->jumps)
                if (j.inContinuing && l->var->order >= j.continueAt && l->var->order < j.continuingAt)
                    fail(s->span, "a 'continue' skips the declaration of " + quoted(s->text) + ", which the continuing block uses");
            e = varExpr(l->var, s->span);
        } else {
            e = copied(l->value);
        }
    } else if (Decl* d = global(s->text)) {
        resolve(*d, s->span);
        if (d->constant) {
            e = copied(d->constant);
        } else if (d->var) {
            uses(d->var, s->span);
            e = varExpr(d->var, s->span);
        } else {
            fail(s->span, quoted(s->text) + (d->func ? " is a function: it can only be called" : " is a type, not a value"));
        }
    } else if (isBuiltinFunction(s->text)) {
        fail(s->span, quoted(s->text) + " is a function: it can only be called");
    } else {
        fail(s->span, predeclared(s) ? quoted(s->text) + " is a type, not a value" : quoted(s->text) + " is not declared");
    }
    if (s->templated) fail(s->span, quoted(s->text) + " is a value, and takes no template list");
    return e;
}

const Expr* Checker::varExpr(const Var* v, Span span) {
    Expr* e = node(Expr::Kind::Var, v->reference ? v->reference : v->type, span, {});
    e->var = v;
    e->stage = v->kind == Var::Kind::Override ? Stage::Override : Stage::Runtime;
    return e;
}

const Expr* Checker::deref(const Expr* a, Span span) {
    if (!a->type->isPointer()) fail(span, "only a pointer has a '*', not " + typeName(a->type));
    if (a->kind == Expr::Kind::AddressOf) return a->args[0];
    Expr* e = node(Expr::Kind::Deref, types_.reference(a->type->space, a->type->element, a->type->access), span, {a});
    e->stage = Stage::Runtime;
    return e;
}

const Expr* Checker::addressOf(const Syn* s) {
    const Expr* a = expr(s->args[0]);
    if (!a->type->isReference()) fail(s->span, "only what is in memory has an address");
    if (a->kind == Expr::Kind::Deref) return a->args[0];
    if (a->kind == Expr::Kind::Index) {
        const Type* of = a->args[0]->type;
        if ((of->isReference() ? of->element : of)->isVector()) fail(s->span, "a component of a vector has no address");
    }
    return node(Expr::Kind::AddressOf, types_.pointer(a->type->space, a->type->element, a->type->access), s->span, {a});
}

const Expr* Checker::memberExpr(const Syn* s) {
    const Expr* a = expr(s->args[0]);
    if (a->type->isPointer()) a = deref(a, a->span);
    const Type* of = a->type->isReference() ? a->type->element : a->type;
    if (of->isVector()) return swizzle(a, s->text, s->span);
    if (!of->isStruct()) fail(s->span, "a " + typeName(of) + " has no member " + quoted(s->text));
    const int i = of->def->find(s->text);
    if (i < 0) fail(s->span, quoted(typeName(of)) + " has no member " + quoted(s->text));
    const Type* t = of->def->members[static_cast<size_t>(i)].type;
    if (a->type->isReference()) t = types_.reference(a->type->space, t, a->type->access);
    Expr* e = node(Expr::Kind::Member, t, s->span, {a});
    e->member = i;
    return folded(e);
}

const Expr* Checker::swizzle(const Expr* a, std::string_view text, Span span) {
    const Type* of = a->type->isReference() ? a->type->element : a->type;
    uint8_t which[4] = {0, 0, 0, 0};
    static constexpr std::string_view kSets[] = {"xyzw", "rgba"};
    const std::string_view set = kSets[0].find(text[0]) != std::string_view::npos ? kSets[0] : kSets[1];
    if (text.size() > 4) fail(span, quoted(text) + " takes more than four components");
    for (size_t i = 0; i < text.size(); ++i) {
        const size_t at = set.find(text[i]);
        if (at == std::string_view::npos || at >= of->rows) fail(span, quoted(text) + " is not of the components of " + typeName(of));
        which[i] = static_cast<uint8_t>(at);
    }
    if (a->type->isReference() && text.size() == 1)
        return node(Expr::Kind::Index, types_.reference(a->type->space, of->element, a->type->access), span, {a, constInt(types_.u32(), which[0], span)});
    a = loaded(a);
    Expr* e = node(Expr::Kind::Swizzle, types_.vec(of->scalar, static_cast<int>(text.size())), span, {a});
    std::copy(std::begin(which), std::end(which), std::begin(e->swizzle));
    return folded(e);
}

const Expr* Checker::indexExpr(const Syn* s) {
    const Expr* a = expr(s->args[0]);
    if (a->type->isPointer()) a = deref(a, a->span);
    const Type* of = a->type->isReference() ? a->type->element : a->type;
    if (!of->isVector() && !of->isMatrix() && !of->isArray()) fail(s->span, "a " + typeName(of) + " has no elements to index");
    const Expr* i = concrete(value(s->args[1]));
    if (!i->type->isInteger()) fail(i->span, "an index is an i32 or a u32, not " + typeName(i->type));
    if (i->isConst()) {
        const int64_t at = i->value[0].i;
        const int64_t count = of->isVector() ? of->rows : of->isMatrix() ? of->cols : of->count;
        if (!skipEval_ && (at < 0 || (count && at >= count)))
            fail(i->span, "the index " + std::to_string(at) + " is not within " + typeName(of));
    } else if (a->type->isAbstract()) {
        a = concrete(a);
        of = a->type;
    }
    const Type* t = a->type->isReference() ? types_.reference(a->type->space, of->element, a->type->access) : of->element;
    return folded(node(Expr::Kind::Index, t, s->span, {a, i}));
}

const Expr* Checker::unaryExpr(const Syn* s) {
    const Expr* a = value(s->args[0]);
    const Type* scalar = a->type->isScalar() || a->type->isVector() ? a->type->scalar : nullptr;
    const bool good = scalar && (s->op == Op::Not ? scalar->kind == TypeKind::Bool
                               : s->op == Op::BitNot ? scalar->isInteger() : scalar->isNumeric() && scalar->kind != TypeKind::U32);
    if (!good) fail(s->span, quoted(opText(s->op)) + " does not take " + typeName(a->type));
    Expr* e = node(Expr::Kind::Unary, a->type, s->span, {a});
    e->op = s->op;
    return folded(e);
}

const Expr* Checker::shortCircuit(const Syn* s) {
    const Expr* a = value(s->args[0]);
    const bool decided = a->isConst() && a->type == types_.boolean() && (a->value[0].i != 0) == (s->op == Op::LogOr);
    const Expr* b = nullptr;
    {
        Unevaluated unevaluated(*this, decided);
        b = value(s->args[1]);
    }
    if (a->type != types_.boolean() || b->type != types_.boolean())
        fail(s->span, quoted(opText(s->op)) + " takes two bools, not " + typeName(a->type) + " and " + typeName(b->type));
    if (decided) return constInt(types_.boolean(), a->value[0].i, s->span);
    Expr* e = node(Expr::Kind::Binary, types_.boolean(), s->span, {a, b});
    e->op = s->op;
    return folded(e);
}

const Expr* Checker::binaryExpr(const Syn* s) {
    const Expr* a = value(s->args[0]);
    const Expr* b = value(s->args[1]);
    const Type* t = operands(s->op, a, b, s->span);
    Expr* e = node(Expr::Kind::Binary, t, s->span, {a, b});
    e->op = s->op;
    return folded(e);
}

const Type* Checker::operands(Op op, const Expr*& a, const Expr*& b, Span span) {
    const auto wrong = [&]() { fail(span, quoted(opText(op)) + " does not take " + typeName(a->type) + " and " + typeName(b->type)); };
    const Type* ta = a->type;
    const Type* tb = b->type;
    if (!ta->scalar || !tb->scalar) wrong();
    const bool matrices = ta->isMatrix() || tb->isMatrix();
    const bool sameShape = ta->cols == tb->cols && ta->rows == tb->rows;

    if (op == Op::Shl || op == Op::Shr) {
        if (matrices || !sameShape || !ta->scalar->isInteger() || conversionRank(tb, types_.withScalar(tb, types_.u32())) < 0) wrong();
        b = convert(b, types_.withScalar(tb, types_.u32()), "a shift's count");
        if (!b->isConst()) a = concrete(a);
        else if (!a->isConst() && !skipEval_)
            for (const Scalar n : b->value)
                if (n.i >= 32) fail(b->span, "a shift by " + std::to_string(n.i) + " bits, of 32");
        return a->type;
    }

    const Type* scalar = commonScalar(ta->scalar, tb->scalar);
    if (!scalar) wrong();
    // Both constant, or neither may stay abstract.
    if (!a->isConst() || !b->isConst()) scalar = types_.concrete(scalar);
    const bool isBool = scalar->kind == TypeKind::Bool;
    const Type* result = nullptr;
    if (op >= Op::Eq && op <= Op::Ge) {
        if (matrices || !sameShape || (isBool && op != Op::Eq && op != Op::Ne)) wrong();
        result = types_.vec(types_.boolean(), ta->width());
    } else if (op == Op::And || op == Op::Or || op == Op::Xor) {
        if (matrices || !sameShape || !(scalar->isInteger() || (isBool && op != Op::Xor))) wrong();
        result = types_.withScalar(ta, scalar);
    } else if (isBool) {
        wrong();
    } else if (!matrices) {
        if (!sameShape && !ta->isScalar() && !tb->isScalar()) wrong();
        result = types_.vec(scalar, std::max(ta->width(), tb->width()));
    } else if (op == Op::Mul) {
        if (scalar->kind == TypeKind::AbstractInt) scalar = types_.basic(TypeKind::AbstractFloat);
        if (!scalar->isFloat()) wrong();
        if (ta->isScalar()) result = types_.withScalar(tb, scalar);
        else if (tb->isScalar()) result = types_.withScalar(ta, scalar);
        else if (tb->isVector() && ta->cols == tb->rows) result = types_.vec(scalar, ta->rows);
        else if (ta->isVector() && ta->rows == tb->rows) result = types_.vec(scalar, tb->cols);
        else if (ta->isMatrix() && tb->isMatrix() && ta->cols == tb->rows) result = types_.mat(scalar, tb->cols, ta->rows);
        else wrong();
    } else {
        if ((op != Op::Add && op != Op::Sub) || !sameShape || ta->kind != tb->kind) wrong();
        result = types_.withScalar(ta, scalar);
    }
    a = convert(a, types_.withScalar(ta, scalar), "the operand");
    b = convert(b, types_.withScalar(tb, scalar), "the operand");
    if ((op == Op::Div || op == Op::Mod) && scalar->isInteger() && b->isConst() && !a->isConst() && !skipEval_)
        for (const Scalar n : b->value)
            if (!n.i) fail(b->span, "a division by zero");
    return result;
}

} // namespace bro::webgpu::wgsl
