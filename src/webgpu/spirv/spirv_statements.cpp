// Instructions and blocks, and the statements that are made of them.

#include "webgpu/spirv/spirv_generator.h"

#include <spirv/unified1/GLSL.std.450.h>

namespace bro::webgpu::spirv {

// --- instructions ----------------------------------------------------------------

namespace {

// What OpSpecConstantOp may do in a shader.
bool isSpecial(spv::Op op) {
    switch (op) {
        case spv::OpSNegate:
        case spv::OpNot:
        case spv::OpIAdd:
        case spv::OpISub:
        case spv::OpIMul:
        case spv::OpUDiv:
        case spv::OpSDiv:
        case spv::OpUMod:
        case spv::OpSRem:
        case spv::OpSMod:
        case spv::OpShiftRightLogical:
        case spv::OpShiftRightArithmetic:
        case spv::OpShiftLeftLogical:
        case spv::OpBitwiseOr:
        case spv::OpBitwiseXor:
        case spv::OpBitwiseAnd:
        case spv::OpVectorShuffle:
        case spv::OpCompositeExtract:
        case spv::OpLogicalOr:
        case spv::OpLogicalAnd:
        case spv::OpLogicalNot:
        case spv::OpLogicalEqual:
        case spv::OpLogicalNotEqual:
        case spv::OpSelect:
        case spv::OpIEqual:
        case spv::OpINotEqual:
        case spv::OpULessThan:
        case spv::OpSLessThan:
        case spv::OpUGreaterThan:
        case spv::OpSGreaterThan:
        case spv::OpULessThanEqual:
        case spv::OpSLessThanEqual:
        case spv::OpUGreaterThanEqual:
        case spv::OpSGreaterThanEqual: return true;
        default: return false;
    }
}

} // namespace

Id Generator::put(Inst inst) {
    if (special_) {
        if (!isSpecial(inst.op)) throw NotSpecial{};
        Inst constant(spv::OpSpecConstantOp, inst.type, m_.new_id());
        constant.lit(static_cast<uint32_t>(inst.op));
        for (const brass::spirv::Operand& o : inst.operands) constant.operands.push_back(o);
        const Id id = constant.result;
        m_.globals.push_back(std::move(constant));
        return id;
    }
    if (inst.type) inst.result = m_.new_id();
    const Id id = inst.result;
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(inst));
    return id;
}

Id Generator::emit(spv::Op op, Id type, std::initializer_list<Id> ids) {
    Inst inst(op, type);
    for (const Id id : ids) inst.id(id);
    return put(std::move(inst));
}

Id Generator::emit(spv::Op op, Id type, const std::vector<Id>& ids) {
    Inst inst(op, type);
    for (const Id id : ids) inst.id(id);
    return put(std::move(inst));
}

void Generator::effect(spv::Op op, std::initializer_list<Id> ids) { emit(op, 0, ids); }

Id Generator::ext(uint32_t which, Id type, std::initializer_list<Id> ids) {
    if (special_) {
        // A specialization constant has no such functions, but can choose.
        spv::Op less = spv::OpNop;
        if (which == GLSLstd450UMin || which == GLSLstd450UMax) less = spv::OpULessThan;
        if (which == GLSLstd450SMin || which == GLSLstd450SMax) less = spv::OpSLessThan;
        if (less == spv::OpNop || !m_.type_info(type) || m_.type_info(type)->op != spv::OpTypeInt) throw NotSpecial{};
        const Id a = ids.begin()[0], b = ids.begin()[1];
        const bool least = which == GLSLstd450UMin || which == GLSLstd450SMin;
        const Id first = emit(less, m_.t_bool(), {a, b});
        return emit(spv::OpSelect, type, {first, least ? a : b, least ? b : a});
    }
    Inst inst(spv::OpExtInst, type);
    inst.id(m_.glsl_std_450()).lit(which);
    for (const Id id : ids) inst.id(id);
    return put(std::move(inst));
}

void Generator::begin(Id label) {
    brass::spirv::Block b;
    b.label = label;
    fn_.blocks.push_back(std::move(b));
    dead_ = false;
}

