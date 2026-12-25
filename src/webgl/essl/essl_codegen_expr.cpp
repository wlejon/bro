// SPIR-V of expressions: the places they name and the values they have.

#include "webgl/essl/essl_generator.h"

#include <spirv/unified1/GLSL.std.450.h>

#include <algorithm>

namespace bro::webgl::essl {

// --- places ----------------------------------------------------------------

Generator::Place Generator::whole(Id variable, spv::StorageClass storage, const Type& t) const {
    Place p;
    p.base = variable;
    p.storage = storage;
    p.type = t;
    return p;
}

// The memory of a variable, made when it is first asked for: a shader's
// interface has in it what the shader uses.
Generator::Place Generator::variable(const Var& v) {
    switch (v.storage) {
        case Storage::Local:
        case Storage::ParamIn:
        case Storage::ParamOut:
        case Storage::ParamInOut: {
            Id& id = here_[&v];
            if (!id) id = local(type(v.type));
            return whole(id, spv::StorageClassFunction, v.type);
        }
        case Storage::Uniform: {
            Id& id = named_["uniforms"];
            if (!id) {
                // Laid out as the linker did, in this stage's own structures.
                std::vector<Id> members;
                std::vector<Type> types;
                for (const Plan::Uniform& u : plan_.uniforms) {
                    Type t = u.type;
                    for (const Var* g : s_.globals)
                        if (g->storage == Storage::Uniform && g->name == u.name && uses_.any(g)) t = g->type;
                    types.push_back(t);
                    members.push_back(type(t, Form::Columns));
                }
                const Id block = m_.t_struct(members);
                m_.decorate(block, spv::DecorationBlock);
                for (uint32_t k = 0; k < members.size(); ++k) {
                    m_.member_decorate(block, k, spv::DecorationOffset, {plan_.uniforms[k].offset});
                    if (types[k].cols > 1) {
                        m_.member_decorate(block, k, spv::DecorationColMajor);
                        m_.member_decorate(block, k, spv::DecorationMatrixStride, {16});
                    }
                }
                id = global(block, spv::StorageClassUniform);
                m_.decorate(id, spv::DecorationDescriptorSet, {0});
                m_.decorate(id, spv::DecorationBinding, {plan_.defaultBinding});
            }
            Place p = whole(id, spv::StorageClassUniform, v.type);
            p.form = Form::Columns;
            p.way.push_back(u32(uniformIndex_.at(v.name)));
            return p;
        }
        case Storage::Block:
        case Storage::BlockMember: {
            const BlockDef& b = *v.block;
            Id& id = blockVars_[&b];
            const Form form = b.rowMajor ? Form::Rows : Form::Columns;
            Type t;
            t.basic = Basic::Struct;
            t.def = &b.body;
            if (!id) {
                const Id s = type(t, form);
                m_.decorate(s, spv::DecorationBlock);
                id = global(b.count ? m_.t_array(s, static_cast<uint32_t>(b.count)) : s, spv::StorageClassUniform);
                m_.decorate(id, spv::DecorationDescriptorSet, {0});
                m_.decorate(id, spv::DecorationBinding, {plan_.blocks.at(b.name)});
            }
            Place p = whole(id, spv::StorageClassUniform, v.storage == Storage::Block ? v.type : t);
            p.form = form;
            if (v.storage == Storage::BlockMember) member(p, v.member);
            return p;
        }
        default: break;
    }
    Global& g = globals_[&v];
    if (g.id) return whole(g.id, g.storage, v.type);
    const Id t = type(v.type);
    const bool colorToAll = v.builtin == BuiltInVar::FragColor && s_.fragColorOutputs > 1;
    if (s_.stage == Stage::Fragment && (v.type.isArray() || colorToAll)) {
        // An array of fragment outputs is written here, and by the entry
        // from here to an output for each element: Metal has no array of them,
        // and MoltenVK none where an element has no attachment. So is a
        // gl_FragColor that goes to every output.
        const auto at = plan_.outputs.find(v.name);
        const bool out = v.storage == Storage::Out && at != plan_.outputs.end();
        if (out || colorToAll || (v.storage == Storage::BuiltIn && v.builtin == BuiltInVar::FragData)) {
            g.id = global(t, g.storage);
            outputArrays_.push_back({&v, out ? at->second : 0});
            return whole(g.id, g.storage, v.type);
        }
    }
    if (v.storage == Storage::In || v.storage == Storage::Out) {
        const auto& at = v.storage == Storage::In ? plan_.inputs : plan_.outputs;
        if (const auto it = at.find(v.name); it != at.end()) {
            g.storage = v.storage == Storage::In ? spv::StorageClassInput : spv::StorageClassOutput;
            g.id = global(t, g.storage);
            m_.decorate(g.id, spv::DecorationLocation, {it->second});
            const bool varying = (s_.stage == Stage::Vertex) == (v.storage == Storage::Out);
            if (varying && (v.flat || contains(v.type, Basic::Int) || contains(v.type, Basic::Uint))) m_.decorate(g.id, spv::DecorationFlat);
            else if (varying && v.centroid) m_.decorate(g.id, spv::DecorationCentroid);
            if (v.invariant && v.storage == Storage::Out) m_.decorate(g.id, spv::DecorationInvariant);
            return whole(g.id, g.storage, v.type);
        }
    } else if (v.storage == Storage::BuiltIn) {
        g.storage = spv::StorageClassOutput;
        g.id = global(t, g.storage);
        if (v.builtin == BuiltInVar::Position) m_.decorate(g.id, spv::DecorationBuiltIn, {spv::BuiltInPosition});
        else if (v.builtin == BuiltInVar::PointSize) m_.decorate(g.id, spv::DecorationBuiltIn, {spv::BuiltInPointSize});
        else if (v.builtin == BuiltInVar::FragDepth) m_.decorate(g.id, spv::DecorationBuiltIn, {spv::BuiltInFragDepth});
        else m_.decorate(g.id, spv::DecorationLocation, {0});  // gl_FragColor
        if (v.invariant) m_.decorate(g.id, spv::DecorationInvariant);
        return whole(g.id, g.storage, v.type);
    }
    const bool known = v.init && v.init->kind == Expr::Kind::Const;
    g.id = global(t, g.storage, known ? constant(v.type, v.init->value) : zero(v.type));
    return whole(g.id, g.storage, v.type);
}

void Generator::member(Place& p, int which) {
    const Field& f = p.type.def->fields[static_cast<size_t>(which)];
    p.way.push_back(u32(memberIndex(*p.type.def, which)));
    p.form = formOf(f, p.form);
    p.type = f.type;
}

void Generator::element(Place& p, Id index) {
    if (!p.pick.empty()) {
        p.component = index;
        return;
    }
    p.way.push_back(index);
    p.type = p.type.isArray() ? p.type.element() : p.type.isMatrix() ? p.type.column() : p.type.scalar();
}

// An index that stays inside: one past the end, or before the start, is the last.
Id Generator::clampIndex(const Expr& index, int count) {
    if (index.kind == Expr::Kind::Const) return u32(index.value[0].u);
    const Id u = m_.t_int(32);
    Id i = expr(index);
    if (index.type.basic == Basic::Int) i = emit(spv::OpBitcast, u, {i});
    return ext(GLSLstd450UMin, u, {i, u32(static_cast<uint32_t>(count - 1))});
}

std::optional<Generator::Place> Generator::place(const Expr& e) {
    switch (e.kind) {
        case Expr::Kind::Var:
            if (e.var->storage == Storage::BuiltIn && e.var->readOnly) return std::nullopt;
            return variable(*e.var);
        case Expr::Kind::Const: {
            // An array of constants, to index: kept in a variable of its own.
            if (!e.type.isArray()) return std::nullopt;
            const Id c = constant(e.type, e.value);
            Id& v = constantVars_[c];
            if (!v) v = global(type(e.type), spv::StorageClassPrivate, c);
            return whole(v, spv::StorageClassPrivate, e.type);
        }
        case Expr::Kind::Member: {
            auto p = place(*e.args[0]);
            if (p) member(*p, e.member);
            return p;
        }
        case Expr::Kind::Index: {
            auto p = place(*e.args[0]);
            if (!p) return p;
            const Type& t = e.args[0]->type;
            element(*p, clampIndex(*e.args[1], t.isArray() ? t.array : t.isMatrix() ? t.cols : t.rows));
            return p;
        }
        case Expr::Kind::Swizzle: {
            auto p = place(*e.args[0]);
            if (!p || p->component) return std::nullopt;
            if (e.type.rows == 1) p->way.push_back(u32(e.swizzle[0]));
            else p->pick.assign(e.swizzle, e.swizzle + e.type.rows);
            if (e.type.rows == 1) p->type = e.type;
            return p;
        }
        default: return std::nullopt;
    }
}

Id Generator::pointer(const Place& p) {
    if (p.way.empty()) return p.base;
    std::vector<Id> ids = {p.base};
    ids.insert(ids.end(), p.way.begin(), p.way.end());
    return emit(spv::OpAccessChain, m_.t_pointer(p.storage, type(p.type, p.form)), ids);
}

// What lies in a uniform block is of its own types: an array or a structure is
// read in its parts, and a bool as whether a uint is not zero.
Id Generator::loadFrom(Id ptr, spv::StorageClass storage, const Type& t, Form form) {
    if (form != Form::Plain && (t.isArray() || t.basic == Basic::Struct)) {
        std::vector<Id> parts;
        const auto part = [&](const Type& pt, Form pf, uint32_t k) {
            parts.push_back(loadFrom(emit(spv::OpAccessChain, m_.t_pointer(storage, type(pt, pf)), {ptr, u32(k)}), storage, pt, pf));
        };
        if (t.isArray()) for (int k = 0; k < t.array; ++k) part(t.element(), form, static_cast<uint32_t>(k));
        else {
            uint32_t k = 0;
            for (const Field& f : t.def->fields)
                if (!isOpaque(f.type)) part(f.type, formOf(f, form), k++);
        }
        return emit(spv::OpCompositeConstruct, type(t), parts);
    }
    const Id v = emit(spv::OpLoad, type(t, form), {ptr});
    if (form == Form::Plain || t.basic != Basic::Bool) return v;
    return emit(spv::OpINotEqual, type(t), {v, zero(vec(Basic::Uint, t.rows))});
}

Id Generator::load(const Place& p) {
    Id v = loadFrom(pointer(p), p.storage, p.type, p.form);
    if (p.pick.empty()) return v;
    v = shuffle(v, static_cast<int>(p.pick.size()), p.pick.data(), p.type.basic);
    return p.component ? emit(spv::OpVectorExtractDynamic, type(p.type.scalar()), {v, p.component}) : v;
}

void Generator::store(const Place& p, Id value) {
    const Id at = pointer(p);
    if (!p.pick.empty()) {
        const Id t = type(p.type), was = emit(spv::OpLoad, t, {at});
        const int n = static_cast<int>(p.pick.size());
        if (p.component)
            value = emit(spv::OpVectorInsertDynamic, type(vec(p.type.basic, n)), {shuffle(was, n, p.pick.data(), p.type.basic), value, p.component});
        Inst i(spv::OpVectorShuffle, t, m_.new_id());
        i.id(was).id(value);
        for (uint32_t c = 0; c < p.type.rows; ++c) {
            uint32_t from = c;
            for (uint32_t k = 0; k < p.pick.size(); ++k)
                if (p.pick[k] == c) from = p.type.rows + k;
            i.lit(from);
        }
        value = i.result;
        if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
    }
    effect(spv::OpStore, {at, value});
}

// --- built-in inputs -------------------------------------------------------

Id Generator::builtinInput(BuiltInVar which, spv::BuiltIn decoration, const Type& t) {
    Id& id = named_["in" + std::to_string(static_cast<int>(which))];
    if (!id) {
        id = global(type(t), spv::StorageClassInput);
        m_.decorate(id, spv::DecorationBuiltIn, {static_cast<uint32_t>(decoration)});
    }
    return id;
}

// Of { float yOffset, yScale }: how GL's window space lies in the image's.
Id Generator::push(uint32_t which) {
    const Id f = m_.t_float(32);
    Id& id = named_["push"];
    if (!id) {
        const Id s = m_.t_struct({f, f});
        m_.decorate(s, spv::DecorationBlock);
        m_.member_decorate(s, 0, spv::DecorationOffset, {0});
        m_.member_decorate(s, 1, spv::DecorationOffset, {4});
        id = global(s, spv::StorageClassPushConstant);
    }
    return emit(spv::OpLoad, f, {emit(spv::OpAccessChain, m_.t_pointer(spv::StorageClassPushConstant, f), {id, u32(which)})});
}

Id Generator::builtinValue(BuiltInVar which) {
    const Type f4 = vec(Basic::Float, 4), f2 = vec(Basic::Float, 2), i = vec(Basic::Int, 1), b = vec(Basic::Bool, 1);
    const Id f = m_.t_float(32);
    const auto read = [&](spv::BuiltIn d, const Type& t) { return emit(spv::OpLoad, type(t), {builtinInput(which, d, t)}); };
    switch (which) {
        case BuiltInVar::VertexID: return read(spv::BuiltInVertexIndex, i);
        case BuiltInVar::InstanceID: return read(spv::BuiltInInstanceIndex, i);
        case BuiltInVar::FrontFacing: return read(spv::BuiltInFrontFacing, b);
        case BuiltInVar::FragCoord: {
            const Id v = read(spv::BuiltInFragCoord, f4);
            const Id y = emit(spv::OpFAdd, f, {push(0), emit(spv::OpFMul, f, {push(1), extract(v, f, 1)})});
            return emit(spv::OpCompositeConstruct, type(f4), {extract(v, f, 0), y, extract(v, f, 2), extract(v, f, 3)});
        }
        default: {
            const Id v = read(spv::BuiltInPointCoord, f2), half = f32(0.5f);
            const Id y = emit(spv::OpFSub, f, {half, emit(spv::OpFMul, f, {push(1), emit(spv::OpFSub, f, {extract(v, f, 1), half})})});
            return emit(spv::OpCompositeConstruct, type(f2), {extract(v, f, 0), y});
        }
    }
}

// --- values ----------------------------------------------------------------

Id Generator::extract(Id composite, Id t, const std::vector<uint32_t>& at) {
    Inst i(spv::OpCompositeExtract, t, m_.new_id());
    i.id(composite);
    for (const uint32_t k : at) i.lit(k);
    const Id r = i.result;
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
    return r;
}

Id Generator::shuffle(Id v, int n, const uint8_t* pick, Basic basic) {
    if (n == 1) return extract(v, type(vec(basic, 1)), pick[0]);
    Inst i(spv::OpVectorShuffle, type(vec(basic, n)), m_.new_id());
    i.id(v).id(v);
    for (int k = 0; k < n; ++k) i.lit(pick[k]);
    const Id r = i.result;
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
    return r;
}

Id Generator::splat(Id scalar, const Type& t) {
    if (t.rows == 1) return scalar;
    return emit(spv::OpCompositeConstruct, type(vec(t.basic, t.rows)), std::vector<Id>(t.rows, scalar));
}

Id Generator::spill(Id value, const Type& t) {
    const Id v = local(type(t));
    effect(spv::OpStore, {v, value});
    return v;
}

Id Generator::expr(const Expr& e) {
    switch (e.kind) {
        case Expr::Kind::Const: return constant(e.type, e.value);
        case Expr::Kind::Var:
            if (e.var->storage == Storage::BuiltIn && e.var->readOnly) return builtinValue(e.var->builtin);
            return load(variable(*e.var));
        case Expr::Kind::Member:
        case Expr::Kind::Swizzle:
        case Expr::Kind::Index: {
            if (const auto p = place(e)) return load(*p);
            const Expr& of = *e.args[0];
            if (e.kind == Expr::Kind::Member) return extract(expr(of), type(e.type), memberIndex(*of.type.def, e.member));
            if (e.kind == Expr::Kind::Swizzle) return shuffle(expr(of), e.type.rows, e.swizzle, e.type.basic);
            const Expr& index = *e.args[1];
            const Id v = expr(of);
            if (index.kind == Expr::Kind::Const) return extract(v, type(e.type), index.value[0].u);
            const Type& t = of.type;
            const Id i = clampIndex(index, t.isArray() ? t.array : t.isMatrix() ? t.cols : t.rows);
            if (t.isVector()) return emit(spv::OpVectorExtractDynamic, type(e.type), {v, i});
            Place p = whole(spill(v, t), spv::StorageClassFunction, t);
            element(p, i);
            return load(p);
        }
        case Expr::Kind::Unary: return unary(e);
        case Expr::Kind::Binary: {
            const Expr &a = *e.args[0], &b = *e.args[1];
            if ((e.op == Op::LogAnd || e.op == Op::LogOr) && b.effects) return lazy(e);
            const Id x = expr(a);
            return binary(e.op, e.type, x, a.type, expr(b), b.type);
        }
        case Expr::Kind::Ternary: {
            const Expr &a = *e.args[1], &b = *e.args[2];
            if (a.effects || b.effects) return lazy(e);
            const Id c = expr(*e.args[0]), x = expr(a);
            return emit(spv::OpSelect, type(e.type), {c, x, expr(b)});
        }
        case Expr::Kind::Assign: return assign(e);
        case Expr::Kind::Comma: {
            Id v = 0;
            for (const Expr* a : e.args)
                if (a == e.args.back() || a->effects) v = a->type.basic == Basic::Sampler ? 0 : expr(*a);
            return v;
        }
        case Expr::Kind::Construct: return construct(e);
        case Expr::Kind::Call: return call(e);
        case Expr::Kind::Builtin: return builtin(e);
    }
    return 0;
}

// `a && b`, `a || b` and `c ? a : b` where the part that is not taken must not
// be done.
Id Generator::lazy(const Expr& e) {
    const Id out = local(type(e.type)), merge = m_.new_id(), c = expr(*e.args[0]);
    const auto side = [&](Id label, const Expr& from) {
        begin(label);
        const Id v = expr(from);
        effect(spv::OpStore, {out, v});
        branch(merge);
    };
    if (e.kind == Expr::Kind::Ternary) {
        const Id yes = m_.new_id(), no = m_.new_id();
        selection(merge);
        branchIf(c, yes, no);
        side(yes, *e.args[1]);
        side(no, *e.args[2]);
    } else {
        const Id more = m_.new_id();
        effect(spv::OpStore, {out, c});
        selection(merge);
        if (e.op == Op::LogAnd) branchIf(c, more, merge);
        else branchIf(c, merge, more);
        side(more, *e.args[1]);
    }
    begin(merge);
    return emit(spv::OpLoad, type(e.type), {out});
}

Id Generator::unary(const Expr& e) {
    const Type& t = e.type;
    const Expr& a = *e.args[0];
    if (e.op >= Op::PreInc) {
        const Place p = *place(a);
        const Id was = load(p);
        const Id now = binary(e.op == Op::PreInc || e.op == Op::PostInc ? Op::Add : Op::Sub, t, was, t, one(t), t);
        store(p, now);
        return e.op == Op::PreInc || e.op == Op::PreDec ? now : was;
    }
    const Id v = expr(a);
    if (e.op == Op::Plus) return v;
    if (e.op == Op::Not) return emit(spv::OpLogicalNot, type(t), {v});
    if (e.op == Op::BitNot) return emit(spv::OpNot, type(t), {v});
    if (t.isMatrix()) {
        std::vector<Id> cols;
        for (uint32_t k = 0; k < t.cols; ++k) cols.push_back(emit(spv::OpFNegate, type(t.column()), {extract(v, type(t.column()), k)}));
        return emit(spv::OpCompositeConstruct, type(t), cols);
    }
    return emit(t.basic == Basic::Float ? spv::OpFNegate : spv::OpSNegate, type(t), {v});
}

Id Generator::equal(const Type& t, Id a, Id b) {
    const Id yes = m_.t_bool();
    std::vector<Id> parts;
    if (t.isArray() || t.basic == Basic::Struct || t.isMatrix()) {
        const auto part = [&](const Type& pt, uint32_t k) { parts.push_back(equal(pt, extract(a, type(pt), k), extract(b, type(pt), k))); };
        if (t.isArray()) for (int k = 0; k < t.array; ++k) part(t.element(), static_cast<uint32_t>(k));
        else if (t.isMatrix()) for (uint32_t k = 0; k < t.cols; ++k) part(t.column(), k);
        else for (uint32_t k = 0; k < t.def->fields.size(); ++k) part(t.def->fields[k].type, k);
        Id all = parts[0];
        for (size_t k = 1; k < parts.size(); ++k) all = emit(spv::OpLogicalAnd, yes, {all, parts[k]});
        return all;
    }
    const spv::Op op = t.basic == Basic::Float ? spv::OpFOrdEqual : t.basic == Basic::Bool ? spv::OpLogicalEqual : spv::OpIEqual;
    const Id each = emit(op, type(vec(Basic::Bool, t.rows)), {a, b});
    return t.rows > 1 ? emit(spv::OpAll, yes, {each}) : each;
}

Id Generator::binary(Op op, const Type& t, Id a, const Type& at, Id b, const Type& bt) {
    const Id out = type(t);
    switch (op) {
        case Op::Eq: return equal(at, a, b);
        case Op::Ne: return emit(spv::OpLogicalNot, out, {equal(at, a, b)});
        case Op::LogAnd: return emit(spv::OpLogicalAnd, out, {a, b});
        case Op::LogOr: return emit(spv::OpLogicalOr, out, {a, b});
        case Op::LogXor: return emit(spv::OpLogicalNotEqual, out, {a, b});
        default: break;
    }
    const int kind = at.basic == Basic::Float ? 0 : at.basic == Basic::Int ? 1 : 2;
    const auto by = [&](spv::Op f, spv::Op s, spv::Op u) { return kind == 0 ? f : kind == 1 ? s : u; };
    if (op >= Op::Lt && op <= Op::Ge) {
        const spv::Op o = op == Op::Lt ? by(spv::OpFOrdLessThan, spv::OpSLessThan, spv::OpULessThan)
                        : op == Op::Gt ? by(spv::OpFOrdGreaterThan, spv::OpSGreaterThan, spv::OpUGreaterThan)
                        : op == Op::Le ? by(spv::OpFOrdLessThanEqual, spv::OpSLessThanEqual, spv::OpULessThanEqual)
                                       : by(spv::OpFOrdGreaterThanEqual, spv::OpSGreaterThanEqual, spv::OpUGreaterThanEqual);
        return emit(o, out, {a, b});
    }
    if (op == Op::Mul && kind == 0) {
        if (at.isMatrix() && bt.isMatrix()) return emit(spv::OpMatrixTimesMatrix, out, {a, b});
        if (at.isMatrix() && bt.isVector()) return emit(spv::OpMatrixTimesVector, out, {a, b});
        if (at.isVector() && bt.isMatrix()) return emit(spv::OpVectorTimesMatrix, out, {a, b});
        if (at.isMatrix()) return emit(spv::OpMatrixTimesScalar, out, {a, b});
        if (bt.isMatrix()) return emit(spv::OpMatrixTimesScalar, out, {b, a});
        if (at.isVector() && bt.isScalar()) return emit(spv::OpVectorTimesScalar, out, {a, b});
        if (at.isScalar() && bt.isVector()) return emit(spv::OpVectorTimesScalar, out, {b, a});
    }
    if (at.isMatrix() || bt.isMatrix()) {
        // Column by column; a scalar is with each.
        std::vector<Id> cols;
        const Type c = t.column(), s = c.scalar();
        for (uint32_t k = 0; k < t.cols; ++k)
            cols.push_back(binary(op, c, at.isMatrix() ? extract(a, type(c), k) : a, at.isMatrix() ? c : s, bt.isMatrix() ? extract(b, type(c), k) : b, bt.isMatrix() ? c : s));
        return emit(spv::OpCompositeConstruct, out, cols);
    }
    if (at.rows < t.rows) a = splat(a, vec(at.basic, t.rows));
    if (bt.rows < t.rows) b = splat(b, vec(bt.basic, t.rows));
    if (op == Op::Shl || op == Op::Shr) {
        // By 32 or more is undefined, in SPIR-V to the point of anything.
        b = emit(spv::OpBitwiseAnd, type(vec(bt.basic, t.rows)), {b, constant(vec(bt.basic, t.rows), Value(t.rows, [] { Scalar s; s.u = 31; return s; }()))});
        return emit(op == Op::Shl ? spv::OpShiftLeftLogical : kind == 1 ? spv::OpShiftRightArithmetic : spv::OpShiftRightLogical, out, {a, b});
    }
    spv::Op o = spv::OpNop;
    switch (op) {
        case Op::Add: o = by(spv::OpFAdd, spv::OpIAdd, spv::OpIAdd); break;
        case Op::Sub: o = by(spv::OpFSub, spv::OpISub, spv::OpISub); break;
        case Op::Mul: o = by(spv::OpFMul, spv::OpIMul, spv::OpIMul); break;
        case Op::Div: o = by(spv::OpFDiv, spv::OpSDiv, spv::OpUDiv); break;
        case Op::Mod: o = kind == 1 ? spv::OpSRem : spv::OpUMod; break;
        case Op::And: o = spv::OpBitwiseAnd; break;
        case Op::Or: o = spv::OpBitwiseOr; break;
        default: o = spv::OpBitwiseXor; break;
    }
    return emit(o, out, {a, b});
}

Id Generator::assign(const Expr& e) {
    const Expr &to = *e.args[0], &from = *e.args[1];
    const Place p = *place(to);
    Id v = expr(from);
    if (e.op != Op::None) v = binary(e.op, to.type, load(p), to.type, v, from.type);
    store(p, v);
    return v;
}

Id Generator::convert(Id v, const Type& from, Basic to) {
    if (from.basic == to) return v;
    const Type t = vec(to, from.rows);
    const Id out = type(t);
    if (to == Basic::Bool)
        return emit(from.basic == Basic::Float ? spv::OpFUnordNotEqual : spv::OpINotEqual, out, {v, zero(from)});
    if (from.basic == Basic::Bool) return emit(spv::OpSelect, out, {v, one(t), zero(t)});
    if (to == Basic::Float) return emit(from.basic == Basic::Int ? spv::OpConvertSToF : spv::OpConvertUToF, out, {v});
    if (from.basic == Basic::Float) {
        if (to == Basic::Int) return emit(spv::OpConvertFToS, out, {v});
        return emit(spv::OpConvertFToU, out, {v});
    }
    return emit(spv::OpBitcast, out, {v});
}

Id Generator::construct(const Expr& e) {
    const Type& t = e.type;
    const Id out = type(t);
    std::vector<Id> parts;
    if (t.isArray() || t.basic == Basic::Struct) {
        for (const Expr* a : e.args) parts.push_back(expr(*a));
        return emit(spv::OpCompositeConstruct, out, parts);
    }
    const Expr& first = *e.args[0];
    const Id v = expr(first);
    if (e.args.size() == 1) {
        const Type& from = first.type;
        if (from == t) return v;
        if (from.isMatrix() && t.isMatrix()) {
            // The part they share, in an identity.
            const Id f = m_.t_float(32);
            for (uint32_t c = 0; c < t.cols; ++c) {
                std::vector<Id> col;
                for (uint32_t r = 0; r < t.rows; ++r) col.push_back(c < from.cols && r < from.rows ? extract(v, f, {c, r}) : f32(c == r ? 1.0f : 0.0f));
                parts.push_back(emit(spv::OpCompositeConstruct, type(t.column()), col));
            }
            return emit(spv::OpCompositeConstruct, out, parts);
        }
        if (from.isScalar()) {
            const Id s = convert(v, from, t.basic);
            if (!t.isMatrix()) return splat(s, t);
            for (uint32_t c = 0; c < t.cols; ++c) {
                std::vector<Id> col(t.rows, f32(0.0f));
                if (c < t.rows) col[c] = s;
                parts.push_back(emit(spv::OpCompositeConstruct, type(t.column()), col));
            }
            return emit(spv::OpCompositeConstruct, out, parts);
        }
        if (from.isVector() && t.cols == 1 && from.rows >= t.rows) {
            static constexpr uint8_t kInOrder[4] = {0, 1, 2, 3};
            return convert(from.rows == t.rows ? v : shuffle(v, t.rows, kInOrder, from.basic), vec(from.basic, t.rows), t.basic);
        }
    }
    // Component after component, as many as are needed.
    const size_t want = static_cast<size_t>(t.cols) * t.rows;
    const Id st = type(t.scalar());
    for (size_t k = 0; k < e.args.size(); ++k) {
        const Type& from = e.args[k]->type;
        Id a = k ? expr(*e.args[k]) : v;
        for (uint32_t c = 0; c < from.cols && parts.size() < want; ++c) {
            Id col = from.cols > 1 ? extract(a, type(from.column()), c) : a;
            col = convert(col, from.column(), t.basic);
            for (uint32_t r = 0; r < from.rows && parts.size() < want; ++r) parts.push_back(from.rows > 1 ? extract(col, st, r) : col);
        }
    }
    if (t.cols == 1) return parts.size() == 1 ? parts[0] : emit(spv::OpCompositeConstruct, out, parts);
    std::vector<Id> cols;
    for (size_t c = 0; c < t.cols; ++c) cols.push_back(emit(spv::OpCompositeConstruct, type(t.column()), std::vector<Id>(parts.begin() + static_cast<std::ptrdiff_t>(c * t.rows), parts.begin() + static_cast<std::ptrdiff_t>((c + 1) * t.rows))));
    return emit(spv::OpCompositeConstruct, out, cols);
}

// What a parameter gives back goes to its place after the call, through a
// variable of its own: two of them may be one place.
Id Generator::call(const Expr& e) {
    const Func& f = *e.func;
    std::vector<Sampler> samplers(e.args.size());
    std::vector<Id> args;
    std::vector<std::tuple<Place, Id, Type>> back;
    for (size_t k = 0; k < e.args.size(); ++k) {
        const Var& p = *f.params[k];
        const Expr& a = *e.args[k];
        if (contains(p.type, Basic::Sampler)) {
            samplers[k] = sampler(a);
            if (samplers[k].index) args.push_back(samplers[k].index);
            if (isOpaque(p.type)) continue;
        }
        if (p.storage == Storage::ParamIn) {
            args.push_back(expr(a));
            continue;
        }
        const Place to = *place(a);
        const Id v = local(type(p.type));
        effect(spv::OpStore, {v, p.storage == Storage::ParamInOut ? load(to) : zero(p.type)});
        args.push_back(v);
        back.emplace_back(to, v, p.type);
    }
    args.insert(args.begin(), instance(f, samplers));
    const Id r = emit(spv::OpFunctionCall, type(f.ret), args);
    for (const auto& [to, v, t] : back) store(to, emit(spv::OpLoad, type(t), {v}));
    return r;
}

} // namespace bro::webgl::essl
