#include "webgpu/spirv/spirv_facts.h"

#include <algorithm>

namespace bro::webgpu::spirv {

namespace {

int64_t leastOf(const Type* t) { return t->kind == TypeKind::I32 ? INT32_MIN : 0; }
int64_t greatestOf(const Type* t) { return t->kind == TypeKind::I32 ? INT32_MAX : int64_t{UINT32_MAX}; }

// The variable `e` is the value of, if it is the whole of one.
const Var* loadOf(const Expr& e) {
    return e.kind == Expr::Kind::Load && e.args[0]->kind == Expr::Kind::Var ? e.args[0]->var : nullptr;
}

Op mirrored(Op op) {
    switch (op) {
        case Op::Lt: return Op::Gt;
        case Op::Gt: return Op::Lt;
        case Op::Le: return Op::Ge;
        case Op::Ge: return Op::Le;
        default: return op;
    }
}

// `v` compared with something, `v` on the left.
struct Comparison {
    Op op = Op::None;
    const Expr* with = nullptr;
};
std::optional<Comparison> comparison(const Expr& e, const Var* v) {
    if (e.kind != Expr::Kind::Binary || e.op < Op::Eq || e.op > Op::Ge) return std::nullopt;
    if (loadOf(*e.args[0]) == v) return Comparison{e.op, e.args[1]};
    if (loadOf(*e.args[1]) == v) return Comparison{mirrored(e.op), e.args[0]};
    return std::nullopt;
}

} // namespace

Facts::Facts(const Func& f) : f_(f) {
    read(f.body);
    loops(f.body);
}

bool Facts::isValue(const Var* v) const {
    if (v->kind != Var::Kind::Memory || v->space != AddressSpace::Function) return false;
    const auto it = uses_.find(v);
    return it == uses_.end() || (!it->second.writes && !it->second.addressed && !it->second.indexed);
}

bool Facts::isTable(const Var* v) const {
    if (v->kind != Var::Kind::Memory || v->space != AddressSpace::Function || !v->init || !v->init->isConst()) return false;
    const auto it = uses_.find(v);
    return it != uses_.end() && !it->second.writes && !it->second.addressed && it->second.indexed;
}

bool Facts::isIndexed(const Var* v) const {
    const auto it = uses_.find(v);
    return it != uses_.end() && it->second.indexed && v->kind != Var::Kind::Memory;
}

// --- reading ---------------------------------------------------------------------

void Facts::read(const Block& b) {
    for (const Stmt* s : b) {
        read(s->expr);
        read(s->target);
        read(s->breakIf);
        if (s->kind == Stmt::Kind::Declare) read(s->var->init);
        if (s->kind == Stmt::Kind::Assign)
            if (const Var* root = rootOf(s->target)) ++uses_[root].writes;
        read(s->body);
        read(s->other);
        read(s->continuing);
        for (const SwitchCase& c : s->cases) read(c.body);
    }
}

void Facts::read(const Expr* e) {
    if (!e) return;
    if (e->kind == Expr::Kind::AddressOf)
        if (const Var* root = rootOf(e)) uses_[root].addressed = true;
    if (e->kind == Expr::Kind::Index && !e->args[1]->isConst()) {
        const Type* of = e->args[0]->type->isReference() ? e->args[0]->type->element : e->args[0]->type;
        const Expr* base = e->args[0];
        while (base->kind == Expr::Kind::Member || base->kind == Expr::Kind::Index) base = base->args[0];
        if (!of->isVector() && base->kind == Expr::Kind::Var) uses_[base->var].indexed = true;
    }
    for (const Expr* a : e->args) read(a);
}

// --- loops -----------------------------------------------------------------------

void Facts::loops(const Block& b) {
    // A for's own variable and its loop have a block to themselves.
    if (b.size() == 2 && b[0]->kind == Stmt::Kind::Declare && b[1]->kind == Stmt::Kind::Loop) counter(*b[0]->var, *b[1]);
    for (const Stmt* s : b) {
        if (s->kind == Stmt::Kind::Loop && s->expr)
            if (const auto by = step(*s); by && endedBy(*s->expr, *by)) finite_.insert(s);
        loops(s->body);
        loops(s->other);
        loops(s->continuing);
        for (const SwitchCase& c : s->cases) loops(c.body);
    }
}

std::optional<Facts::Step> Facts::step(const Stmt& loop) const {
    if (loop.continuing.size() != 1) return std::nullopt;
    const Stmt& s = *loop.continuing[0];
    if (s.kind != Stmt::Kind::Assign || s.target->kind != Expr::Kind::Var) return std::nullopt;
    const Var* v = s.target->var;
    if (v->kind != Var::Kind::Memory || v->space != AddressSpace::Function || !v->type->isInteger()) return std::nullopt;
    const auto use = uses_.find(v);
    if (use == uses_.end() || use->second.writes != 1 || use->second.addressed) return std::nullopt;
    Op op = s.op;
    const Expr* by = s.expr;
    if (op == Op::None && by->kind == Expr::Kind::Binary) {  // i = i + 1
        op = by->op;
        if (loadOf(*by->args[0]) == v) by = by->args[1];
        else if (op == Op::Add && loadOf(*by->args[1]) == v) by = by->args[0];
        else return std::nullopt;
    }
    if ((op != Op::Add && op != Op::Sub) || !by->isConst() || !by->value[0].i) return std::nullopt;
    return Step{v, op == Op::Add ? by->value[0].i : -by->value[0].i};
}

// The variable goes one way by the same amount each time: the condition fails
// at some point, if it cannot jump over the end of its type and start again.
bool Facts::endedBy(const Expr& c, const Step& s) const {
    if (c.kind == Expr::Kind::Binary && c.op == Op::LogAnd) return endedBy(*c.args[0], s) || endedBy(*c.args[1], s);
    const auto is = comparison(c, s.var);
    if (!is) return false;
    const int64_t least = leastOf(s.var->type), greatest = greatestOf(s.var->type);
    if (s.by > 0) {
        if (is->op == Op::Ne || is->op == Op::Lt) {
            if (s.by == 1) return true;
            if (is->op == Op::Ne) return false;
        } else if (is->op != Op::Le) {
            return false;
        }
        int64_t bound = 0;
        if (is->with->isConst()) bound = is->with->value[0].i;
        else if (const auto m = most(*is->with)) bound = *m;
        else return false;
        return bound - (is->op == Op::Lt) + s.by <= greatest;
    }
    if (is->op == Op::Ne || is->op == Op::Gt) {
        if (s.by == -1) return true;
        if (is->op == Op::Ne) return false;
    } else if (is->op != Op::Ge) {
        return false;
    }
    return is->with->isConst() && is->with->value[0].i + (is->op == Op::Gt) + s.by >= least;
}

// The most a for's variable is while its body runs.
void Facts::counter(const Var& v, const Stmt& loop) {
    if (!loop.expr || (v.init && !v.init->isConst())) return;
    const auto by = step(loop);
    if (!by || by->var != &v) return;
    const auto is = comparison(*loop.expr, &v);
    if (!is || !is->with->isConst()) return;
    const int64_t start = v.init ? v.init->value[0].i : 0, bound = is->with->value[0].i;
    const int64_t least = leastOf(v.type), greatest = greatestOf(v.type);
    if (start < 0) return;
    if (by->by > 0) {
        const bool stops = is->op == Op::Lt || is->op == Op::Le || (is->op == Op::Ne && by->by == 1 && start <= bound);
        const int64_t last = is->op == Op::Le ? bound : bound - 1;
        if (stops && last + by->by <= greatest) counters_[&v] = static_cast<uint32_t>(std::max<int64_t>(last, 0));
    } else if (is->op == Op::Gt || is->op == Op::Ge) {
        const int64_t last = is->op == Op::Ge ? bound : bound + 1;
        if (last >= 0 && last + by->by >= least) counters_[&v] = static_cast<uint32_t>(start);
    }
}

// --- how large -------------------------------------------------------------------

std::optional<uint32_t> Facts::mostOf(const IoAttributes& io, int component) const {
    if (io.builtin != BuiltinValue::LocalInvocationId && io.builtin != BuiltinValue::LocalInvocationIndex) return std::nullopt;
    uint64_t all = 1;
    for (const Expr* size : f_.workgroupSize) {
        if (!size || !size->isConst()) return std::nullopt;
        all = std::min<uint64_t>(all * static_cast<uint64_t>(size->value[0].i), UINT32_MAX);
    }
    if (io.builtin == BuiltinValue::LocalInvocationIndex) return static_cast<uint32_t>(all - 1);
    return static_cast<uint32_t>(f_.workgroupSize[static_cast<size_t>(component)]->value[0].i - 1);
}

std::optional<uint32_t> Facts::most(const Expr& e, int depth) const {
    if (!e.type->isInteger() || depth == 0) return std::nullopt;
    const bool isSigned = e.type->kind == TypeKind::I32;
    const uint64_t greatest = isSigned ? uint64_t{INT32_MAX} : uint64_t{UINT32_MAX};
    const auto of = [&](size_t i) { return most(*e.args[i], depth - 1); };
    const auto constant = [&](size_t i) -> std::optional<int64_t> { return e.args[i]->isConst() ? std::optional<int64_t>(e.args[i]->value[0].i) : std::nullopt; };
    // The input an expression is, with a component of it.
    const auto input = [&](const Expr& x, int component) -> std::optional<uint32_t> {
        if (x.kind == Expr::Kind::Var && x.var->kind == Var::Kind::Param) return mostOf(x.var->io, component);
        if (x.kind == Expr::Kind::Member && x.args[0]->kind == Expr::Kind::Var && x.args[0]->var->kind == Var::Kind::Param)
            return mostOf(x.args[0]->type->def->members[static_cast<size_t>(x.member)].io, component);
        return std::nullopt;
    };
    const auto smaller = [](std::optional<uint32_t> a, std::optional<uint32_t> b) { return !a ? b : !b ? a : std::min(a, b); };

    switch (e.kind) {
        case Expr::Kind::Const:
            if (e.value[0].i < 0) return std::nullopt;
            return static_cast<uint32_t>(e.value[0].i);
        case Expr::Kind::Var:
            if (e.var->kind == Var::Kind::Let) return most(*e.var->init, depth - 1);
            return input(e, 0);
        case Expr::Kind::Member: return input(e, 0);
        case Expr::Kind::Swizzle: return input(*e.args[0], e.swizzle[0]);
        case Expr::Kind::Load: {
            const Var* v = loadOf(e);
            if (!v) return std::nullopt;
            if (const auto it = counters_.find(v); it != counters_.end()) return it->second;
            if (!isValue(v)) return std::nullopt;
            return v->init ? most(*v->init, depth - 1) : std::optional<uint32_t>(0u);
        }
        case Expr::Kind::Convert: {
            const Type* from = e.args[0]->type;
            if (from->kind == TypeKind::Bool) return 1u;
            const auto m = of(0);
            return m && *m <= greatest ? m : std::nullopt;
        }
        case Expr::Kind::Binary: {
            const auto a = of(0), b = of(1);
            switch (e.op) {
                case Op::And: return smaller(a, b);
                case Op::Add:
                case Op::Mul: {
                    if (!a || !b) return std::nullopt;
                    const uint64_t r = e.op == Op::Add ? uint64_t{*a} + *b : uint64_t{*a} * *b;
                    return r <= greatest ? std::optional<uint32_t>(static_cast<uint32_t>(r)) : std::nullopt;
                }
                case Op::Mod:
                case Op::Div:
                case Op::Shr: {
                    const auto c = constant(1);
                    if (!c || *c < 0 || (isSigned && !a)) return std::nullopt;
                    const uint32_t n = static_cast<uint32_t>(*c), top = a ? *a : UINT32_MAX;
                    if (e.op == Op::Shr) return top >> (n & 31);
                    if (!n) return std::nullopt;
                    return e.op == Op::Div ? top / n : std::min(top, n - 1);
                }
                default: return std::nullopt;
            }
        }
        case Expr::Kind::Builtin:
            switch (e.fn) {
                case Fn::Min: {
                    const auto a = of(0), b = of(1);
                    return isSigned && (!a || !b) ? std::nullopt : smaller(a, b);
                }
                case Fn::Max:
                case Fn::Select: {
                    const auto a = of(0), b = of(1);
                    return a && b ? std::optional<uint32_t>(std::max(*a, *b)) : std::nullopt;
                }
                case Fn::Clamp: return isSigned && !of(1) ? std::nullopt : of(2);
                case Fn::CountOneBits:
                case Fn::CountLeadingZeros:
                case Fn::CountTrailingZeros: return 32u;
                case Fn::ExtractBits: {
                    const auto n = constant(2);
                    return !isSigned && n && *n < 32 ? std::optional<uint32_t>((1u << *n) - 1) : std::nullopt;
                }
                default: return std::nullopt;
            }
        default: return std::nullopt;
    }
}

} // namespace bro::webgpu::spirv