void Generator::branch(Id to) {
    effect(spv::OpBranch, {to});
    dead_ = true;
}

void Generator::branchIf(Id cond, Id yes, Id no) {
    effect(spv::OpBranchConditional, {cond, yes, no});
    dead_ = true;
}

void Generator::selection(Id merge) { put(Inst(spv::OpSelectionMerge).id(merge).lit(spv::SelectionControlMaskNone)); }

void Generator::end(spv::Op op, Id value) {
    Inst inst(op);
    if (value) inst.id(value);
    put(std::move(inst));
    dead_ = true;
}

void Generator::after(Id merge, bool reached) {
    begin(merge);
    if (!reached) end(spv::OpUnreachable);
}

Id Generator::local(const Type* t) {
    const Id id = m_.new_id();
    locals_.push_back(Inst(spv::OpVariable, pointerType(spv::StorageClassFunction, type(t)), id).lit(spv::StorageClassFunction));
    return id;
}

Id Generator::global(Id pointee, spv::StorageClass storage, Id init) {
    const Id id = m_.variable(pointerType(storage, pointee), storage);
    if (init) m_.globals.back().id(init);
    use(id);
    return id;
}

// --- statements ------------------------------------------------------------------

void Generator::block(const Block& b) {
    for (const Stmt* s : b) {
        if (dead_) return;
        stmt(*s);
    }
}

void Generator::declare(const Var& v) {
    if (v.kind == Var::Kind::Let) {
        if (v.type->isPointer()) {
            places_[&v] = place(*v.init);
            return;
        }
        const Id id = values_[&v] = expr(*v.init);
        if (known_->isIndexed(&v) && !v.init->isConst()) {
            const Id spill = spills_[&v] = local(v.type);
            effect(spv::OpStore, {spill, id});
        }
        return;
    }
    if (known_->isTable(&v)) return;  // what reads it reads the constant
    const Id value = v.init ? expr(*v.init) : zero(v.type);
    if (known_->isValue(&v)) {
        values_[&v] = value;
        return;
    }
    const Id id = local(v.type);
    m_.set_name(id, v.name);
    places_[&v] = whole(id, spv::StorageClassFunction, v.type);
    effect(spv::OpStore, {id, value});
}

void Generator::assign(const Stmt& s) {
    const Place p = place(*s.target);
    if (s.op == Op::None) {
        store(p, expr(*s.expr));
        return;
    }
    const Id old = load(p);
    const Id by = expr(*s.expr);
    store(p, binary(s.op, p.type, old, p.type, nullptr, by, *s.expr));
}

void Generator::stmt(const Stmt& s) {
    switch (s.kind) {
        case Stmt::Kind::Block: block(s.body); break;
        case Stmt::Kind::Declare: declare(*s.var); break;
        case Stmt::Kind::Assign: assign(s); break;
        case Stmt::Kind::Evaluate:
            if (s.expr->type->isPointer() || s.expr->type->isReference()) place(*s.expr);
            else if (!s.expr->type->isHandle()) expr(*s.expr);
            break;
        case Stmt::Kind::If: ifElse(s); break;
        case Stmt::Kind::Switch: switchOn(s); break;
        case Stmt::Kind::Loop: loop(s); break;
        case Stmt::Kind::Break:
            scopes_.back().left = true;
            branch(scopes_.back().merge);
            break;
        case Stmt::Kind::Continue: {
            size_t i = scopes_.size() - 1;
            while (!scopes_[i].next) --i;
            scopes_[i].again = true;
            branch(scopes_[i].next);
            break;
        }
        case Stmt::Kind::Return:
            if (entry_) {
                writeOutputs(s.expr);
                end(spv::OpReturn);
            } else if (s.expr) {
                end(spv::OpReturnValue, expr(*s.expr));
            } else {
                end(spv::OpReturn);
            }
            break;
        case Stmt::Kind::Discard:
            m_.add_capability(spv::CapabilityDemoteToHelperInvocation);
            effect(spv::OpDemoteToHelperInvocation, {});
            break;
    }
}

