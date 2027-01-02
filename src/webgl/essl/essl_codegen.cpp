// SPIR-V of a shader: its types, its variables, its functions and their flow.

#include "webgl/essl/essl_generator.h"

#include <algorithm>

namespace bro::webgl::essl {

namespace {
uint64_t roundUp64(uint64_t v, uint64_t to) { return to > 1 ? ((v + to - 1) / to * to) : v; }
uint32_t clampU32(uint64_t v, bool& overflow) {
    if (v > UINT32_MAX) {
        overflow = true;
        return UINT32_MAX;
    }
    return static_cast<uint32_t>(v);
}
}

Layout std140(const Type& t, bool rowMajor) {
    Layout l;
    if (t.isArray()) {
        const Layout e = std140(t.element(), rowMajor);
        l.overflow = e.overflow;
        const uint64_t align = roundUp64(e.align, 16);
        const uint64_t stride = roundUp64(e.size, align);
        const uint64_t size = t.array > 0 ? stride * static_cast<uint64_t>(t.array) : 0;
        l.align = clampU32(align, l.overflow);
        l.stride = clampU32(stride, l.overflow);
        l.size = clampU32(size, l.overflow);
    } else if (t.basic == Basic::Struct) {
        uint64_t align = 16;
        uint64_t size = 0;
        for (const Field& f : t.def->fields) {
            if (isOpaque(f.type)) continue;
            const Layout e = std140(f.type, f.rowMajor >= 0 ? f.rowMajor != 0 : rowMajor);
            if (e.overflow) l.overflow = true;
            align = std::max<uint64_t>(align, e.align);
            size = roundUp64(size, e.align) + e.size;
            if (size > UINT32_MAX) l.overflow = true;
        }
        size = roundUp64(size, align);
        l.align = clampU32(align, l.overflow);
        l.size = clampU32(size, l.overflow);
    } else if (t.isMatrix()) {
        l.size = 16u * (rowMajor ? t.rows : t.cols);
    } else {
        l.align = t.rows == 1 ? 4u : t.rows == 2 ? 8u : 16u;
        l.size = 4u * t.rows;
    }
    return l;
}

bool isOpaque(const Type& t) {
    if (t.basic != Basic::Struct) return t.basic == Basic::Sampler;
    return std::all_of(t.def->fields.begin(), t.def->fields.end(), [](const Field& f) { return isOpaque(f.type); });
}

std::vector<uint32_t> generate(const Shader& shader, const Uses& uses, const Plan& plan) {
    return Generator(shader, uses, plan).run();
}

std::vector<uint32_t> Generator::run() {
    m_.add_capability(spv::CapabilityShader);
    entry();
    while (written_ < instances_.size()) writeFunction(instances_[written_++]);
    const bool vertex = s_.stage == Stage::Vertex;
    const Id main = m_.functions.front().id;
    m_.add_entry_point(vertex ? spv::ExecutionModelVertex : spv::ExecutionModelFragment, main, "main", interface_);
    if (!vertex) {
        m_.add_execution_mode(main, spv::ExecutionModeOriginUpperLeft, {});
        for (const auto& [v, is] : globals_)
            if (v->builtin == BuiltInVar::FragDepth) m_.add_execution_mode(main, spv::ExecutionModeDepthReplacing, {});
    }
    return brass::spirv::write(m_);
}

// --- types and constants ---------------------------------------------------

uint32_t Generator::memberIndex(const StructDef& def, int member) {
    uint32_t n = 0;
    for (int k = 0; k < member; ++k) n += !isOpaque(def.fields[static_cast<size_t>(k)].type);
    return n;
}

Generator::Form Generator::formOf(const Field& f, Form in) {
    return in == Form::Plain || f.rowMajor < 0 ? in : f.rowMajor ? Form::Rows : Form::Columns;
}

Id Generator::structType(const StructDef& def, Form form) {
    const auto key = std::make_pair(&def, form);
    if (const auto it = structs_.find(key); it != structs_.end()) return it->second;
    std::vector<Id> members;
    for (const Field& f : def.fields)
        if (!isOpaque(f.type)) members.push_back(type(f.type, formOf(f, form)));
    const Id id = m_.t_struct(members);
    structs_[key] = id;
    if (form == Form::Plain) return id;
    uint32_t offset = 0, k = 0;
    for (const Field& f : def.fields) {
        if (isOpaque(f.type)) continue;
        const bool rows = formOf(f, form) == Form::Rows;
        const Layout l = std140(f.type, rows);
        offset = static_cast<uint32_t>(roundUp64(offset, l.align));
        m_.member_decorate(id, k, spv::DecorationOffset, {offset});
        if (f.type.cols > 1) {
            m_.member_decorate(id, k, rows ? spv::DecorationRowMajor : spv::DecorationColMajor);
            m_.member_decorate(id, k, spv::DecorationMatrixStride, {16});
        }
        offset += l.size;
        ++k;
    }
    return id;
}

Id Generator::type(const Type& t, Form form) {
    if (t.isArray()) {
        const Id e = type(t.element(), form);
        if (form == Form::Plain) return m_.t_array(e, static_cast<uint32_t>(t.array));
        const uint32_t stride = std140(t, form == Form::Rows).stride;
        // Matrices of one type can differ in it, by which way they lie.
        Id& id = blockArrays_[{e, stride, static_cast<uint32_t>(t.array)}];
        if (!id) {
            id = m_.t_array_fresh(e, static_cast<uint32_t>(t.array));
            m_.decorate(id, spv::DecorationArrayStride, {stride});
        }
        return id;
    }
    if (t.basic == Basic::Struct) return structType(*t.def, form);
    if (t.basic == Basic::Void) return m_.t_void();
    // A bool has no size in memory that is shared: there it is a uint.
    const Id s = t.basic == Basic::Float ? m_.t_float(32) : t.basic == Basic::Int ? m_.t_int(32, 1)
               : t.basic == Basic::Uint || form != Form::Plain ? m_.t_int(32) : m_.t_bool();
    const Id v = t.rows > 1 ? m_.t_vector(s, t.rows) : s;
    return t.cols > 1 ? m_.t_matrix(v, t.cols) : v;
}

Id Generator::imageType(const Type& s) {
    static constexpr spv::Dim kDims[] = {spv::Dim2D, spv::Dim3D, spv::DimCube, spv::Dim2D};
    return m_.t_image(type(vec(s.sampled, 1)), kDims[static_cast<int>(s.dim)], s.shadow ? 1 : 0, s.dim == Dim::D2Array ? 1 : 0, 0, 1, spv::ImageFormatUnknown);
}

Id Generator::constant(const Type& t, const Value& v, size_t& at) {
    std::vector<Id> parts;
    if (t.isArray()) {
        for (int k = 0; k < t.array; ++k) parts.push_back(constant(t.element(), v, at));
    } else if (t.basic == Basic::Struct) {
        for (const Field& f : t.def->fields) parts.push_back(constant(f.type, v, at));
    } else if (t.cols > 1) {
        for (int k = 0; k < t.cols; ++k) parts.push_back(constant(t.column(), v, at));
    } else if (t.rows > 1) {
        for (int k = 0; k < t.rows; ++k) parts.push_back(constant(t.scalar(), v, at));
    } else {
        const Scalar s = v[at++];
        return t.basic == Basic::Float ? m_.c_f32(s.f) : t.basic == Basic::Int ? m_.c_sint(32, s.i) : t.basic == Basic::Uint ? m_.c_u32(s.u) : m_.c_bool(s.u != 0);
    }
    return m_.c_composite(type(t), parts);
}

Id Generator::one(const Type& t) {
    Scalar s;
    if (t.basic == Basic::Float) s.f = 1.0f;
    else s.u = 1;
    return constant(t, Value(static_cast<size_t>(t.cols) * t.rows, s));
}

// --- code ------------------------------------------------------------------

Id Generator::emit(spv::Op op, Id t, const std::vector<Id>& ids) {
    const Id r = m_.new_id();
    Inst i(op, t, r);
    for (const Id id : ids) i.id(id);
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
    return r;
}
Id Generator::emit(spv::Op op, Id t, std::initializer_list<Id> ids) { return emit(op, t, std::vector<Id>(ids)); }

void Generator::effect(spv::Op op, std::initializer_list<Id> ids) {
    Inst i(op);
    for (const Id id : ids) i.id(id);
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
}

Id Generator::ext(uint32_t which, Id t, std::initializer_list<Id> ids) {
    const Id r = m_.new_id();
    Inst i(spv::OpExtInst, t, r);
    i.id(m_.glsl_std_450()).lit(which);
    for (const Id id : ids) i.id(id);
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
    return r;
}

void Generator::begin(Id label) {
    fn_.blocks.push_back({label, {}});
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
void Generator::selection(Id merge) {
    Inst i(spv::OpSelectionMerge);
    i.id(merge).lit(spv::SelectionControlMaskNone);
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
}
void Generator::end(spv::Op op, Id value) {
    Inst i(op);
    if (value) i.id(value);
    if (!dead_) fn_.blocks.back().insts.push_back(std::move(i));
    dead_ = true;
}

Id Generator::global(Id pointee, spv::StorageClass storage, Id init) {
    const Id v = m_.variable(m_.t_pointer(storage, pointee), storage);
    if (init) m_.globals.back().id(init);
    interface_.push_back(v);
    return v;
}
Id Generator::local(Id pointee) {
    const Id v = m_.new_id();
    locals_.push_back(Inst(spv::OpVariable, m_.t_pointer(spv::StorageClassFunction, pointee), v).lit(spv::StorageClassFunction));
    return v;
}

// --- functions -------------------------------------------------------------

void Generator::startFunction(Id id, Id ret, Id fnType, const std::string& name) {
    fn_ = {};
    fn_.id = id;
    fn_.return_type = ret;
    fn_.fn_type = fnType;
    fn_.name = name;
    locals_.clear();
    here_.clear();
    samplerIndex_.clear();
    loops_.clear();
    begin(m_.new_id());
}

void Generator::finishFunction() {
    auto& first = fn_.blocks.front().insts;
    first.insert(first.begin(), locals_.begin(), locals_.end());
    m_.functions.push_back(std::move(fn_));
}

Id Generator::instance(const Func& f, const std::vector<Sampler>& samplers) {
    for (const Instance& i : instances_) {
        bool same = i.func == &f;
        for (size_t k = 0; same && k < samplers.size(); ++k)
            same = i.samplers[k].name == samplers[k].name && i.samplers[k].fixed == samplers[k].fixed && !i.samplers[k].index == !samplers[k].index;
        if (same) return i.id;
    }
    // Samplers chosen at every call of a tree of them could make a great many.
    if (instances_.size() >= 4096) throw CompileError{f.line, f.name, "the program calls functions with too many different samplers"};
    std::vector<Id> params;
    for (size_t k = 0; k < f.params.size(); ++k) {
        const Var& p = *f.params[k];
        if (samplers[k].index) params.push_back(m_.t_int(32));
        if (isOpaque(p.type)) continue;
        const Id t = type(p.type);
        params.push_back(p.storage == Storage::ParamIn ? t : m_.t_pointer(spv::StorageClassFunction, t));
    }
    Instance& i = instances_.emplace_back();
    i.func = &f;
    i.samplers = samplers;
    i.id = m_.new_id();
    i.type = m_.t_function(type(f.ret), params);
    return i.id;
}

void Generator::writeFunction(const Instance& in) {
    const Func& f = *in.func;
    startFunction(in.id, type(f.ret), in.type, f.name);
    in_ = &in;
    for (size_t k = 0; k < f.params.size(); ++k) {
        const Var& p = *f.params[k];
        if (in.samplers[k].index) {
            const Id id = m_.new_id();
            fn_.params.push_back(Inst(spv::OpFunctionParameter, m_.t_int(32), id));
            samplerIndex_[&p] = id;
        }
        if (isOpaque(p.type)) continue;
        const Id t = type(p.type), id = m_.new_id();
        if (p.storage == Storage::ParamIn) {
            fn_.params.push_back(Inst(spv::OpFunctionParameter, t, id));
            here_[&p] = local(t);
            effect(spv::OpStore, {here_[&p], id});
        } else {
            fn_.params.push_back(Inst(spv::OpFunctionParameter, m_.t_pointer(spv::StorageClassFunction, t), id));
            here_[&p] = id;
        }
    }
    stmts(f.body);
    if (!dead_) {
        if (f.ret.basic == Basic::Void) end(spv::OpReturn);
        else end(spv::OpReturnValue, zero(f.ret));
    }
    finishFunction();
    in_ = nullptr;
}

// The stage's entry: what is around the shader's own main.
void Generator::entry() {
    for (size_t k = 0; k < plan_.uniforms.size(); ++k) uniformIndex_[plan_.uniforms[k].name] = static_cast<uint32_t>(k);
    const Id nothing = m_.t_void();
    startFunction(m_.new_id(), nothing, m_.t_function(nothing, {}), "main");
    const bool vertex = s_.stage == Stage::Vertex;
    const auto output = [&](const Var& v, Id init) { effect(spv::OpStore, {pointer(variable(v)), init}); };
    // The built-in outputs, those that must be written and those the shader does.
    const Var* pos = nullptr;
    const Var* point = nullptr;
    for (const Var& v : s_.vars) {
        if (v.storage != Storage::BuiltIn) break;  // they are the first
        if (v.builtin == BuiltInVar::Position) pos = &v;
        else if (v.builtin == BuiltInVar::PointSize) point = &v;
        else if (v.builtin == BuiltInVar::FragDepth && uses_.any(&v)) output(v, extract(emit(spv::OpLoad, type(vec(Basic::Float, 4)), {builtinInput(BuiltInVar::FragCoord, spv::BuiltInFragCoord, vec(Basic::Float, 4))}), m_.t_float(32), 2));
        else if ((v.builtin == BuiltInVar::FragColor || v.builtin == BuiltInVar::FragData) && uses_.any(&v)) output(v, zero(v.type));
    }
    if (vertex) {
        output(*pos, zero(pos->type));
        output(*point, f32(1.0f));
    }
    for (const Var* v : s_.globals)
        if (v->storage == Storage::Out && plan_.outputs.count(v->name)) output(*v, zero(v->type));
    for (const Var* v : s_.globals)
        if (v->init && !v->isConst && v->init->kind != Expr::Kind::Const && uses_.any(v)) store(variable(*v), expr(*v->init));

    emit(spv::OpFunctionCall, nothing, {instance(*s_.main, {})});
    if (vertex) {
        if (!plan_.captures.empty()) capture();
        const Id t = type(pos->type), f = m_.t_float(32), at = pointer(variable(*pos)), p = emit(spv::OpLoad, t, {at});
        const Id z = emit(spv::OpFMul, f, {emit(spv::OpFAdd, f, {extract(p, f, 2), extract(p, f, 3)}), f32(0.5f)});
        const Id r = m_.new_id();
        fn_.blocks.back().insts.push_back(Inst(spv::OpCompositeInsert, t, r).id(z).id(p).lit(2));
        effect(spv::OpStore, {at, r});
    }
    for (const OutputArray& a : outputArrays_) {
        const bool array = a.var->type.isArray();
        const Id t = type(array ? a.var->type.element() : a.var->type), all = load(variable(*a.var));
        for (uint32_t k = 0; k < static_cast<uint32_t>(array ? a.var->type.array : s_.fragColorOutputs); ++k) {
            const Id out = global(t, spv::StorageClassOutput);
            m_.decorate(out, spv::DecorationLocation, {a.location + k});
            effect(spv::OpStore, {out, array ? extract(all, t, k) : all});
        }
    }
    end(spv::OpReturn);
    finishFunction();
}

// Transform feedback: this vertex's record, in the buffers that take it.
void Generator::capture() {
    const Id u = m_.t_int(32), i = m_.t_int(32, 1), b = m_.t_bool();
    const Id block = m_.t_struct({u, u, u, u, u, u, u});  // base, first, count, wordOffset[4]
    m_.decorate(block, spv::DecorationBlock);
    for (uint32_t k = 0; k < 7; ++k) m_.member_decorate(block, k, spv::DecorationOffset, {plan_.capturePushOffset + 4 * k});
    const Id consts = global(block, spv::StorageClassPushConstant);
    const auto pushed = [&](uint32_t k) {
        return emit(spv::OpLoad, u, {emit(spv::OpAccessChain, m_.t_pointer(spv::StorageClassPushConstant, u), {consts, u32(k)})});
    };
    const auto id = [&](BuiltInVar which, spv::BuiltIn d) { return emit(spv::OpBitcast, u, {emit(spv::OpLoad, i, {builtinInput(which, d, vec(Basic::Int, 1))})}); };
    const Id count = pushed(2), vertex = emit(spv::OpISub, u, {id(BuiltInVar::VertexID, spv::BuiltInVertexIndex), pushed(1)});
    const Id yes = m_.new_id(), merge = m_.new_id();
    const Id in = emit(spv::OpULessThan, b, {vertex, count});
    selection(merge);
    branchIf(in, yes, merge);
    begin(yes);
    const Id instanceBase = emit(spv::OpIMul, u, {id(BuiltInVar::InstanceID, spv::BuiltInInstanceIndex), count});
    const Id record = emit(spv::OpIAdd, u, {emit(spv::OpIAdd, u, {pushed(0), instanceBase}), vertex});

    const Id words = m_.t_runtime_array(u);
    m_.decorate(words, spv::DecorationArrayStride, {4});
    const Id bufferType = m_.t_struct({words});
    m_.decorate(bufferType, spv::DecorationBlock);
    m_.member_decorate(bufferType, 0, spv::DecorationOffset, {0});
    std::vector<Id> buffers, starts;
    for (uint32_t k = 0; k < plan_.captureStrides.size(); ++k) {
        const Id v = global(bufferType, spv::StorageClassStorageBuffer);
        m_.decorate(v, spv::DecorationDescriptorSet, {0});
        m_.decorate(v, spv::DecorationBinding, {plan_.captureBinding + k});
        buffers.push_back(v);
        starts.push_back(emit(spv::OpIAdd, u, {pushed(3 + k), emit(spv::OpIMul, u, {record, u32(plan_.captureStrides[k])})}));
    }
    for (const Capture& c : plan_.captures) {
        Place p = variable(*c.var);
        for (const int step : c.path) {
            if (p.type.isArray()) element(p, u32(static_cast<uint32_t>(step)));
            else member(p, step);
        }
        uint32_t word = c.offset;
        const auto put = [&](Id v, const Type& t) {
            for (uint32_t col = 0; col < t.cols; ++col)
                for (uint32_t row = 0; row < t.rows; ++row) {
                    const Id st = type(t.scalar());
                    const Id s = t.cols > 1 ? extract(v, st, {col, row}) : t.rows > 1 ? extract(v, st, row) : v;
                    const Id at = emit(spv::OpIAdd, u, {starts[c.buffer], u32(word++)});
                    const Id to = emit(spv::OpAccessChain, m_.t_pointer(spv::StorageClassStorageBuffer, u), {buffers[c.buffer], u32(0), at});
                    effect(spv::OpStore, {to, t.basic == Basic::Uint ? s : emit(spv::OpBitcast, u, {s})});
                }
        };
        const Id v = load(p);
        if (!p.type.isArray()) put(v, p.type);
        else for (int k = 0; k < p.type.array; ++k) put(extract(v, type(p.type.element()), static_cast<uint32_t>(k)), p.type.element());
    }
    branch(merge);
    begin(merge);
}

// --- statements ------------------------------------------------------------

void Generator::stmts(const std::vector<const Stmt*>& of) {
    for (const Stmt* s : of) {
        // After a return nothing is done, but a switch's next label is reached.
        if (dead_ && s->kind != Stmt::Kind::Case && s->kind != Stmt::Kind::Default) continue;
        stmt(*s);
    }
}

void Generator::stmt(const Stmt& s) {
    switch (s.kind) {
        case Stmt::Kind::Expr: expr(*s.expr); break;
        case Stmt::Kind::Decl: {
            const Id value = s.expr ? expr(*s.expr) : zero(s.var->type);
            effect(spv::OpStore, {pointer(variable(*s.var)), value});
            break;
        }
        case Stmt::Kind::Block: stmts(s.body); break;
        case Stmt::Kind::If: {
            const Id c = expr(*s.expr), yes = m_.new_id(), merge = m_.new_id(), no = s.other.empty() ? merge : m_.new_id();
            selection(merge);
            branchIf(c, yes, no);
            begin(yes);
            stmts(s.body);
            bool reached = s.other.empty() || !dead_;
            if (!dead_) branch(merge);
            if (!s.other.empty()) {
                begin(no);
                stmts(s.other);
                reached = reached || !dead_;
                if (!dead_) branch(merge);
            }
            begin(merge);
            if (!reached) end(spv::OpUnreachable);
            break;
        }
        case Stmt::Kind::Loop:
        case Stmt::Kind::DoWhile: loop(s); break;
        case Stmt::Kind::Switch: switchOn(s); break;
        case Stmt::Kind::Return: {
            if (s.expr) end(spv::OpReturnValue, expr(*s.expr));
            else end(spv::OpReturn);
            break;
        }
        case Stmt::Kind::Break:
            loops_.back().left = true;
            branch(loops_.back().merge);
            break;
        case Stmt::Kind::Continue: {
            const auto l = std::find_if(loops_.rbegin(), loops_.rend(), [](const Loop& x) { return x.next != 0; });
            branch(l->next);
            break;
        }
        case Stmt::Kind::Discard: end(spv::OpKill); break;
        case Stmt::Kind::Case:
        case Stmt::Kind::Default: break;  // switchOn's
    }
}

void Generator::loop(const Stmt& s) {
    const Id header = m_.new_id(), body = m_.new_id(), next = m_.new_id(), merge = m_.new_id();
    branch(header);
    begin(header);
    Inst i(spv::OpLoopMerge);
    i.id(merge).id(next).lit(spv::LoopControlMaskNone);
    fn_.blocks.back().insts.push_back(std::move(i));
    loops_.push_back({merge, next, false});
    const bool after = s.kind == Stmt::Kind::DoWhile;
    if (after || !s.expr) {
        branch(body);
    } else {
        const Id test = m_.new_id();
        branch(test);
        begin(test);
        const Id c = expr(*s.expr);
        if (s.condVar) effect(spv::OpStore, {pointer(variable(*s.condVar)), c});
        loops_.back().left = true;
        branchIf(c, body, merge);
    }
    begin(body);
    stmts(s.body);
    if (!dead_) branch(next);
    begin(next);
    if (after) {
        loops_.back().left = true;
        branchIf(expr(*s.expr), header, merge);
    } else {
        if (s.step) expr(*s.step);
        branch(header);
    }
    const bool left = loops_.back().left;
    loops_.pop_back();
    begin(merge);
    if (!left) end(spv::OpUnreachable);
}

void Generator::switchOn(const Stmt& s) {
    const Id v = expr(*s.expr);
    if (s.body.empty()) return;
    const Id merge = m_.new_id();
    // Labels in a row are one place.
    std::vector<Id> at(s.body.size(), 0);
    Id defaultAt = merge, label = 0;
    std::vector<std::pair<int32_t, Id>> cases;
    for (size_t k = 0; k < s.body.size(); ++k) {
        const auto kind = s.body[k]->kind;
        if (kind != Stmt::Kind::Case && kind != Stmt::Kind::Default) { label = 0; continue; }
        if (!label) at[k] = label = m_.new_id();
        if (kind == Stmt::Kind::Default) defaultAt = label;
        else cases.emplace_back(s.body[k]->label, label);
    }
    selection(merge);
    Inst i(spv::OpSwitch);
    i.id(v).id(defaultAt);
    for (const auto& [value, to] : cases) i.lit(static_cast<uint32_t>(value)).id(to);
    fn_.blocks.back().insts.push_back(std::move(i));
    dead_ = true;
    loops_.push_back({merge, 0, defaultAt == merge});
    for (size_t k = 0; k < s.body.size(); ++k) {
        if (at[k]) {
            if (!dead_) branch(at[k]);
            begin(at[k]);
        }
        if (!dead_) stmt(*s.body[k]);
    }
    if (!dead_) { loops_.back().left = true; branch(merge); }
    const bool left = loops_.back().left;
    loops_.pop_back();
    begin(merge);
    if (!left) end(spv::OpUnreachable);
}

} // namespace bro::webgl::essl
