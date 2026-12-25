// Expressions, but for the built-in functions. Where SPIR-V leaves what a
// value is undefined and WGSL does not, more is written than the operation.

#include "webgpu/spirv/spirv_generator.h"

#include <spirv/unified1/GLSL.std.450.h>

#include <algorithm>

namespace bro::webgpu::spirv {

namespace {

// What Member and Index go into, from outside in.
const Expr& chainBase(const Expr& e) {
    const Expr* b = &e;
    while (b->kind == Expr::Kind::Member || b->kind == Expr::Kind::Index) b = b->args[0];
    return *b;
}

const Type* stored(const Type* t) { return t->isReference() ? t->element : t; }

// Whether an element, not a component, is chosen by an index that varies.
bool varies(const Expr& e) {
    for (const Expr* b = &e; b->kind == Expr::Kind::Member || b->kind == Expr::Kind::Index; b = b->args[0])
        if (b->kind == Expr::Kind::Index && !b->args[1]->isConst() && !stored(b->args[0]->type)->isVector()) return true;
    return false;
}

} // namespace

Id Generator::expr(const Expr& e) {
    switch (e.kind) {
        case Expr::Kind::Const: return constant(e.type, e.value);
        case Expr::Kind::Var: return e.var->kind == Var::Kind::Override ? overrideValue(*e.var) : values_.at(e.var);
        case Expr::Kind::Load: {
            const Expr& base = chainBase(*e.args[0]);
            if (base.kind == Expr::Kind::Var && known_->isValue(base.var)) return part(*e.args[0]);
            return load(place(*e.args[0]));
        }
        case Expr::Kind::Member:
        case Expr::Kind::Index: return part(e);
        case Expr::Kind::Swizzle: {
            const Id v = expr(*e.args[0]);
            const Type* from = e.args[0]->type;
            const int n = e.type->width();
            if (n == 1) return extract(v, e.type, {e.swizzle[0]});
            bool same = from == e.type;
            for (int i = 0; i < n; ++i) same = same && e.swizzle[i] == i;
            if (same) return v;
            Inst s(spv::OpVectorShuffle, type(e.type));
            s.id(v).id(v);
            for (int i = 0; i < n; ++i) s.lit(e.swizzle[i]);
            return put(std::move(s));
        }
        case Expr::Kind::Unary: return unary(e);
        case Expr::Kind::Binary: {
            if (e.op == Op::LogAnd || e.op == Op::LogOr) return lazy(e);
            const Id a = expr(*e.args[0]);
            const Id b = expr(*e.args[1]);
            return binary(e.op, e.type, a, e.args[0]->type, e.args[0], b, *e.args[1]);
        }
        case Expr::Kind::Call: return call(e);
        case Expr::Kind::Builtin: return builtin(e);
        case Expr::Kind::Splat: return splat(expr(*e.args[0]), e.type);
        case Expr::Kind::Construct: return construct(e);
        case Expr::Kind::Convert: return convert(expr(*e.args[0]), e.args[0]->type, e.type);
        case Expr::Kind::Bitcast: return bitcast(expr(*e.args[0]), e.args[0]->type, e.type);
        case Expr::Kind::AddressOf:
        case Expr::Kind::Deref: break;  // places: place() is for them
    }
    return 0;
}

// --- parts of values -------------------------------------------------------------

Id Generator::part(const Expr& e) {
    if (e.kind == Expr::Kind::Var && e.var->kind != Var::Kind::Override) return values_.at(e.var);
    if (e.kind != Expr::Kind::Member && e.kind != Expr::Kind::Index) return expr(e);
    if (varies(e)) return load(memoryOf(e));
    if (e.kind == Expr::Kind::Index && !e.args[1]->isConst()) {
        const Id v = part(*e.args[0]);
        Place p;
        p.type = stored(e.args[0]->type);
        const Step at = bounded(*e.args[1], p);
        return emit(spv::OpVectorExtractDynamic, type(stored(e.type)), {v, at.id});
    }
    std::vector<uint32_t> way;
    const Expr* b = &e;
    while (b->kind == Expr::Kind::Member || (b->kind == Expr::Kind::Index && b->args[1]->isConst())) {
        way.push_back(static_cast<uint32_t>(b->kind == Expr::Kind::Member ? b->member : b->args[1]->value[0].i));
        b = b->args[0];
    }
    Inst inst(spv::OpCompositeExtract, type(stored(e.type)));
    inst.id(part(*b));
    for (size_t i = way.size(); i-- > 0;) inst.lit(way[i]);
    return put(std::move(inst));
}

Generator::Place Generator::memoryOf(const Expr& e) {
    if (e.kind == Expr::Kind::Member) {
        Place p = memoryOf(*e.args[0]);
        member(p, e.member);
        return p;
    }
    if (e.kind == Expr::Kind::Index) {
        Place p = memoryOf(*e.args[0]);
        element(p, *e.args[1]);
        return p;
    }
    if (e.isConst()) return table(e);
    if (e.kind == Expr::Kind::Var) {
        if (const auto it = spills_.find(e.var); it != spills_.end()) return whole(it->second, spv::StorageClassFunction, e.type);
        if (e.var->kind == Var::Kind::Let && e.var->init->isConst()) return table(*e.var->init);
    }
    const Id value = expr(e);
    const Id var = local(e.type);
    effect(spv::OpStore, {var, value});
    return whole(var, spv::StorageClassFunction, e.type);
}

Id Generator::extract(Id composite, const Type* t, std::initializer_list<uint32_t> at) {
    Inst inst(spv::OpCompositeExtract, type(t));
    inst.id(composite);
    for (const uint32_t i : at) inst.lit(i);
    return put(std::move(inst));
}

Id Generator::shuffle(Id a, Id b, const Type* t, std::initializer_list<uint32_t> pick) {
    Inst inst(spv::OpVectorShuffle, type(t));
    inst.id(a).id(b);
    for (const uint32_t i : pick) inst.lit(i);
    return put(std::move(inst));
}

Id Generator::splat(Id scalar, const Type* t) { return emit(spv::OpCompositeConstruct, type(t), std::vector<Id>(t->rows, scalar)); }

Id Generator::construct(const Expr& e) {
    if (e.args.size() == 1 && e.args[0]->type == e.type) return expr(*e.args[0]);
    std::vector<Id> parts;
    for (const Expr* a : e.args) parts.push_back(expr(*a));
    return emit(spv::OpCompositeConstruct, type(e.type), parts);
}

// --- operators -------------------------------------------------------------------

Id Generator::unary(const Expr& e) {
    const Id v = expr(*e.args[0]);
    if (e.op == Op::Not) return emit(spv::OpLogicalNot, type(e.type), {v});
    if (e.op == Op::BitNot) return emit(spv::OpNot, type(e.type), {v});
    return emit(e.type->scalar->isFloat() ? spv::OpFNegate : spv::OpSNegate, type(e.type), {v});
}

Id Generator::binary(Op op, const Type* rt, Id a, const Type* at, const Expr* ae, Id b, const Expr& be) {
    if (op >= Op::Eq && op <= Op::Ge) return compare(op, at, a, b);
    const Type* bt = be.type;
    const Id t = type(rt);
    const bool isFloat = at->scalar->isFloat();
    if (at->isMatrix() || bt->isMatrix()) {
        if (op == Op::Mul) {
            if (at->isMatrix() && bt->isMatrix()) return emit(spv::OpMatrixTimesMatrix, t, {a, b});
            if (bt->isVector()) return emit(spv::OpMatrixTimesVector, t, {a, b});
            if (at->isVector()) return emit(spv::OpVectorTimesMatrix, t, {a, b});
            return at->isMatrix() ? emit(spv::OpMatrixTimesScalar, t, {a, b}) : emit(spv::OpMatrixTimesScalar, t, {b, a});
        }
        std::vector<Id> columns;
        for (uint32_t c = 0; c < rt->cols; ++c)
            columns.push_back(emit(op == Op::Add ? spv::OpFAdd : spv::OpFSub, type(rt->element), {extract(a, rt->element, {c}), extract(b, rt->element, {c})}));
        return emit(spv::OpCompositeConstruct, t, columns);
    }
    if (op == Op::Mul && isFloat && at->isVector() != bt->isVector())
        return at->isVector() ? emit(spv::OpVectorTimesScalar, t, {a, b}) : emit(spv::OpVectorTimesScalar, t, {b, a});

    a = widen(a, at, rt);
    if (op == Op::Shl || op == Op::Shr) {
        if (!be.isConst()) b = emit(spv::OpBitwiseAnd, type(bt), {b, number(bt, 31)});
        if (op == Op::Shl) return emit(spv::OpShiftLeftLogical, t, {a, b});
        return emit(rt->scalar->kind == TypeKind::I32 ? spv::OpShiftRightArithmetic : spv::OpShiftRightLogical, t, {a, b});
    }
    b = widen(b, bt, rt);
    const bool isBool = rt->scalar->kind == TypeKind::Bool;
    switch (op) {
        case Op::Add: return emit(isFloat ? spv::OpFAdd : spv::OpIAdd, t, {a, b});
        case Op::Sub: return emit(isFloat ? spv::OpFSub : spv::OpISub, t, {a, b});
        case Op::Mul: return emit(isFloat ? spv::OpFMul : spv::OpIMul, t, {a, b});
        case Op::Div:
        case Op::Mod:
            if (isFloat) return emit(op == Op::Div ? spv::OpFDiv : spv::OpFRem, t, {a, b});
            return divide(op, rt, a, ae, b, be);
        case Op::And: return emit(isBool ? spv::OpLogicalAnd : spv::OpBitwiseAnd, t, {a, b});
        case Op::Or: return emit(isBool ? spv::OpLogicalOr : spv::OpBitwiseOr, t, {a, b});
        default: return emit(spv::OpBitwiseXor, t, {a, b});
    }
}

/// x / 0 is x and x % 0 is 0, and so for the least integer by -1: as by 1.
Id Generator::divide(Op op, const Type* rt, Id a, const Expr* ae, Id b, const Expr& be) {
    const Id t = type(rt);
    const bool isSigned = rt->scalar->kind == TypeKind::I32;
    const bool isKnown = be.isConst() && std::none_of(be.value.begin(), be.value.end(), [&](Scalar s) { return !s.i || (isSigned && s.i == -1); });
    if (!isKnown) {
        const Id is = type(w_.types.withScalar(rt, w_.types.boolean()));
        Id bad = emit(spv::OpIEqual, is, {b, number(rt, 0)});
        if (isSigned) {
            const Id least = emit(spv::OpIEqual, is, {a, number(rt, -2147483648.0)});
            const Id minus = emit(spv::OpIEqual, is, {b, number(rt, -1)});
            bad = emit(spv::OpLogicalOr, is, {bad, emit(spv::OpLogicalAnd, is, {least, minus})});
        }
        b = emit(spv::OpSelect, t, {bad, number(rt, 1), b});
    }
    if (!isSigned) return emit(op == Op::Div ? spv::OpUDiv : spv::OpUMod, t, {a, b});
    if (op == Op::Div) return emit(spv::OpSDiv, t, {a, b});
    // Vulkan does not say what the remainder of a negative number is.
    if (ae && known_ && known_->most(*ae) && known_->most(be)) return emit(spv::OpSRem, t, {a, b});
    return emit(spv::OpISub, t, {a, emit(spv::OpIMul, t, {emit(spv::OpSDiv, t, {a, b}), b})});
}

Id Generator::compare(Op op, const Type* t, Id a, Id b) {
    const Id is = type(w_.types.withScalar(t, w_.types.boolean()));
    const TypeKind kind = t->scalar->kind;
    if (kind == TypeKind::Bool) return emit(op == Op::Eq ? spv::OpLogicalEqual : spv::OpLogicalNotEqual, is, {a, b});
    const auto pick = [&](spv::Op f, spv::Op i, spv::Op u) { return emit(t->scalar->isFloat() ? f : kind == TypeKind::I32 ? i : u, is, {a, b}); };
    switch (op) {
        case Op::Eq: return pick(spv::OpFOrdEqual, spv::OpIEqual, spv::OpIEqual);
        case Op::Ne: return pick(spv::OpFUnordNotEqual, spv::OpINotEqual, spv::OpINotEqual);
        case Op::Lt: return pick(spv::OpFOrdLessThan, spv::OpSLessThan, spv::OpULessThan);
        case Op::Gt: return pick(spv::OpFOrdGreaterThan, spv::OpSGreaterThan, spv::OpUGreaterThan);
        case Op::Le: return pick(spv::OpFOrdLessThanEqual, spv::OpSLessThanEqual, spv::OpULessThanEqual);
        default: return pick(spv::OpFOrdGreaterThanEqual, spv::OpSGreaterThanEqual, spv::OpUGreaterThanEqual);
    }
}

/// Whether it is better evaluated than jumped over: a few operations on what is
/// at hand, with no effect.
bool Generator::isCheap(const Expr& e, int depth) const {
    if (!depth) return false;
    switch (e.kind) {
        case Expr::Kind::Const: return true;
        case Expr::Kind::Var: return e.var->kind != Var::Kind::Override || !e.var->init || e.var->init->isConst();
        case Expr::Kind::Load: {
            const Expr& base = chainBase(*e.args[0]);
            if (base.kind != Expr::Kind::Var || varies(*e.args[0])) return false;
            const AddressSpace space = base.var->space;
            return space == AddressSpace::Function || space == AddressSpace::Private || space == AddressSpace::Uniform;
        }
        case Expr::Kind::Index:
            if (varies(e)) return false;
            break;
        case Expr::Kind::Binary:
            if ((e.op == Op::Div || e.op == Op::Mod) && !e.args[1]->isConst() && e.type->scalar->isInteger()) return false;
            break;
        case Expr::Kind::Builtin:
            if (e.fn != Fn::Abs && e.fn != Fn::Min && e.fn != Fn::Max && e.fn != Fn::All && e.fn != Fn::Any && e.fn != Fn::Select && e.fn != Fn::Dot)
                return false;
            break;
        case Expr::Kind::Member:
        case Expr::Kind::Swizzle:
        case Expr::Kind::Unary:
        case Expr::Kind::Splat:
        case Expr::Kind::Construct:
        case Expr::Kind::Convert:
        case Expr::Kind::Bitcast: break;
        default: return false;
    }
    return std::all_of(e.args.begin(), e.args.end(), [&](const Expr* a) { return isCheap(*a, depth - 1); });
}

Id Generator::lazy(const Expr& e) {
    const bool both = e.op == Op::LogAnd;
    const Id t = m_.t_bool();
    const Id a = expr(*e.args[0]);
    if (special_ || isCheap(*e.args[1])) return emit(both ? spv::OpLogicalAnd : spv::OpLogicalOr, t, {a, expr(*e.args[1])});
    const Id more = m_.new_id(), merge = m_.new_id();
    const Id from = here();
    selection(merge);
    branchIf(a, both ? more : merge, both ? merge : more);
    begin(more);
    const Id b = expr(*e.args[1]);
    const Id last = here();
    branch(merge);
    begin(merge);
    return emit(spv::OpPhi, t, {boolean(!both), from, b, last});
}

// --- calls -----------------------------------------------------------------------

Id Generator::call(const Expr& e) {
    std::vector<Shape> shapes(e.args.size());
    std::vector<Id> args = {0};  // the function, once it is known
    for (size_t i = 0; i < e.args.size(); ++i) {
        const Expr& a = *e.args[i];
        if (a.type->isHandle()) {
            shapes[i].handle = handle(a);
        } else if (a.type->isPointer()) {
            const Place p = place(a);
            if (!p.root) args.push_back(p.base);
            for (const Step& s : p.way)
                if (!s.fixed) args.push_back(s.id);
            if (p.column) args.push_back(p.column);
            if (p.component) args.push_back(p.component);
            shapes[i].place = p;
        } else {
            args.push_back(expr(a));
        }
    }
    const Instance& f = instance(*e.func, std::move(shapes));
    code_->calls.insert(&f);
    args[0] = f.id;
    return emit(spv::OpFunctionCall, type(e.type), args);
}

// --- conversions -----------------------------------------------------------------

Id Generator::bitcast(Id v, const Type* from, const Type* to) {
    if (from == to || type(from) == type(to)) return v;
    if (special_ && from->isInteger() && to->isInteger()) return emit(spv::OpIAdd, type(to), {v, number(from, 0)});
    return emit(spv::OpBitcast, type(to), {v});
}

Id Generator::convert(Id v, const Type* from, const Type* to) {
    if (from == to) return v;
    const Id t = type(to);
    if (from->isMatrix()) {
        std::vector<Id> columns;
        for (uint32_t c = 0; c < from->cols; ++c) columns.push_back(convert(extract(v, from->element, {c}), from->element, to->element));
        return emit(spv::OpCompositeConstruct, t, columns);
    }
    const TypeKind f = from->scalar->kind, k = to->scalar->kind;
    if (f == TypeKind::Bool) return emit(spv::OpSelect, t, {v, number(to, 1), number(to, 0)});
    if (k == TypeKind::Bool) return compare(Op::Ne, from, v, number(from, 0));
    if (from->scalar->isInteger()) {
        if (to->scalar->isInteger()) return bitcast(v, from, to);
        return emit(f == TypeKind::I32 ? spv::OpConvertSToF : spv::OpConvertUToF, t, {v});
    }
    if (to->scalar->isFloat()) return emit(spv::OpFConvert, t, {v});
    // Beyond the integers there are, the nearest the float type has.
    const bool isSigned = k == TypeKind::I32, isHalf = f == TypeKind::F16;
    const double least = !isSigned ? 0 : isHalf ? -65504.0 : -2147483648.0;
    const double most = isHalf ? 65504.0 : isSigned ? 2147483520.0 : 4294967040.0;
    v = ext(GLSLstd450NClamp, type(from), {v, number(from, least), number(from, most)});
    return emit(isSigned ? spv::OpConvertFToS : spv::OpConvertFToU, t, {v});
}

} // namespace bro::webgpu::spirv