void Generator::ifElse(const Stmt& s) {
    if (s.expr->isConst()) {
        block(s.expr->value[0].i ? s.body : s.other);
        return;
    }
    const Id cond = expr(*s.expr);
    const Id yes = m_.new_id(), merge = m_.new_id(), no = s.other.empty() ? merge : m_.new_id();
    bool reached = s.other.empty();
    selection(merge);
    branchIf(cond, yes, no);
    const auto arm = [&](Id label, const Block& body) {
        begin(label);
        block(body);
        if (dead_) return;
        reached = true;
        branch(merge);
    };
    arm(yes, s.body);
    if (no != merge) arm(no, s.other);
    after(merge, reached);
}

void Generator::switchOn(const Stmt& s) {
    const Id on = expr(*s.expr);
    const Id merge = m_.new_id();
    std::vector<Id> labels;
    Id otherwise = merge;
    bool empty = false;
    for (const SwitchCase& c : s.cases) {
        labels.push_back(c.body.empty() ? merge : m_.new_id());
        empty = empty || c.body.empty();
        if (c.isDefault) otherwise = labels.back();
    }
    Inst choose(spv::OpSwitch);
    choose.id(on).id(otherwise);
    for (size_t i = 0; i < s.cases.size(); ++i) {
        if (s.cases[i].isDefault) continue;
        for (const Scalar v : s.cases[i].selectors) choose.lit(static_cast<uint32_t>(v.i)).id(labels[i]);
    }
    selection(merge);
    put(std::move(choose));
    dead_ = true;
    scopes_.push_back({merge, 0, empty, false});
    for (size_t i = 0; i < s.cases.size(); ++i) {
        if (s.cases[i].body.empty()) continue;
        begin(labels[i]);
        block(s.cases[i].body);
        if (dead_) continue;
        scopes_.back().left = true;
        branch(merge);
    }
    const bool reached = scopes_.back().left;
    scopes_.pop_back();
    after(merge, reached);
}

/// A loop that is not known to end counts its turns and leaves after 2^32 of
/// them, so that a driver has no endless loop to make what it likes of.
void Generator::loop(const Stmt& s) {
    const Id u = type(w_.types.u32());
    const Id header = m_.new_id(), next = m_.new_id(), merge = m_.new_id();
    const Id from = here();
    branch(header);
    begin(header);
    const size_t top = fn_.blocks.size() - 1;
    put(Inst(spv::OpLoopMerge).id(merge).id(next).lit(spv::LoopControlMaskNone));
    const Id first = m_.new_id();
    branch(first);
    begin(first);
    scopes_.push_back({merge, next, false, false});
    if (s.expr && !(s.expr->isConst() && s.expr->value[0].i)) {
        const Id cond = expr(*s.expr);
        const Id body = m_.new_id();
        scopes_.back().left = true;
        branchIf(cond, body, merge);
        begin(body);
    }
    block(s.body);
    if (!dead_) {
        scopes_.back().again = true;
        branch(next);
    }
    Scope scope = scopes_.back();
    scopes_.pop_back();

    begin(next);
    if (!scope.again) {
        branch(header);
        after(merge, scope.left);
        return;
    }
    block(s.continuing);
    Id out = s.breakIf ? expr(*s.breakIf) : 0;
    if (!known_->ends(s)) {
        const Id turns = m_.new_id();
        const Id more = emit(spv::OpIAdd, u, {turns, u32(1)});
        const Id over = emit(spv::OpIEqual, m_.t_bool(), {more, u32(0)});
        out = out ? emit(spv::OpLogicalOr, m_.t_bool(), {out, over}) : over;
        std::vector<Inst>& insts = fn_.blocks[top].insts;
        insts.insert(insts.begin(), Inst(spv::OpPhi, u, turns).id(u32(0)).id(from).id(more).id(here()));
    }
    if (out) {
        scope.left = true;
        branchIf(out, merge, header);
    } else {
        branch(header);
    }
    after(merge, scope.left);
}

} // namespace bro::webgpu::spirv
